# ADR-0020：P2 OLED（SH1106）显示驱动与 WouoUI 只读状态页

状态：**已批准**（2026-11-25，用户批准）。由 OL1–OL6 任务卡实施，已合入 main（OL1 `2eb65ba`，OL2–OL6 `c2e9293`，2026-11-25 P2 v1.41 HIL 通过）；任务卡已清理，见 git 历史。
关联：ADR-0008（代码组织与堆分级）、ADR-0009（日志通道与控制台）、ADR-0011（启动顺序与内存）、ADR-0015（板级识别与 `Feature::kOled`）、ADR-0016（控制台档位）、ADR-0017 §7（OLED 交互菜单延后）。
硬件依据：`docs/hardware/P2/schematic/p2v1.41.pdf`、`docs/reports/P2-legacy-gap.md` §1.5/§2.2；旧实现参考（只读）：`P2_V3.1_IDF/main/src/xyz_oled.c`、`main/user_src/user_oled.c`。

> 命名：OL = OLED。

## 1 背景

- P2 v1.41 配备 128×64 单色 OLED（控制器 SH1106，I2C0 7-bit 地址 `0x3C`，电源使能脚 `GPIO12` 高有效，`Feature::kOled`）。
- 现固件仅登记了 `Feature::kOled`，未驱动 `GPIO12` 与 `0x3C`，导致手持机脱离手机时无法查看定位状态、卫星数、电量/充电状态和射频模式。
- 充电芯片 SGM41513（`0x1A`）与 SH1106（`0x3C`）共用同一条板级 I2C0 总线（SDA=`GPIO21`，SCL=`GPIO22`），当前 `main/board/Charger.cpp` 独占创建总线。
- 用户已选定 **WouoUI-PageVersion**（MPL-2.0，纯 C、无堆分配）作为后续界面基础库；本期（OL1）先实现只读状态页与单键短按翻页，不实现设置菜单与动作项（ADR-0017 §7）。

## 2 决定

### 2.1 硬件事实与驱动约束

| 项 | 值 | 来源 |
| --- | --- | --- |
| 控制器与分辨率 | SH1106，128×64 单色，内部 RAM 132 列（列偏移 2：`0x02`/`0x10`） | `P2_V3.1_IDF/main/src/xyz_oled.c:54-69,342` |
| I2C 接口 | `I2C_NUM_0`，SDA=`GPIO21`，SCL=`GPIO22`，7-bit 地址 `0x3C`，速率 **400 kHz** | `p2v1.41.pdf`、ADR-0015 §3、OL1 任务卡 |
| 电源使能 | `GPIO12`（`OLED_POWER_ON`，MTDI 启动绑定脚），推挽输出高有效；上电延时 100 ms | `p2v1.41.pdf`、`xyz_oled.c:333-337` |
| 屏幕方向 | P2 v1.41 物理倒装 180°（`0xA0` 段重映射 + `0xC0` COM 扫描） | `xyz_oled.c:13-25,384` |
| 关屏断电序列 | 写 `0xAE`（关显示）→ `0xAD 0x8A`（关电荷泵）→ 拉低 `GPIO12` | `xyz_oled.c:46-51` |

- 仅当 `boardProfile` 包含 `Feature::kOled` 且 `oled.i2cPort >= 0` 时才拉高 `GPIO12` 并探测 `0x3C`；无该特性的板型（如 E1 DevKit）不触碰 `GPIO12` 和 I2C0。
- 探测 `0x3C` 无应答或初始化失败时，仅记录**一行** W 级日志，立即拉低 `GPIO12` 并禁用显示模块，不影响其他模块与启动流程。

### 2.2 板级 I2C0 总线共享

- 新增 `main/board/I2cBus.hpp/.cpp`（命名空间 `app::board::i2c`）作为板级 I2C0 单一总线所有者：
  - `ensureInit(port, sda, scl)` 幂等创建一次 `i2c_new_master_bus`（保持 `enable_internal_pullup=1`、`glitch_ignore_cnt=7`）与一把静态 FreeRTOS 互斥锁（`xSemaphoreCreateMutexStatic`，具备优先级继承）。
  - `Charger`（100 kHz，`0x1A`）与 `Sh1106`（400 kHz，`0x3C`）各自调用 `i2c_master_bus_add_device` 挂载在同一总线句柄上；ESP-IDF `i2c_master` 按设备句柄切换时钟速率。
  - OLED 按页获取和释放共享互斥锁。页地址、列地址与脏列像素用 SH1106 的 Co 控制位在一次同步 I2C 事务中发送，传参预算为 **8 ms**（`kPageTimeoutBudgetMs`）。ESP-IDF 同步驱动内部等待及错误恢复仍可能延长持锁，最大时长以实板测量为准。`ESP_ERR_TIMEOUT` 与 `ESP_ERR_INVALID_RESPONSE` 在释放页锁后尝试 `i2c::resetBus()`，传输失败页摘要失效，下一次可完整重写该页。Charger 保持 0 tick 尝试加锁。
  - `Charger` 既有 B3 行为（启动探测 `0x1A`、无芯片只报一行 W、REG02 读改写/REG03 校验、`power i2c scan`）完全不变。

### 2.3 模块归属、任务调度与刷新策略

- **模块归属**：`main/modules/oled/`（`OledModule`、`OledUi`、`OledCmds`），在 `module_list.inc` 登记为 `kAlways`（覆盖 `kNormal` 蓝牙/Wi-Fi 与 `kChargeStandby` 充电待机）。
- `CONFIG_RTK_OLED_ENABLE=n` 时裁剪 OLED 模块、设备驱动、栈和帧缓冲以及 `oled` 控制台命令。硬件状态报告为 `not_built`，见 [ADR-0032](ADR-0032-product-provisioning.md)。
- **独立低优先级任务**：仅在面板探测成功时由 `OledModule::start()` 创建静态任务 `"oled"`（并登记到 `sys tasks` 供 `stack_hwm` 观测）：
  - 核心：**Core 1**（远离 Core 0 上的 Bluedroid/Wi-Fi/GNSS-IO/Console），优先级：**1**（严格低于 `kLink` 的优先级 10，随时让位于链路与按键轮询）。
  - 栈与帧缓冲：**3072 B** 任务栈（`task.oled`）与 **1024 B** 帧缓冲（`oled.fb`）均按 ADR-0011 §7 经 `BootArena` 在 `allocateBootBuffers()` 启动期一次性分配并绑定，**仅当板型具备 `Feature::kOled` 时分配**（E1 等无 OLED 板型与 console-only 降级启动零占用）；驱动与总线控制块全部全零初值落入 `.dram0.bss`。
  - 刷新以事件驱动。活动期使用 34/33/33 ms 的绝对节拍（每 100 ms 3 帧），跳过已错过的槽。按键、关机与数据变化可唤醒 OLED，按键提前唤醒沿用已排定的节拍与单击截止。关机、重启和 I2C 恢复各按原有紧急性或有界退避安排。
  - **空闲不写 I2C**。唯一 1 KB 外供帧缓冲为 `ScreenBuff[8][128]`。每页保留 8 个 16 列组的 32-bit FNV-1a 摘要，按首末变化列组计算连续传输范围。未变化的页跳过，首次刷新及失败后对相应页完整发送。


### 2.4 页面清单与只读数据来源

所有页面只读消费 `DataCenter` 快照与 `AppContext` 只读字段，**不新增跨模块写接口**：

| 页面 | 触发条件 | 显示内容 | 数据来源 |
| --- | --- | --- | --- |
| 开机画面 (`kSplash`) | 正常启动初始化完成，持续 1.5 s（短按可提前跳过） | 产品短名（`P2`）+ 固件版本（`RTK_FW_VERSION`） | `board::productName()`、`appVersion()` |
| 状态页 (`kStatus`) | 开机画面结束或翻页 | 射频模式（BT 连接/等待、Wi-Fi AP）、电量 % 与充电标志、GNSS 状态/解状态/卫星数/hAcc | `radioMode`、`sessions`、`powerStatus`、`gnssStatus`、`gnssFix` |
| 设备信息页 (`kDeviceInfo`) | 状态页短按翻页 | 产品板型、SN、硬件版本 `hwVer`（优先用已写入的 `hw_rev`，为空时用板型默认值）、固件版本 `fwVer` | `board::current()`、`systemStatus`、`appVersion()` |
| 充电待机页 (`kChargeStandby`) | `bootMode == kChargeStandby`（USB 供电开机） | 仅显示充电状态、5 格电量、电压与开机进度环（短按不切至其他页） | `powerStatus` |
| 关机提示页 (`kShutdown`) | `shutdownStage != kIdle` | 关机提示（低电关机附加 `BATTERY LOW`），随后关面板并拉低 `GPIO12` | `powerStatus` |

无 GNSS、无定位解或无电池 ADC/充电芯片时，统一显示 `--` / `n/a` 占位，不崩溃、不越界。

### 2.5 按键与关机时序

- **按键**：`PowerModule` 在 `KeyEvent::kShort` 分支仅向 `DataCenter::uiEvents`（无锁原子计数 + 可选任务唤醒钩子）发送事件，不在 `PowerModule` 内直接画屏。`OledUi` 状态机消费短按：正常模式下在 `kStatus ↔ kDeviceInfo` 之间循环（在 `kSplash` 时提前进入 `kStatus`）；充电待机和关机中忽略短按。长按关机与待机长按开机行为完全不变。
- **关机**：
  - `PowerModule` 进入 `kAnnounce` 时唤醒 OLED 任务，OLED 立即绘制并刷出关机提示（约 25 ms）。
  - `PowerModule` 的 `kSave`/`kQuiesce`/`kCutPower` 状态机与时序保持 ADR-0015 原定值，**增加 0 ms 阻塞**。
  - 进入 `kCutPower` 后，OLED 在确保提示至少可见 200 ms（远短于无 USB 断电首脉冲 2000 ms）后，发送 `0xAE`/`0xAD 0x8A` 并拉低 `GPIO12` 断电；若 30 s 超时回退至 `kIdle`，OLED 检测到恢复后重新点亮。

### 2.6 WouoUI 集成与 MPL-2.0 合规

- 位置：`components/third_party/wououi/`，由 `components/third_party/CMakeLists.txt` 注册为独立 IDF 组件（及主机静态库 `third_party_wououi`），无需修改冻结的根 `CMakeLists.txt`。
- 最小裁剪：OL1 仅编译图形与字体子集（`WouoUI_graph.c`、`WouoUI_font.c` 及配套头文件），不编译未使用的页面/弹窗状态机（`WouoUI.c`、`WouoUI_page.c`、`WouoUI_win.c`、`WouoUI_user.c`）；后续 OL2 菜单卡可在同一 HAL 上增量引入。
- 零堆保证：确认上游 `Csource/` 全量无 `malloc`/`calloc`/`realloc`/`free`，并由 G7b 门禁对 `components/third_party` 目标文件做机器验证。
- MPL-2.0 合规：
  1. 完整保留上游 `LICENSE`（MPL-2.0 全文）于 `components/third_party/wououi/LICENSE`，并在 `README.md` 记录上游仓库、提交哈希（`82b985a`）及裁剪/修改清单。
  2. 所有第三方源文件保留原许可/作者注释头；任何必要修改（仅 `WouoUI_conf.h` 禁用 `printf` 日志与双缓冲宏）均在修改处以 `/* RTK_main modification: ... */` 显式标注。
  3. 门禁处理：第三方目录不参与自有格式/doxygen/clang-tidy 门禁（GEN-007），但参与 0-warning 编译与 G7b 运行时/堆检查。

### 2.7 控制台命令（ADR-0016）

- 新增 `oled` 命令组（默认子命令 `status`），归入 **DEV 档位**（与 `power`/`ota` 一致：PRODUCTION 与 NONE 档位不登记，由 `--gc-sections` 裁除，确保 `G7c-no-cli-deps` 通过）。
- 输出字段：`present`、`enabled`、`powered_off`、`page`、`frames`、`skipped`、`i2c_errors`。

## 3 内存与体积预算

| 资源 | 预算目标 | 说明 |
| --- | --- | --- |
| 帧缓冲（`oled.fb`） | 1024 B（`BootArena`，仅 `Feature::kOled`） | 单份 `ScreenBuff[8][128]`，无第二份 1 KB 对比缓冲；无 OLED 板型 0 B |
| 任务栈（`task.oled`）+ TCB | 3072 B（`BootArena`）+ ~128 B（`.bss`） | 静态任务 `oled`，仅 `Feature::kOled` 分配栈 |
| I2C 传输缓冲 + 页摘要 | ~240 B（`.bss`） | 129 B 单页写缓冲 + 8×8 B 页哈希 + 总线状态（全零初值） |
| Flash（WouoUI 子集 + 驱动/UI） | ≤ 20 KB | 仅链接实际使用的 `Font_6_8`/`Font_8_16` 与 `WouoUI_graph.c` |
| 堆分配 | 仅启动期一次性 | `BootArena`（4 KB 仅 `Feature::kOled`）+ IDF `i2c_master_bus_add_device`；运行期 0 堆 |
| IRAM 增量 | ≈ 0 B | 不放 IRAM，不影响剩余 14.9 KB IRAM 预算 |

实测值见 `docs/reports/OL1-oled.md`。

## 4 风险与待确认

- **HIL 验证**：本卡不烧录实板；SH1106 180° 旋转方向、对比度、上电 100 ms 稳定时间、充电待机显示及关机断电视觉效果需由 Architect 在 P2 v1.41 实板按 `docs/reports/OL1-oled.md` HIL 步骤确认。
- **与旧版差异**：本期仅实现只读状态页（开机/状态/设备信息/充电待机/关机），不含旧版短按菜单切换 Wi-Fi、OTA 进度页、电子围栏告警页与声光振反馈。

## 5 OL2 增补：表盘 UI 架构、按键方案与关机进度

由 OL2 任务卡实施（报告 `docs/reports/OL2-oled-ui.md`），在 OL1 驱动与共享 I2C0 基础上升级为“开机自检 → 表盘 ↔ 四子菜单 + 真实进度关机页”架构，继续仅使用 WouoUI `graph/font` 子集（无新增第三方源文件、无浮点、无运行期堆）。

### 5.1 UI 模块拆分

| 文件 | 职责 | 约束 |
| --- | --- | --- |
| `main/modules/oled/OledAnim.hpp/.cpp` | 单键短按/双击消歧器 `ClickDetector`、33 点 Q10 贝塞尔缓动 LUT `easeOutCubic` / `lerpFixed`、多预设阻尼弹簧 `FixedSpring`（`MotionPreset`）与双弹簧果冻光标 `JellyCursor`、数字滚动 `NumberRoll`、可中断折返页面过渡 `PageTransition` | 纯逻辑、无 IDF/FreeRTOS 头、0 浮点、0 堆 |
| `main/modules/oled/OledFmt.hpp` | 零堆纯整数定长文本格式化器（`OledFmt`），取代 `main/modules/oled/` 下全部 `std::snprintf`（45→0）以消除运行期 `libc` 格式化栈峰值 | 纯逻辑、0 堆、0 浮点 |
| `main/modules/oled/OledPages.hpp` | `constexpr` 页面描述表契约 `OledPageDesc`（统一收敛渲染入口、单键动作与列表行数） | 纯声明、编译期索引对齐校验 |
| `main/modules/oled/OledUi.hpp/.cpp` | 只读视图模型 `ViewModel`、开机自检状态机 `SystemCheckSm`、主界面控制器 `UiController`、8 页 FNV-1a 脏页跟踪 `FrameTracker`、纯整数格式化与 `SatTable` 紧凑摘要 | 纯逻辑、全零落 `.dram0.bss` |
| `main/modules/oled/OledIcons.hpp` | 自绘 XBM 风格单色位图（列主序垂直字节，卫星/蓝牙/Wi-Fi/4G/闪电/告警/勾选/叉号及 16×16 底部入口图标）与 32 点关机进度环定点坐标表 | `constexpr` 常量表，全落 `.rodata`，0 DRAM / 0 IRAM |
| `main/modules/oled/OledRenderCommon.hpp/.cpp`、`OledRender{Dial,Sub,Power,Modal,Net}.cpp`、`OledRender.cpp` | 按职责拆分的 WouoUI 图形渲染器（公共状态栏/页头/列表、自检与表盘、卫星/位置/通信/设备/电源子页、待机与关机、弹窗/长按/重启/OTA、4G/NTRIP/MQTT 与告警，以及表驱动总入口与过渡） | 单线程调用、无硬件访问、渲染结束置空 `p_cur_pen` |
| `main/modules/oled/OledModule.hpp/.cpp` | 30 fps 动画 / 静止 0 写调度、只读快照采集（`collectSatSummary` 独立栈帧避免撑大栈）、FPS/I2C/帧耗时与脏页统计 | Core 1、prio 1、栈 3072 B + 1 KB 帧缓冲仍由 `BootArena` 仅在 `Feature::kOled` 分配 |

### 5.2 按键方案 A（单键消歧）

- 物理按键仍由 `PowerModule` 内 `PowerKeySm` 采样（`kLink` 10 ms 周期），短按上限对齐 `600 ms`（`kKeyShortMaxMs`），按住状态与起点/阈值经 `UiEventBus` 无锁原子暴露给 OLED：
  - **长按进度与防误触（正常模式）**：按住 ≥ 600 ms 起叠加长按进度浮层（600→2500 ms 线性填充）；2500 ms 前松开 150 ms 收缩收起，不产生短按、不关机。到达 2500 ms 时，OLED 在线仅投递长按到达事件进入 `POWER OFF?` 确认页（只有一个 `POWER OFF` 确认项，单击或双击均经 `OledAction::kShutdownKey` 发起 `power::requestShutdown(kKey)`，期间配对弹窗排队）。无 OLED 或面板离线时保持长按 2.5 s 直接关机。
  - **短按（< 600 ms 松开）**：向 `UiEventBus` 无锁 SPSC 时间戳队列投递消抖短按生产时刻并唤醒 `oled` 任务。
- `OledAnim::ClickDetector` 在 OLED 任务内按消抖短按的**生产时间戳**完成短按/双击消歧（窗口常量 `kDoubleClickWindowMs = 300 ms`，先按序消费全部队列事件再判绝对截止，不受 OLED 刷屏忙期漂移影响）：
  - **短按（`kSingle`）**：表盘下循环切换底部入口图标（无蜂窝 5 项 `SATS/POS/COMM/DEV/PWR`，OL9 起蜂窝板 6 项增 `NET`），驱动 `JellyCursor` 双弹簧果冻选中框跟随；卫星子页切换“星座双段横条 / Top-8 CN0 条”（单击切页、双击返回，保持既有交互）；其余统一子页（位置/通信/设备/电源/网络）在全宽可滚动列表行间循环，光标走完最后一行后再单击落到顶部页头（整条反色保留 `< 标题`），再单击回到第一行（双弹簧果冻胶囊行间移动 ≤ 180 ms、平滑滚动，回绕到页头时直接对位）；Wi-Fi 切换与配对确认弹窗内循环切换两个选项，焦点使用定点弹簧和挤压反馈；关机弹窗只有单个确认项，单击同样遵循双击消歧窗口后确认。
  - **双击（`kDouble`）**：自检页跳过剩余展示滑入表盘；表盘下伴随选择框挤压/回弹（≤ 120 ms）展开进入子页（内容行 40 ms 错峰上移 6 px；展开/收回途中再次双击支持按镜像进度平滑折返）；子页下执行选中动作（如 `Power off` 进入确认页、通信模式/配对切换、NET 摘要进详情；动作行末尾带 `›`，只读行为纯文本，位置/设备/电源/NET 详情的只读行双击同样快捷返回上一级），光标在页头（整条反色显示 `< 标题` 与状态徽标/迷你电池）时双击返回上一级（方案 A：列表末尾不再有独立 `Back` 行，NET 详情页双击先回 NET 摘要页并恢复原选中行，其余子页收回返回表盘）；Wi-Fi/配对确认弹窗内执行当前选中项，关机弹窗内双击等同单击，直接确认。子页面无操作 `60 s`（`kSubpageIdleTimeoutMs`）自动收回回表盘。
  - **确认弹窗（OL6/OL7）**。切换到 Wi-Fi 使用 `Cancel` / `OK`，蓝牙配对使用 `Reject` / `Accept`，新弹窗默认选中安全项，Wi-Fi 的 `Cancel` 直接关闭。OL7 起关机弹窗只显示一个居中的 `POWER OFF` 确认项（选框固定、无焦点切换），取消只靠 5 s 倒计时超时或长按期间的既有路径；强制关机 8 s 保持不变。配对的 `Reject` 向 SPP 提交拒绝，30 s 未判定时由 SPP worker 拒绝。选框动画沿用 OL5 节拍，仅重绘选项区域，关机弹窗独立更新倒计时区域。
  - 发起每个脏页前检查单击绝对截止（`firstPressMs + 300 ms`）。若当前同步传输跨过截止，完成该页后立即回到 UI 状态机，下一页待重新渲染。状态机先消费队列中的生产时间戳，再判定到期单击。休眠前仍重算剩余窗口。
### 5.3 开机自检、表盘/子菜单与关机进度

- **开机自检（`kSystemCheck`）**：单色 Logo 逐列展开（450 ms + 200 ms 停留）→ 5 项非阻塞真实自检（电源/电池、NVS、蓝牙/Wi-Fi 射频、充电芯片、GNSS 探测含型号/固件）→ 滑动视差切入表盘（300 ms）。
  - 每项最短展示 `kMinStepMs = 200 ms`（≤ 300 ms），仅用于可读性，不阻塞任何模块初始化；充电芯片或未启用 GNSS 缺失显示 `-`（`kAbsent`）不算失败；失败项不阻塞，入表盘后状态栏常驻告警三角图标。
  - 最小只读快照增补：`PowerSnapshot` 新增 `batteryAdcReady`、`chargerPresent`、`shutdownDoneMask`；`DataCenter` 新增无锁原子 `wifiReady`（由 `WebModule` 写）。
- **表盘、统一子页与充电待机（OL4）**：
  - 表盘（`kDialplate`，P2 精修）：10 px 顶栏（卫星图标 + 滚动数、自检告警、**差分状态（实心菱形 + `N`/`P` 来源字母，无差分空心菱形）**、BT/Wi-Fi 图标 + 已连设备数（0 不画、>9 显示 `9`）、4G 板型专属 4G 信号格 + `4G` 标签与右侧上下收发箭头 + MQTT 云端图标（在线实心云、已启用未在线（含等待 PDP 的 IDLE）空心云、未启用（OFF）隐藏）、充电闪电/USB、5 格电池图形，OL7 起不再显示百分比数字；原顶栏 UTC 已移除），顶栏下方 y=10 为 2 px 亮 / 2 px 灭虚线分隔；中部左侧大号解状态（`Font_12_24`，状态切换带 180 ms 竖向滚动），右侧两行：大号水平精度（`Font_8_16`，如 `0.02m`，无定位 `NO FIX`、精度未知 `ACC --`）与 `used/visible A{diffAge}s`（如 `21/29 A1s`，未知项降级 `A--`）；底部 Dock 去掉外框与分页点，选中项以四角取景框 + 随弹簧平移的反色名称小标签表示，16×16 入口图标（无蜂窝 5 项、OL9 蜂窝板 6 项含 `NET`）；因卫星数同时出现在顶栏与右侧第二行，个位变化会脏 3 页（第 0、3、4 页）；另由 OL8/OL9 增补全屏 OTA 进度页、全屏告警页与超框文本跑马灯（见 `docs/reports/OL8-oled-polish.md`、`docs/reports/OL9-oled-net-ui.md`）。
  - **电量格数（OL7，`board::BatteryBars`）**：内部电量仍为 0..100，OLED 只显示 5 格（边界 20/40/60/80）。首个有效样本与 `power simbat` 会话变化直接定格；放电降一格需低于当前格下界 3 个百分点并持续 30 s，升一格需高于上界 5 个百分点并持续 60 s（锂电 3.6~3.9 V 平台区电压估算误差约 ±10~15 个百分点，负载压降/回弹需靠滞回吸收）；充电中冻结格数并循环填充到满格，充满 5 格常亮；拔 USB 后保持原格数 60 s（充电电压抬升约 100~200 mV）再按新样本直接重新定格（RN9523 板的电量在拔电 90 s 时才对齐，之后的差距按滞回每 30 s 降一格或每 60 s 升一格）；电量 < 10%（`kLowBatteryPct`）最后一格 1 Hz 闪烁；未知仅画外框。状态机内嵌于 `UiController`，不改变低电关机、手机心跳与 Web 的电量字段。
  - 统一子页（P2 精修）：取消左 `40×52` 主卡，原摘要折入第 0 行（POS=解状态/精度，DEV=产品/硬件）或既有行（COMM 的 `Dev` 行显示 `N CON`、Wi-Fi 增 `STA` 行，PWR 的电压/充电/USB 行）。10 px 合并页头：`< 标题`、紧凑 FIX 徽标、18×7 迷你电池，y=10 虚线；下方为 124 px 全宽列表（`Font_6_8`，3 行 × 17 px），选中行为实心圆角反色胶囊（上下留白，文字黑底反相，不再有开关样式），双击可执行的动作行末尾 `›`，只读行为纯文本；滚动条为虚线轨道 + 实心滑块。光标行数 `subSelected ∈ [0, rows]`，其中 `rows` 表示页头焦点（整条反色保留 `< 标题` 与右侧状态）；行数不含 Back（POS 6、COMM-BT 3、COMM-Wi-Fi 4、DEV 8、PWR 4、NET 3/9/5/6）。
  - 卫星页（`kSubSat`）：共用统一 10 px 页头（`< SAT` + FIX 徽标 + 迷你电池），内容区顶部子栏显示 `SYS`/`CN0`、`used/visible` 与 2 个页点；星座页为 4 条水平双段条（外框 = 可见、实心 = 参与定位），CN0 页带 40 dB-Hz 虚线基准；交互保持“单击切 SYS/CN0、双击返回”。
  - 弹窗与长按浮层：弹窗背景以 25% Bayer（奇数列只保留偶数行，约 25% 点亮）暗化底层页面，弹窗框外 1 px 纯黑隔离环；选中按钮为实心反色胶囊，未选中为 1 px 轮廓；关机确认页倒计时为 y=36 的 1 px 剩余线，每秒只脏第 4 页。长按浮层为 8 px 圆角胶囊进度条加 `RELEASE = CANCEL` 提示。注：基线并无 Bayer/抖动实现，本次新建（任务书所述“50% 调柔为 25%”前提不成立）。弹窗首帧会快照底层页面，复用帧不重绘底层，因此底层动画在弹窗期间静止。
  - 开机 / OTA / 告警：开机页去外框，P2 字标 + 下划线 + 圆角胶囊进度条，5 项真实自检与失败诊断不变；OTA 接收条为 8 px 圆角胶囊，附静态 `DO NOT POWER OFF` 提示。告警页（安全红线）一律硬直角、无 Bayer、高对比分级：围栏进出 = 整屏反色闪烁（停闪后降为反色顶栏）；精度丢失/网络等 = 反色顶栏；低电 = 3 px 粗框；单行提示 `PRESS = ACK`。关机页环与 3 个里程碑诊断契约不变；烧屏保护不在本次范围，仍遵守 §2.3 的空闲零写入策略。
  - 电源页提供 `Power off` 项，双击进入 `POWER OFF?` 确认页。
  - 充电待机（`kChargeStandby`）：左大号 5 格电池（充电未满时从当前格到满格 ≤ 2 fps 循环填充，充满 5 格常亮、停止恢复 0 写入）+ `CHG`/`FULL`/`USB` 与电压；右电源图标进度环（随按住时长实时填充，松开回落）+ `HOLD 2s ON`；底行 `FW` / `HW`。
- **关机进度（`kShutdown`）**：
  - 首行展示关机原因（`LOW BATTERY` / `CONSOLE` / `KEY` / `PHONE` / `WEB`）与终态标签；进度环、阶段文案和三枚小图标勾选里程碑（保存 / 射频 / 断电）由 `PowerModule` 静态收尾参与者登记表派生并经 `PowerSnapshot::{shutdownStage, lastShutdown, shutdownDoneMask, shutdownDegradedMask, shutdownDoneCount, shutdownTotalCount}` 驱动。蓝牙收尾显示 `CLOSING SPP`，SPP 会话已断开且扫描关闭请求已提交时显示 `SCAN REQ OK`。该里程碑以 GAP 提交成功为准。SoftAP 模式在 AP 停用后显示 `AP MODE OFF`。保存超时（3 s）、无线收尾超时（BT 150 ms / SoftAP 5.5 s）或安全电平失败时，OLED 显示对应的 `SAVE TIMEOUT` / `RF TIMEOUT` / `SAFE IO ERR` 和叉号标记。低电、console、手机及预留 Web 来源不经确认页直接进入关机页。
  - **基线强制下电 / USB 重启兜底例外（既定策略）**：`PowerModule` / `ShutdownSm` 沿用基线 ADR-0015 策略——即使保存或射频等待超时、或安全电平配置报错，仍继续推进断电（无 USB）或 U3 关断后的 USB 重启，防止设备挂死不关机或电池过放；但不再伪造“全部完成”位，明确向用户展示降级文案。
  - **阶段停留**。OLED 在线时，告知、保存、静默和 USB 的断电进行中阶段在完整帧确认后至少停留 `kMinStageVisibleMs = 250 ms`。保存和静默仍须满足原收尾条件。中间阶段未收到刷出确认时，从阶段开始最多等待 100 ms 的刷屏宽限加 250 ms 停留。
  - **无 USB**。进入 `kCutPower` 发布 `kBatteryOffReady`，显示 `POWER OFF`。Power 观察到对应终帧刷出后至少停留 300 ms，再启动 GPIO4 首段高电平。100 ms 未确认终帧时记录超时，按原协议断电。无 OLED 时直接走断电脉冲。GPIO4 首段仍从实际拉高开始计时。
  - **有 USB**。U3 关断后发布 `kUsbOffReady`，显示 `RESTARTING`。日志首次排空或达到原上限后锁存放行，并启动未确认终帧的 30 ms 绝对截止。终帧完成可通知 `kLink`，等待前后复核截止且每次最多相对等待 1 tick。确认后至少停留 300 ms 再重启，终帧超时或 OLED 离线时按原重启路径推进。两种终帧凭据以及 `PowerModule` 侧终帧就绪/停留状态各自独立，电池终帧停留期间插入 USB 不会跳过 `RESTARTING`。OLED 清退避后以 `kWritten` / `kSkipped` 确认完整终帧，错误时 2 ms 后补刷。
  - **30 s 超时回退**。回到 `kIdle` 时恢复表盘，`kShutdownAbort` 记录从进入 `kCutPower` 起经过的毫秒数。

### 5.4 帧率调度、控制台统计与预算增量

- **帧率调度**。OL5 将动画、滚动和进度环接入 30 fps 绝对节拍，充电待机的电池条仍在 500 ms 相位边界变化。静止期等通知，有限的 UI 截止独立计时。子页转场下移与推入页头下的内容区；页头（表盘状态栏或子页合并页头）每帧按转场前后半段重绘，不再复用上一帧（P2 精修后页头含反色焦点 `< 标题` 与迷你电池，随状态变化）。每页单次事务仍使用 400 kHz、8 ms 超时传参，见 §2.2。
- **测量**。`oled` 显示最近 2 s 写屏帧率和实际唤醒数，以及刷出间隔、事务字节数、渲染耗时和单核 CPU 占用估算。`oled bench <seconds>` 重复表盘与电源子页转场，按整段采样并暂停 OLED 自身日志。
- **预算增补**：框架状态 DRAM 静态增量 ≤ 1 KB（`UiController` 落 `.dram0.bss`）；Flash 增量主要来自新启用 `Font_12_24` 与自绘位图/渲染器，实测见 `docs/reports/OL2-oled-ui.md`；IRAM 增量 0 B。
### 2026-12-21（MT4）

`PRODUCTION` 控制台仅保留 `oled status`，移除 `bench` 与测试报警动词。状态输出保持在维护 WebSocket 的单屏摘要范围内，DEV 档仍保留完整诊断动词。
