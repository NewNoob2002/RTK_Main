# N2h CM680 水平精度

分支 `feat/n2h-bestpos`，任务基线 `hil/n2-all`，门禁对比基线 `60b2218`。目标为 ESP-IDF v6.1、ESP32 Xtensa，按项目的 C++20 子集与 T2 约束实现。

## 实现

- 接收机识别为 Optisens CM680 后挂载 OEM 长头解码器。按 `AA 44 12`、头长、载荷长和帧尾小端 CRC32 分帧，复用现有分流器与 4096 B 缓冲。NMEA 和 RTCM 继续走同一分流器。
- BESTPOS ID 42 解析解状态、位置类型、参与解算卫星数及纬度、经度和高度标准差。有效解按经纬两个轴的平方和开方得到水平 1σ，主程序定位快照以毫米发布。超过三个输出周期、收到无解或无效标准差时回退最近有效解析的原始 GST。
- `LOG COM1 BESTPOSB ONTIME <周期>` 作为 CM680 内部输出纳入现有配置状态机，沿用应答、重试与频率变更回滚。周期跟随定位频率。`gnss out` 显示 `BESTPOSB fix rate` 和下发状态。
- OLED 沿用两位小数布局，对 **1σ** 向上取整到厘米。`gnss fix` 和 Web 状态显示毫米值。survey-in 的厘米门限沿用原接口，BESTPOS 毫米值转厘米时向上取整。
- 方案 B 在蓝牙实际发送 GST 时检查最近一次生效的 `0x0021` 订阅者。只为 sender `0x00` 的 Nav 订阅在 BESTPOS 新鲜时改写三个标准差和 NMEA XOR 校验和。默认直传、其它 sender 的显式订阅和即时查询均使用原句。长度超限时发送原句。独立改写函数与 `CONFIG_RTK_GNSS_REWRITE_NAV_GST` 开关默认启用。

BESTPOS 字段依据任务卡所附 CM680 V1.2.8 §6.1.1 表 6-1，GST 依据 §6.2.8 表 6-13。接收机命令以任务卡记录的 COM1 实测为依据。OEM 长头、ID、偏移和 CRC 另以公开协议和独立生成的主机测试帧核对。[OEM 长二进制头](https://docs.novatel.com/OEM7/Content/Messages/Binary.htm) · [BESTPOS](https://docs.novatel.com/OEM7/Content/Logs/BESTPOS.htm) · [32-bit CRC](https://docs.novatel.com/OEM7/Content/Messages/32_Bit_CRC.htm)

## 改动文件

| 范围 | 文件 |
| --- | --- |
| GNSS 组件 | `components/gnss/CMakeLists.txt`、`private_include/BestPos.hpp`、`private_include/GstAccuracy.hpp`、`src/BestPos.cpp`、`src/BestPosGst.cpp`、`src/ControllerConfigure.cpp`、`src/NmeaParserPosition.cpp` |
| 主程序 GNSS | `main/modules/gnss/GnssModule.hpp` 及 `GnssModule{,Cmds,Frames,Maintenance,Mode,Probe}.cpp`、`GnssCmds.cpp`、`GnssCmdsStatus.cpp` |
| 状态和消费端 | `main/data/AppData.{hpp,cpp}`、`main/data/GnssFix.hpp`、`main/modules/oled/Oled{Module,Render,Ui}.cpp`、`main/modules/oled/OledUi.hpp`、`main/modules/web/WebModule.cpp` |
| Nav 发送 | `main/Kconfig.projbuild`、`main/modules/bt_link/BtLink{Gnss,Module}.cpp`、`main/modules/bt_link/BtLinkModule.hpp` |
| 主机测试和模拟器 | `tools/main_host_check/CMakeLists.txt`、`BestPosCheck.cpp`、`BestPosFixture.hpp`、`GnssResetCheck.cpp`、`GnssStreamCheck.cpp`、`OledUiCheck.cpp`、`tools/oled_sim/OledSim.cpp` |

本次按用户补充指令采用方案 B，范围为 Nav 显式订阅。新增毫米精度放在应用内部快照，BESTPOS 输出占独立的内部状态位。保留既有 NVS 格式、公开组件接口及冻结文档的校验值。验收后可把 CM680 内部输出项及 Nav 订阅改写范围补入 ADR-0012。

## 验证

`best_pos` 覆盖分块、错误 CRC、非法头长、超长载荷、截断重扫、混合 RTCM/NMEA 及 BESTPOS 字段。三轴 (3, 4, 12) mm 得到 (5) mm 水平精度。GST 检查三位小数、完整校验和及缓冲不足的回退。

`gnss_output` 使用虚拟 CM680 在真实 GNSS 模块中验证 1 Hz 初配、10 Hz 重配、GST 到 BESTPOS 的切换及三周期超时回退。`gnss_stream` 使用真实蓝牙路由和虚拟 SPP 验证 Nav、Survey、默认直传、即时查询、回复背压、重连及过期样本。`oled_ui_check` 验证 1 mm 显示 0.01 m、11 mm 显示 0.02 m 和既有显示边界。

门禁日志位于 `builds/n2h-logs/`。本机 ESP-IDF 路径为 `~/esp/esp-idf`，Python 环境目录名为 `idf6.1_py3.13_env`，实际解释器版本 3.14.10。环境使用 `IDF_COMPONENT_MANAGER=0`。由于 `uvx` 无法在只读缓存中创建锁文件，G6 直接运行本机缓存的 lizard 1.26.1。沙箱内禁用 LeakSanitizer 的泄漏扫描，ASan 与 UBSan 保持开启。

OLED 从 `GnssFix` 快照读取毫米精度，修复了编译日志中的 `gnss::Fix::hAccMm` 字段访问错误。完整重跑覆盖全部主固件配置，并复核了此前失败的 clang-tidy。每项门禁的名称和状态见 `builds/n2h-logs/summary-verified.log`。

| 命令或门禁 | 结果 |
| --- | --- |
| `tools/ci/run_gates.sh --base 60b2218 --prefix n2h` | **PASS**，46 项通过、0 项失败，见 `summary-final.log` |
| G1 冻结哈希 | **PASS** |
| G2 / G2b 主机普通、ASan/UBSan、GNSS 全驱动 | **PASS**，`main_host_check` 普通和 ASan/UBSan 各 231 条通过 |
| G3 / G3b 目标构建与配置检查 | **PASS**，主固件各配置和 ESP32、ESP32-C3 的纯组件测试镜像均构建通过 |
| G5 / G5b 格式与 clang-tidy | **PASS**，clang-tidy 检查 175 个文件，0 条发现 |
| G6 函数注释 | **PASS**，377 个改动函数合格。另复核 `python3 -I tools/doc_check/doc_check.py --base 60b2218`，见 `doc-check-verified.log` |
| G7b / G7c 运行期符号与无 CLI 依赖 | **PASS** |
| `idf.py -B builds/n2h-idf -DSDKCONFIG="$PWD/builds/n2h-idf/sdkconfig" size` | **PASS**，`rtk_main.bin` 为 1,673,856 B，静态 DRAM 为 98,339 B，见 `idf-size.log` |
| `git diff --check` | **PASS** |

## 实物验证

HIL、实板 UART 与 Nav App 实跑均为 **NOT_RUN**。本次未上板、未访问 `/dev/ttyUSB0`。高于 1 Hz 的 BESTPOSB 命令应答、真实 CM680 固件的输出内容及整机显示效果仍待实物确认。

N2h-FINISHED
