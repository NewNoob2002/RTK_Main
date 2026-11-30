# O1 产品能力位与电台字段

工作分支为 `feat/o1-radio-caps`，实施前 HEAD 为 `f13b260`。本次验证使用 ESP-IDF v6.1、ESP32 Xtensa GCC 15.2 和各构建目录的独立 sdkconfig。

## 板型核对

| 板型 | `kRadio` | `kSd` | `radioModel` | 依据 |
| --- | --- | --- | --- | --- |
| P2 v1.41 | 0 | 0 | `NONE` | 任务卡明确无电台、无 SD，ADR-0023 §1.4 记录 P2 无电台。 |
| E1 DevKit | 1 | 1 | `5002D` | ADR-0015 §1 将 E1-5.4 板登记为台架。旧固件 `E1-5.4/main/main.cpp` 登记电台、microSD 引脚并调用 `beginSD()`，`src/Begin.cpp` 实现 SD 初始化和电台启动，`src/Task.cpp` 的 `updateRadio()` 查询电台版本，`src/Message.cpp` 的 0x01 登记型号 `5002D`。 |
| 未识别 | 0 | 0 | `NONE` | 无板级证据，采用保守默认值。实际启动进入 console-only。 |

PSRAM 的实物装配状态为 `UNKNOWN`。启用 IDF PSRAM 支持时，任务在启动入口调用 `esp_psram_is_initialized()`，记录运行时状态。默认配置关闭 `CONFIG_SPIRAM`，状态为 `uninitialized`。通过 `status sys` 查看 `psram` 字段。

## 实施与协议

- `main/board/BoardProfile.hpp/.cpp` 将掩码扩为 16 位，保留原有 0–6 位，在第 7、8 位追加电台和 SD，并给板型登记电台型号。
- `components/link_core/services/DeviceService.cpp` 以空身份字段构造服务。`main/modules/bt_link/BtLinkModule.cpp` 从板型、系统身份和 GNSS 状态填充设备信息。首次探测到型号前，0x01 的 GNSS 型号为空。探测成功后，现有 GNSS 状态同步路径填入型号。0x01 负载为 136 B，GNSS 型号在偏移 56，电台型号和固件版本分别位于偏移 96、104。P2 的电台型号为 `NONE`，电台固件版本字段全部填零。
- `ConfigService.cpp` 与私有头 `ConfigServiceRoutes.hpp` 在链路初始化时选择 0x0014 处理器。P2 对读取和设置均回 `02 02`。E1 沿用 28 B 配置、默认模式、设置确认和读回逻辑。
- `main/AppContext.hpp`、`main/app/BootFlow.cpp`、`main/CMakeLists.txt` 和 `SystemStatusCmds.cpp` 记录并显示 PSRAM 初始化状态。现有功能无新增 PSRAM 依赖。
- `test/services/TestServicesGolden.cpp` 验证默认构造和 0x01 组帧。`tools/main_host_check/BoardProfileCheck.cpp` 与 `MainHostCheck.cpp` 覆盖板级能力和 P2、E1、未知板型的 0x01 和 0x0014。GNSS 型号由启用 GNSS 的 `GnssStreamCheck.cpp` 检查。

## ELF 与 DRAM 对照

用 `xtensa-esp-elf-size -A` 对比 `ca0ac15` 的 M1d2 DEV 产物与本次 `builds/o1-idf/rtk_main.elf`。从 `ca0ac15` 到实施前 HEAD 只有文档和报告变更，两份 sdkconfig 的 `CONFIG_*` 取值一致。

| 段或产物 | M1d2（B） | O1（B） | 增量（B） |
| --- | ---: | ---: | ---: |
| `.dram0.data` | 53,019 | 53,019 | 0 |
| `.dram0.bss` | 45,704 | 45,704 | 0 |
| 静态 DRAM 合计 | 98,723 | 98,723 | 0 |
| IRAM vectors + text | 116,139 | 116,139 | 0 |
| `.flash.rodata` | 287,244 | 287,308 | +64 |
| `.flash.text` | 1,225,448 | 1,225,580 | +132 |
| `rtk_main.bin` | 1,682,272 | 1,682,480 | +208 |

## 本地验证

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `tools/ci/run_gates.sh --base 60b2218 --prefix o1` | PASS，46 项通过，0 项失败 | 15 套普通与 15 套 ASan/UBSan 主机门禁、7 个主镜像、2 个纯组件目标，以及冻结校验、独立配置校验、格式、Doxygen、clang-tidy、运行期符号和 CLI 依赖检查全部通过。汇总为 `builds/o1-logs/run_gates-final.log`。 |
| `idf.py -B builds/o1-idf -DSDKCONFIG=builds/o1-idf/sdkconfig build` | PASS | `builds/o1-logs/o1-idf-direct.log`。 |
| `idf.py -B builds/o1-idf -DSDKCONFIG=builds/o1-idf/sdkconfig size`、`xtensa-esp-elf-size -A` | PASS | `builds/o1-logs/o1-size.log`、`elf-sections-comparison.txt` 与上表。 |
| 补充构建，启用 `CONFIG_SPIRAM=y`，分别以 rev 1 和 rev 3 为最低芯片修订版 | FAIL | 两种配置均启用 IDF 的 `CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND`。该选项传入 `-mdisable-hardware-atomics`，触发 `app_fw` 的既有无锁断言。PSRAM 启用后的产品构建及运行待验证。日志为 `builds/o1-logs/o1-psram-direct.log` 与 `builds/o1-logs/o1-psram-rev3-direct.log`。 |
| HIL | NOT_RUN | 由调度方执行。本次验证仅使用主机与目标机构建工具。 |

首轮发现冻结主机测试缺少私有头搜索路径及 clang-tidy 阻塞项，已修正。复跑使用本机已有的 lizard，规避了 uv 缓存只读问题。沙箱环境的 LeakSanitizer 自检失败，复跑设置 `ASAN_OPTIONS=detect_leaks=0`，保留 ASan 和 UBSan 检测。

## Nav App 配合与 HIL

按照 ADR-0023 §8 第 2 条，Nav 的设备信息页应显示 0x01 返回的 `NONE`。0x0014 读取或设置收到 `02 02` 时，电台设置页应标记不支持或隐藏，并结束这次配置操作。

1. 调度方用 P2 v1.41 冷启动到蓝牙模式。连接 Nav，打开设备信息，记录 App 画面及 0x01 应答。检查产品 `P2`、硬件版本 `V1.41`，GNSS 探测成功后核对模块型号，电台型号为 `NONE`，电台固件版本为空。
2. 打开电台设置页，验证页面标记不支持或隐藏。若页面已隐藏，用协议测试端分别发 0x0014 查询及有效设置请求，核对两帧应答负载均为 `02 02`。
3. 有 E1 DevKit 时重复连接，核对 0x01 的 `E1`、`V1.1.0` 和 `5002D`，再读取 28 B 电台配置，设置一个测试值并读回，最后恢复原值。
4. 保存 `status sys` 的 `psram` 字段、板型、镜像版本、Nav 版本和原始应答。P2 默认构建预期为 `uninitialized`。有可用的 PSRAM 板和相应构建时，额外核对成功初始化后显示 `initialized`。

## 复审修复

- 移除 `MainHostCheck.cpp` 中未编译的 GNSS 测试块。启用 GNSS 的 `gnss_stream` 解析 0x01 实际应答，核对偏移 56 处的 8 字节字段。未知型号为全零，发布 `CM680` 后经 `stepLink()` 更新。初始化前已发布 `UM980` 的场景在首次 `poll()` 前读取首帧，单独验证 `init()` 的写入路径。
- `setDeviceIdentity()` 对空的硬件版本指针使用 `UNKNOWN`，并在写入最新 GNSS 型号前清空旧字段。两种链路策略的主机用例均覆盖硬件版本指针为空的情况。
- 板型表逐项校验 `kRadio` 当且仅当 `radioModel != "NONE"`，且型号非空、最多 8 B。主机设备信息测试在拷贝期望值前检查字段长度。
- `BootFlow.cpp` 显式包含 `sdkconfig.h`。复审期间单独用 `CONFIG_SPIRAM=y` 的 ESP32 编译参数编译该文件，仍在 `OledDef.hpp`、`AppData.hpp` 等头文件的既有无锁原子断言处失败，日志为 `builds/o1-logs/o1-psram-review-bootflow.log`。PSRAM 启用构建及 HIL 仍待验证。
- 冻结头 `components/link_core/include/core/services/DeviceService.hpp:20-23` 的注释仍列出 `E1-Lite`、`V1.1.0`、`UM980`、`5002D` 默认值，实际构造出的身份字段为空。该冻结注释待架构方同步。E1 DevKit 的 `kSd` 仅登记硬件存在性，当前板型表尚未定义 SD 引脚。

普通与 ASan/UBSan 的 `main_host_check` 各通过 234 个用例。隔离验证中，删除初始化时的 GNSS 型号赋值后，新增的 0x01 字段断言按预期失败，见 `builds/o1-logs/o1-review-init-negative.log`。

重跑 `tools/ci/run_gates.sh --base 60b2218 --prefix o1`，46 项通过、0 项失败。复跑沿用本机缓存的 lizard 和 `ASAN_OPTIONS=detect_leaks=0`，日志为 `builds/o1-logs/run_gates-review.log`。指定独立 sdkconfig 的 ESP32 构建也通过，日志为 `builds/o1-logs/o1-idf-review.log`。

复审后的静态 DRAM 仍为 98,723 B，较 M1d2 增量为 0 B。`.flash.text` 为 1,225,600 B，镜像为 1,682,496 B，较初版 O1 分别增加 20 B 和 16 B。段表见 `builds/o1-logs/elf-sections-review.txt`。

O1-FINISHED
