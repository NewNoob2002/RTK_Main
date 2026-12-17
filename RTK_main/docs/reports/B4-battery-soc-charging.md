# B4 电池电量估算与充电防跳格

基线 `363b229`，交付分支 `feat/b4-battery-soc`。目标为经典 ESP32，使用 `~/esp/esp-idf` 的 ESP-IDF v6.1 和 Xtensa GCC 15.2。

## 实现

- `main/board/PowerLogic.*` 新增纯 C++ 电量估算器，并让 OLED 电量格随估算值升格。USB 在位期间，截止前每 60 s 最多升 1 个百分点，上限 99%。充电动画保留最后一格用于循环填充，截止后 5 格常亮。拔电保持 60 s 后按带载 ADC 重新对齐，之后每 15 s 最多降 1 个百分点，电池供电且原始电量连续低于 10% 满 10 s 后才允许直接下调。插 USB、采样未知或回升至 10% 即重新计时。
- `main/board/BoardProfile.*`、`BoardStartup.cpp` 和 `main/modules/power/PowerModule.*` 按探测与板表选择充电来源。SGM41513 在线时每 2 s 轮询 REG08，GPIO27 仍优先决定 USB 在位。锁忙在下一轮重试，通信失败沿用上次充电结论，只有状态 3 报满。可靠 STAT 档在 USB 在位、STAT 连续不活跃 10 s 且电压达到 4,120 mV 后报满。
- 无 IC 且 STAT 不可靠时走 USB+ADC 路径，覆盖共用 P2 板表且 SGM41513 无应答的 F9P 板。插电锁存带载电压和估算百分比，前 15 s 捕获最大正向阶跃（上限 500 mV），带 USB 冷启动用 180 mV。偏置由测得的跃升平台朝 4,180 mV 线性衰减，平台达到 CV 门槛时维持补偿直至判满。4,180 mV 的连续保持要求为 15／25／40 min，按插电前电量 ≥90%、60–89%、<60% 选择，带 USB 冷启动采用 15 min。
- 4G 新上电门控使用原始百分比（模拟时使用注入值），低于 10% 禁止新上电，回升至 15% 解锁。低电锁存不主动断开已在线的 MQTT 或 NTRIP。
- PW1 继续读取 ADC 中值直接换算的原始百分比，模拟会话仍透传 `simbat` 并保留会话计时语义。USB+ADC 的主机集成测试在显示保持期间观察到 5% 原始电量，并验证首个低电中值后 119,999 ms 未触发、120,000 ms 正好触发低电关机。
- `main/def/SystemDef.hpp` 扩充 DataCenter 发布的 `PowerSnapshot`，复用供电标志所占空间。OLED 模块、控制器及渲染页消费统一的充电和满电状态。`power status` 增加 `battery_raw_pct`、`chrg_stat`、`charge_detect`、`charge_full` 和 `chg_dv_mv`。

## ESP32 资源

从 `363b229` 独立构建两份基线，每份使用与对应交付构建相同的 SDK、配置和 `-fstack-usage`。下表为 `idf.py size` 的内存区域占用，单位 B。

| 配置 | 静态 DRAM 基线 → 交付 | 增量 | IRAM 基线 → 交付 | 增量 | 交付镜像 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Trace 开启 | 100,441 → 100,489 | +48 | 115,399 → 115,399 | 0 | 1,674,480 |
| Trace 关闭 | 100,041 → 100,073 | +32 | 115,399 → 115,399 | 0 | 1,655,520 |

两档各逐项比较 OLED 编译单元及 `BatteryBars` 的 159 条 Xtensa 栈记录，单函数帧均相同。以下为关键静态帧，单位 B。

| 函数 | 基线 | 交付 |
| --- | ---: | ---: |
| `OledModule::refreshOnce` | 752 | 752 |
| `OledModule::collectBaseViewModel` | 704 | 704 |
| `OledModule::collectViewModel` | 32 | 32 |
| `OledModule::drawFrame` | 144 | 144 |
| `renderPageInto` | 416 | 416 |
| `renderUi` | 160 | 160 |
| `UiController::step` | 112 | 112 |
| `BatteryBars::update` | 32 | 32 |

## 门禁

| 门禁 | 结果 |
| --- | --- |
| `clang-format --style=file --dry-run --Werror`，按仓库 CI 文件范围 | PASS |
| `python3 -I tools/doc_check/doc_check.py --base 363b229` | PASS，25 个改动函数 |
| `sha256sum -c docs/frozen.sha256` | PASS，168/168 |
| `tools/main_host_check` 常规 Ninja 构建及 CTest | PASS，248/248 |
| `tools/main_host_check` ASan/UBSan 构建及 CTest | PASS，248/248，按仓库规则关闭 vptr 检查 |
| 项目要求的其他主机套件，常规及 ASan/UBSan | PASS，`host`、`app_fw`、`services`、`stream_demux`、`bt_reconnect`、`cli`、`gnss`（含全驱动）、`nvs_store`、`t13_host_check` |
| `idf.py -B builds/b4 build` 和 `size` | PASS，0 warning |
| `idf.py -B builds/b4-trace-off build` 和 `size` | PASS，0 warning，`CONFIG_RTK_TRACE_ENABLE=n` |
| `python3 -I tools/g7b_check/g7b_check.py --build <目录>` | 两档均 PASS |
| 冻结清单及 `main/web/`、`server/` 基线差异检查，`git diff --check` | PASS |

主机测试覆盖 REG08 四种状态及读失败、STAT 去抖、USB+ADC 跃升及 CV 时长、拔电保持、放电限速及防回弹、时钟回绕、`simbat` 与 OLED 动画。构建、检查和栈对比日志在 `builds/b4-logs/`。

## 待 HIL（NOT_RUN）

在带 SGM41513 的 P2 v1.41 上采集实际 REG08 截止及再充电状态。在新 F9P 板上采集充电器插拔阶跃、带 USB 冷启动、CV 电压平台和实际充满时间。在具备可靠 STAT 的板上核对电平和去抖边界。对照 OLED 动画、任务栈运行期高水位及低电关机时序。

## 修订：充电中冻结显示值（2026-12-09）与后续室外/重启修复（2026-12-14～15）

- **2026-12-09（`a671f79` / `c959f80`）**：HIL（P2 SN 1826M0056，SGM41513）发现充电时带载 ADC 读到的是充电器端电压（4,166–4,252 mV），按电压升格会让显示值 6–7 分钟内虚涨 6 个点，拔电保持结束后整段跳回。扣除插电跃升后仍会随 CV 衰减虚涨，故改为：
  - REG08 与 STAT 档充电中冻结显示值，芯片判满后显示 100%。USB+ADC 档保持原有跃升补偿与每 60 s 升 1%。
  - 所有档位拔电保持 60 s 后只向上重新对齐；读数低于显示值时每 15 s 降 1 个百分点，不再整段跳回。持续低电时按上文的 10 s 去抖规则处理。
  - 代价：长时间充电时屏幕上看不到电量增长，拔电后才对齐（用户 2026-12-09 选择此方案）。
- **2026-12-14（`d02acef`，随 PR #4 合入 `main`）**：室外实测发现大电流瞬态压降砸穿 `<10%` 会误锁 1 格并断开在线 MQTT；增加低电 SOC 去抖与在线保持 MQTT，2026-12-15 `1825L0001` 室外 F1–F3 全程复测无低电误锁。
- **2026-12-15（PR #6 `35ec98a` `fix/battery-reboot-soc` 合入 `main`）**：修复无 I2C 充电器板型每次软件复位重复叠加 180 mV 充电偏置导致电量倒跌，经 RTC_NOINIT 跨软复位保留 SOC 基线。
