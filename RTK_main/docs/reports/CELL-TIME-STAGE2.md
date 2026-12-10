# 4G 网络时间 Stage 2

适用 `esp-idf` profile。Stage 1 的 `CellTimeSync` 接入 `NetModule`，`net status` 增加只读 CA 时间行。

| 文件 | 变更 |
| --- | --- |
| `main/modules/net/NetModule.hpp`、`NetModule.cpp` | `Runtime` 增加 `net::CellTimeSync cellTime`；新增 `[[gnu::noinline]] pollCellTime()`，在 `pollMqtt()` 之后、`pollHttpProbe()` 之前调用；取样锚点为 `esp_timer_get_time()/1000`（主机用 `nowMs`），新样本写入 `data.cellTime` 并记日志。三处断电路径（`stopBoot`、`serviceCutCleanup`、`serviceShutdown` 硬切）在 `engine.powerDown()` 之后调用 `cellTime.reset()`。`refreshMqttCa()` 在 CA 由可用变为不可用的边沿记一条 `mqtt: ca became unusable` 日志。 |
| `main/modules/net/NetCmds.cpp` | `net status` 在 `config` 行后输出 `ca_time <iso\|none> src=<gnss\|cell\|none> cell_age=<Ns\|n/a>[ conflict=1]`，4G 在位与否均显示。 |
| `main/app/NetBlock.hpp` | 仅改文件头注释：分配条件为 `kNormal` 且 `kCellular`（`BootBuffers.cpp:91-92`），含 Wi-Fi 配网模式；`static_assert` 未动。 |
| `tools/main_host_check/CMakeLists.txt` | `main_concurrent/main_preempt` 目标加入 `CellTime.cpp`、`TimeBase.cpp`。 |
| `tools/main_host_check/NetLogicCheck.cpp` | 白名单断言放行 `AT+QLTS=1/2`、`AT+CCLK?`、`AT+CTZU?`（含大小写），继续拒绝 `AT+QLTS=0`、`AT+CCLK="…"`、`AT+CTZU=1`、`AT+QNTP=…` 等。 |

`CMakeLists.txt` 用 `file(GLOB_RECURSE ... "modules/*.cpp")` 收集模块源码，`CellTime.cpp` 无需显式登记，链接已确认。`AT+QLTS` 等白名单条目在 `2573ad0` 已加入 `NetMailbox.cpp`，本阶段只补测试。

| 验证 | 结果 |
| --- | --- |
| `test/cellular` ASan/UBSan 构建 + `ctest` | **PASS**，8/8 |
| `tools/main_host_check` ASan/UBSan 构建 + `ctest` | **PASS**，261/261，含 `net_logic_check`、`fence_check` |
| `idf.py -B builds/s2-fw build`（ESP32，默认配置） | **PASS**，0 条编译器告警；`NetBlock.hpp:28` `static_assert` 通过 |
| `g7b_check.py --build builds/s2-fw` | **PASS**，0 `__cxa_guard_acquire` 符号 |
| `sha256sum -c docs/frozen.sha256` | **PASS** |
| `entry a1, N` 栈帧 | `pollMqtt` 0x200（512 B，与 Stage 1 构建相同）；`pollCellTime` 64 B；`poll` 128 B 不变 |
| `rtk_main.bin` | 1,894,272 B（`size`：text 1512437 / data 401439 / bss 46910，对比 Stage 1 构建 1505981 / 399563 / 46782） |
| `clang-format --style=file --dry-run --Werror` | **PASS**，6 个 C/C++ 文件 |
| `doc_check.py --base main` | **PASS**，23 个改动函数，0 不合格 |
| 串口与硬件实测 | **NOT_RUN** |

`CONFIG_RTK_TRACE_ENABLE=n` 档与 GNSS 关闭档未重编（Stage 2 任务未要求）。
