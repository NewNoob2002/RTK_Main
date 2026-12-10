# 4G 网络时间 Stage 1

适用 `esp-idf` profile。ESP32 固件和纯 C++20 主机目标共用 UTC 转换与 `+QLTS` 解析。

| 文件 | 变更 |
| --- | --- |
| `main/modules/net/CellTime.hpp`、`CellTime.cpp` | 解析 `AT+QLTS=1` 的 UTC，调度驻网采样、退避、刷新与繁忙排队。 |
| `main/modules/fence/TimeBase.hpp`、`TimeBase.cpp` | 共用公历转换、64 位蜂窝时间样本与 CA 可信时间仲裁。 |
| `main/data/AppData.hpp`、`AppData.cpp` | 绑定 `cellTime` 和 `caTime` 两个单写者快照。 |
| `main/modules/fence/FenceModule.hpp`、`FenceModule.cpp` | 在 kLink 发布 CA 校期时间并按样本序号去重冲突日志。 |
| `test/cellular/CMakeLists.txt`、`TestCellTime.cpp` | 注册 `test_cell_time`，使用真实 `AtEngine` 和内存串口。 |
| `tools/main_host_check/FenceCheck.cpp` | 覆盖公历边界、24 小时 TTL、64 位锚点、冲突阈值及 CA 与 MQTT 快照。 |

解析以任务提供的 EC600U 原始响应为样例。时区偏移限制为 ±56 个 15 分钟单位，DST 接受一位十进制数字。这两个附加字段只用于格式校验。复位保留本次开机内的样本序号供 kLink 告警去重，后续调用 `poll()` 前需完成旧 AT 命令的取消。固件由 CMake 自动发现 `CellTime.cpp`，围栏主机目标通过现有源码列表编译 `TimeBase.cpp`。

| 验证 | 结果 |
| --- | --- |
| `cmake --build` 和 `ctest --test-dir ... --output-on-failure`，`test/cellular` 普通及 ASan/UBSan | **PASS**，各 8/8，`test_cell_time` 含 5 个 Unity 用例。 |
| `cmake --build` 和 `ctest --test-dir ... --output-on-failure`，`tools/main_host_check` 普通及 ASan/UBSan | **PASS**，各 261/261，含 `fence_check`。 |
| `clang-format --style=file --dry-run --Werror` | **PASS**，10 个 C/C++ 文件，0 违规。 |
| `python3 -I tools/doc_check/doc_check.py --base main` | **PASS**，15 个改动函数，0 不合格。 |
| `sha256sum -c docs/frozen.sha256` | **PASS**，168/168。 |
| ESP-IDF v6.1 `idf.py build`，ESP32 GNSS 开、关两档 | **PASS**，各 0 条编译器告警和 9 条既有 SDK CMake 私有头依赖告警。 |
| `python3 -I tools/g7b_check/g7b_check.py --build ...`，ESP32 GNSS 开、关两档 | **PASS**，分别扫描 189、175 个自有目标文件，均为 0 `__cxa_guard` 引用、0 新增堆符号，ELF 白名单内 6/6。 |
| 串口与硬件实测 | **NOT_RUN**，Stage 1 仅做本地构建和主机测试。 |

验证日志位于 `builds/cell-time-stage1-logs/`。`NetModule` 接入和 `net status` 展示由 Stage 2 完成。
