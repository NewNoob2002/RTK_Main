# RTK_Main

RTK 接收机主控平台固件，面向多个产品：启动时先识别产品与硬件版本，再按该产品的配置表驱动引脚和模块。运行在经典 ESP32 上，管理 GNSS 接收机，并通过经典蓝牙 SPP 与手机 App、报警器通信：
转发 NMEA，接收 RTCM 差分数据并直通给接收机，处理设备配置。另有 Wi-Fi 网页配置模式。

本仓库主体是 [`RTK_main/`](RTK_main/)。[`ExternalSpeak/`](#externalspeak) 是蓝牙 SPP 外置喇叭报警器固件（复用 `RTK_main` 共享组件，独立 ESP-IDF 工程）。

## 目录

```text
RTK_Main/
├── RTK_main/                 主固件（ESP-IDF 工程）
│   ├── main/                 应用层：启动流程、板型、各功能模块、网页资源
│   ├── components/           可复用组件（下表）
│   ├── configs/              构建档位叠加文件（production / console-none / none-wifi）
│   ├── test/                 主机单元测试（Unity + CMake）
│   ├── test_apps/            板上测试工程（rtk_pure、rtk_spp_peer）
│   ├── tools/                门禁脚本、HIL 工具、网页离线 mock
│   ├── docs/                 ADR、编码规范、验收标准、协议、进度
│   └── reference/            只读参考实现，不参与构建
├── server/fence-test/        MQTT 围栏联调测试服、S0 协议库、设备模拟器与前端
├── ExternalSpeak/            蓝牙 SPP 外置喇叭报警器固件（复用 RTK_main 共享组件）
└── .github/workflows/        CI 门禁
```

## 硬件

| 项 | 值 |
| --- | --- |
| 芯片 | ESP32 经典款（Xtensa LX6 双核）；Flash、最低芯片版本与 PSRAM 按产品族规定（ADR-0032）：`p2-4m` 为 4 MB、rev ≥ 1.0、无 PSRAM；`esp32-4m` 为 4 MB、无 PSRAM、默认关闭 4G 与 OLED；`esp32-8m` 为 8 MB、rev ≥ 3.0、启用 caps-only PSRAM（未检测到继续启动） |
| 已适配产品 | P2 v1.41（原理图 `RTK_main/docs/hardware/P2/schematic/p2v1.41.pdf`），为首个适配产品；`esp32-8m` 仅含 DEV 档测试板 `00`（无外设，支持 `n2k selftest` TWAI 回环验证）；`esp32-4m` 含 S20（CAN 接口验证板，已接入 `n2k` 组件，未上实机） |
| 产品识别 | 各产品族统一按 PN 管理，不读 GPIO35：`esp32-4m` / `esp32-8m` 按 PN 主型号选择 `Profile`；`p2-4m` 编译期默认 P2，启动后核对 PN。没有有效 PN 时自动打开配置热点，在网页工厂页写入 PN、SN 与硬件版本；已写过 SN 的 P2 照常启动并告警（ADR-0032） |
| GNSS | UART2 RX16/TX17；支持 Unicore UM980/UM982、u-blox、ComNav、Optisens CM680，启动时自动探测 |
| 蓝牙 | Bluedroid 经典蓝牙 SPP，最多 2 个会话；设备名 `<产品>-<SN>`，如 `P2-B5F2` |
| 控制台 | UART0，2 Mbaud |

引脚和板级事实以 `RTK_main/AGENTS.md` §1 与 `RTK_main/main/board/products/` 下的各产品定义为准（注册与选取见 `RTK_main/main/board/BoardProfile.cpp`）。

## 功能

- **数据通路**：`stream_demux` 把蓝牙字节流分成产品帧与 RTCM；RTCM 直接送接收机，NMEA 经 FanoutRing 分发给各会话（ADR-0004～0006、0011）。
- **GNSS 管理**：探测接收机型号与波特率，下发输出计划，保存配置，切换工作模式（流动站 / 基站自测 / 固定基站），输出基站 RTCM（ADR-0010、0012、0014）。
- **手机与报警器协议**：`docs/protocol/` 下的帧协议，兼容旧版手机 App（P1）。
- **设置服务**：手机、控制台、网页共用一套设置注册表，经执行器异步命令总线处理（ADR-0018）。
- **4G / NTRIP / MQTT 与电子围栏**：经 EC600U 蜂窝模组支持自动拨号恢复、NTRIP 差分拉流（含 TLS 1.2、Rev2/chunked、Q1 GGA 门控与 RTCM 来源仲裁）及内置 TLS 1.2 MQTT 遥测/服务器报警；支持 10×40 点本地电子围栏与 16 类报警档案，蓝牙 0x60–0x62、网页与 MQTT 协议（v1.0.1 + CA3 + v1.1 + G6 `cfg.*` 远程配置）多写者原子同步（ADR-0021、0024、0026、0030）。
- **Wi-Fi 网页配置与 OTA**：蓝牙与 Wi-Fi 按启动互斥。手机发 0x28、OLED 菜单或控制台 `radio wifi` 后重启进入 SoftAP（SSID 与蓝牙名相同，`192.168.10.12`），带强制门户、WebAuth 登录鉴权（`/login` + `rtk_sid` Cookie + 限速）、Material Design 3 单页 WebUI（TypeScript + Vite，gzip 上限 96 KiB）与流式网页 OTA + 回滚（ADR-0017、0019）；并默认提供独立于 WebAuth 的 ECDSA P-256 强认证维护终端通道 `/ws/console`（`O`/`L` 分流、全量 CLI、`factory web-reset` 密码恢复与离线签名协助，见 ADR-0031 与 `RTK_main/docs/web/ws-console.md`）。
- **OLED 与指示器**：SH1106 OLED 30 fps 局部刷新 UI、电源键关机序列与充电待机、LED/马达/蜂鸣器优先级节奏调度（ADR-0015、0020）。
- **启动故障隔离**：GNSS、4G、屏幕等组件启动失败只记录并跳过；蓝牙或 Wi-Fi 起不来时自动换另一种射频重启一次，保证 OTA 入口可用（ADR-0011 §7.2）。
- **控制台**：DEV / PRODUCTION / NONE 三档，按构建选择（ADR-0016）；支持追踪与分级日志（ADR-0009）；`status sys` / `status all` 上报 `pn`（PN 原文与硬件比对结论）及 `hw`（4G/OLED/电台/倾斜四组件统一状态，ADR-0032）；`factory pn` 写入或清除 PN（需解锁）。
- **存储**：`p2-4m` 与 `esp32-4m` 共用 4 MB 分区布局（`esp32-8m` 另用 `partitions_8mb.csv`）——`nvs`（出厂/系统与旧配置迁移）、`spiffs`（128 KB cfg NVS，含围栏命名空间）、`otadata`、双 1.875 MB OTA 槽、`coredump`（ADR-0014、0022）。

## 组件

| 组件 | 语言 | 作用 |
| --- | --- | --- |
| `stream_demux` | C++ | 通用字节流分流器与解码器（NMEA、RTCM3、UBX、Unicore 二进制/哈希），不依赖 ESP |
| `device_proto` | C 核心 + C++ 外观 | 手机/报警器帧编解码 |
| `link_core` | C++ | 链路服务、命令路由、各业务服务 |
| `app_fw` | C++ | 应用框架：执行器、数据中心、FanoutRing、日志 |
| `rtos` | C++ | FreeRTOS 封装与启动内存池 |
| `gnss` | C++ | 接收机驱动类层次与控制器 |
| `cellular` | C++ | EC600U AT 引擎、蜂窝链路状态机与 NTRIP 客户端 |
| `n2k` | C++ | NMEA 2000 节点身份派生、8 类 GNSS PGN 编码与协议栈封装（封装 `ttlappalainen/NMEA2000` 4.25.1 核心子集，不依赖 ESP） |
| `settings` | C++ | 设置注册表与设置服务 |
| `web_proto` | C++ | 网页 WebSocket JSON 协议 |
| `cli` | C++ | 控制台 |
| `bt_reconnect` | C++ | 通用重连状态机 |
| `spp_server` | C 驱动 + C++ 适配 | 经典蓝牙 SPP 多会话 |
| `nvs_store` | C | NVS 与出厂分区存储 |

依赖方向由 `RTK_main/tools/ci/arch_lint.py` 的 `ALLOWED_COMPONENT_DEPS` 强制。

## 构建

环境：ESP-IDF v6.1.1（`IDF_PATH` 指向本机检出），GCC 15.2。除 `idf.py` 默认的 `build/` 外，构建目录一律放在 `RTK_main/builds/<名称>/`。

```sh
cd RTK_main
. "$IDF_PATH"/export.sh
idf.py -B builds/dev build                       # 默认 DEV 档

# 发布档：叠加 configs/ 下的文件，并用单独的 sdkconfig
idf.py -B builds/prod -DSDKCONFIG=builds/prod/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;configs/production.defaults" build
```

| 叠加文件 | 档位 |
| --- | --- |
| `configs/production.defaults` | PRODUCTION 控制台，关闭追踪 |
| `configs/console-none.defaults` | 无控制台，关闭追踪 |
| `configs/none-wifi.defaults` | 无控制台 + Wi-Fi 网页配置 |
| `configs/family-esp32-4m.defaults` | `esp32-4m` 产品族（4 MB、无 PSRAM、关闭 4G 与 OLED，工程名 `rtk_main_4m`） |
| `configs/family-esp32-8m.defaults` | `esp32-8m` 产品族（8 MB、`partitions_8mb.csv`、rev ≥ 3.0、caps-only PSRAM，工程名 `rtk_main_8m`） |

分区表：`p2-4m` 与 `esp32-4m` 使用 `partitions.csv`（ADR-0022 统一 4 MB 布局）：`nvs`（20 KB）、`otadata`（8 KB）、两个 1.875 MB OTA 应用槽（`app0`/`app1`，各 `0x1E0000`）、`spiffs`（128 KB，用作 cfg NVS）、`coredump`（64 KB）；`esp32-8m` 使用 `partitions_8mb.csv`（两个 3 MB OTA 槽、`spiffs` 256 KB、`coredump` 128 KB，见 ADR-0032 §7）。

## 测试与门禁

```sh
cd RTK_main
tools/ci/run_gates.sh               # 本地一键门禁，合入 main 前运行
tools/ci/run_gates.sh --skip-idf    # 只跑主机检查
```

门禁项（G1–G7d）的定义即 `RTK_main/tools/ci/run_gates.sh` 与 `tools/ci/arch_lint.py`（规则清单见其文件头），包括：主机单元测试（普通 + 严格 ASan/UBSan + `t13` TSan）、WebUI 全量检查与单测、MQTT Schema/向量校验、0 warning 目标构建、Kconfig 不变量与 Flash/IRAM/DRAM 体积预算及 `app::s_app` 落入 `.dram0.bss` 检查（G3c/G3d）、esp32/esp32c3 双架构构建、clang-format、clang-tidy、C++ 运行时堆/异常/RTTI 检查（`tools/g7b_check`）、NONE+Wi-Fi 零 CLI 依赖检查（G7c）、静态调用栈预算（G7d）、文档注释检查（`tools/doc_check`）与代码→文档同步检查（G6i，`tools/ci/doc_sync.py`）。
GitHub Actions（`.github/workflows/gates.yml`）分主机和 ESP-IDF 两个作业运行同一脚本。

各主机测试目录可单独构建（Unity 取自 ESP-IDF 自带副本），例如：

```sh
cmake -S test/host -B builds/qa-host && cmake --build builds/qa-host && ctest --test-dir builds/qa-host
```

硬件在环工具（SPP 压测、RTCM 混合流、手机设置、网页负载）见 `RTK_main/tools/hil/README.md`。
网页源码在 `RTK_main/main/web/app`（TypeScript + Vite，仅开发期需要 npm），`npm run build:ui` 生成入库的 `main/web/ui`；用 `tools/web_mock/web_mock.py --scenario <名>` 离线调试。烧录与串口操作须经授权（`AGENTS.md` §3）。

## 文档

| 文档 | 内容 |
| --- | --- |
| `AGENTS.md` | 仓库级代理须知：仓库地图、工作流、worktree 并发、分支与提交、跨工程联动、凭证（`ExternalSpeak/`、`server/fence-test/` 各有补充） |
| `RTK_main/AGENTS.md` | 固件代理须知：硬件边界、冻结契约、判断性规则、授权与报告、架构放置、改动→验证、预算与白名单、HIL、文档维护 |
| `RTK_main/docs/dev/` | 开发手册：代码→文档映射（`doc-map.md`，G6i 输入）、HIL 规程（`hil.md`）、任务卡/ADR/报告模板（`templates.md`） |
| `RTK_main/docs/PROGRESS.md` | 已完成系列、进行中项目、待补 HIL |
| `RTK_main/docs/adr/` | 架构决定记录 ADR-0002～0032（ADR-0001 在 `reference/c-v1/`；ADR-0028 废弃未用） |
| `RTK_main/tools/ci/arch_lint.py` | 可机械检查的编码与架构规则（依赖表、禁用特性、命名、日志通道、并发与命令对齐，清单见文件头） |
| `RTK_main/docs/protocol/` | 手机、报警器 v2、HTTP(S) CA 校验、MQTT 围栏与扩展协议（v1.0.1 / CA3 / v1.1 / G6 `cfg.*`） |
| `RTK_main/docs/handoff/mqtt-self-hosting/` | 客户自建 MQTT 服务资料包（英文，含可运行示例），用 `RTK_main/tools/mqtt_kit/pack.py` 打包 |
| `RTK_main/docs/web/` | 网页 WebSocket 协议（`ws-protocol.md`）、Wi-Fi 维护终端协议（`ws-console.md`）与架构/测试计划（现行 MD3 视觉规范见 `RTK_main/main/web/DESIGN.md`） |
| `RTK_main/docs/tasks/` | 进行中的任务卡 |
| `RTK_main/docs/reports/` | 仍被引用的实施报告与裁决证据 |
| `RTK_main/docs/frozen.sha256` | 冻结文件哈希，`sha256sum -c docs/frozen.sha256` 校验 |

`reference/c-v1/` 是早期 C 版实现，作为事实来源保留；`reference/cpp-v3-dispatcher/` 是退役的 CommandDispatcher，
`test/services` 的 golden 等价测试仍以它为基准。

## 开发流程

新功能不直接在 `main` 上开发：每张任务卡一个独立 worktree 与特性分支，实现时在同一 PR 同步相关文档（`RTK_main/docs/dev/doc-map.md`），
完成后交叉评审，Architect 复跑门禁并在受影响的产品板上做台架验收后经 PR 合入；进度文档随同一 PR 更新。
报告逐项标明 `PASS / FAIL / NOT_RUN / BLOCKED`。完整流程见 `AGENTS.md`。

## ExternalSpeak

`ExternalSpeak/` 是蓝牙 SPP 外置喇叭报警器固件（P2_BUZZER V1.0，ESP32-WROOM-32E + MAX98357A I2S 功放 + HFP6291 升压 + SGM41513 充电，ADR-0027）。作为独立 ESP-IDF 工程通过 `EXTRA_COMPONENT_DIRS` 复用 `RTK_main/components/` 中的 `stream_demux`、`app_fw`、`device_proto`、`bt_reconnect` 四个组件，支持报警器协议 v2 四音型、远程报警、断链告警与 SSP 数字比较配对绑定。

| 信号 | GPIO | 说明 |
| --- | --- | --- |
| BCLK | 26 | I2S 位时钟 |
| LRCLK / WS | 27 | I2S 字时钟（GPIO25 为未用 DAC，保持高阻） |
| DIN | 22 | I2S 数据 |
| SD_MODE | 21 | MAX98357A 功放使能（低电平关断） |
| HFP6291_EN | 23 | 升压使能 |
| I2C_SDA / I2C_SCL | 32 / 33 | SGM41513 充电芯片（0x1A） |

串口 115200 baud，支持控制台单词命令（`help|status|pair|unpair|vol|test|chg|pw|off`）与二进制 DBG1 上位机调试协议（详见 `ExternalSpeak/main/main.c` 与 `RTK_main/docs/adr/ADR-0027-external-speaker.md`）。

```sh
cd ExternalSpeak
. "$IDF_PATH"/export.sh
idf.py build
```
