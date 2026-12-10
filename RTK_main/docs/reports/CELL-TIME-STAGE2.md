# 4G 网络时间 Stage 2

适用 `esp-idf` profile。Stage 1 的 `CellTimeSync` 接入 `NetModule`，`net status` 增加只读 CA 时间行。

| 文件 | 变更 |
| --- | --- |
| `main/modules/net/NetModule.hpp`、`NetModule.cpp` | `Runtime` 增加 `net::CellTimeSync cellTime`；新增 `[[gnu::noinline]] pollCellTime()`，在 `pollMqtt()` 之后、`pollHttpProbe()` 之前调用；64 位开机毫秒 `esp_timer_get_time()/1000`（主机用 `nowMs`）在 `+QLTS` 的 OK 响应结算当下锁定为锚点；同一次应答出现多条 `+QLTS:` 视为歧义并丢弃，按既有退避重试。新样本写入 `data.cellTime` 并记日志。三处断电路径（`stopBoot`、`serviceCutCleanup`、`serviceShutdown` 硬切）在 `engine.powerDown()` 之后调用 `cellTime.reset()`。`noinline` 的作用是让该函数的栈帧独立于外层 `NetModule::poll()`，而不是缩小 `pollMqtt()`。MQTT 的 CA 失效观察与改绑已拆开：仅当 TLS 会话实际在用且可用 CA 变为不可用时，在边沿记一条 `mqtt: tls ca became unusable (<state>), closing session`，并在 AT 空闲窗口内于 `rt.fsm.poll()` 之前提前推进 MQTT（约 5.1 s 有界，`Runtime` 内以 16 位 64 ms tick 记截止，避免突破 `NetBlock` 静态预算），避免持续 NTRIP `QIRD` 饿死关闭序列；明文 MQTT 不受影响。 |
| `main/modules/net/NetCmds.cpp` | `net status` 在 `config` 行后输出 `ca_time <iso\|none> src=<gnss\|cell\|none> cell_age=<Ns\|n/a>[ conflict=1]`，4G 在位与否均显示。 |
| `main/app/NetBlock.hpp` | 仅改文件头注释：分配条件为 `kNormal`、板型有 4G 且蜂窝 UART 有效（`BootBuffers.cpp:91-92`），含 Wi-Fi 配网模式；`static_assert` 未动。 |
| `main/def/TimeDef.hpp`、`main/support/UtcTime.*`、`main/modules/ca/CaTime.*` | 公共时间类型、公历换算与 CA 时间仲裁不再依赖 `modules/fence/`；`SystemModule::poll()`（kLink）是 `ca::setTime()` 与 `data.caTime` 的唯一写入者，先读 `data.cellTime` 再取开机毫秒。 |
| `main/modules/ca/CaStore.cpp` | 槽位运行态 `expiredSticky`：已判定过期的 CA 在时间源丢失（`nullopt`）后仍为 `expired`，冷启动无时间仍为 `time_unknown`；替换、导入、删除复位；新的有效时间可恢复 `valid`。 |
| `tools/main_host_check/CMakeLists.txt` | `main_concurrent/main_preempt` 目标加入 `CellTime.cpp`，`test/cellular` 改链 `support/UtcTime.cpp`；新增 `mqtt_ca_stream_tls/plain` 场景。 |
| `tools/main_host_check/NetLogicCheck.cpp` | 白名单断言放行 `AT+QLTS=1/2`、`AT+CCLK?`、`AT+CTZU?`（含大小写），继续拒绝 `AT+QLTS=0`、`AT+CCLK="…"`、`AT+CTZU=1`、`AT+QNTP=…` 等。 |

`CMakeLists.txt` 用 `file(GLOB_RECURSE ... "modules/*.cpp")` 收集模块源码，`CellTime.cpp` 无需显式登记，链接已确认。`AT+QLTS` 等白名单条目在 `2573ad0` 已加入 `NetMailbox.cpp`，本阶段只补测试。

| 验证 | 结果 |
| --- | --- |
| `test/cellular` ASan/UBSan 构建 + `ctest` | **PASS**，8/8 |
| `tools/main_host_check` ASan/UBSan 构建 + `ctest` | **PASS**，265/265，含 `net_logic_check`、`fence_check`、`mqtt_ca_stream_tls/plain` |
| `idf.py -B builds/s2-fw build`（ESP32，默认配置） | **PASS**，0 条编译器告警；`NetBlock.hpp:28` `static_assert` 通过 |
| `g7b_check.py --build builds/s2-fw` | **PASS**，0 `__cxa_guard_acquire` 符号 |
| `sha256sum -c docs/frozen.sha256` | **PASS** |
| `entry a1, N` 栈帧 | `pollMqtt` 0x200（512 B）；`pollCellTime` 80 B（独立 noinline）；`serviceMqttCaClose` 96 B（noinline）；`poll` 128 B 不变；`CellTimeSync` 32 B |
| `rtk_main.bin` | 1,894,272 B（`size`：text 1512437 / data 401439 / bss 46910，对比 Stage 1 构建 1505981 / 399563 / 46782） |
| `clang-format --style=file --dry-run --Werror` | **PASS**，6 个 C/C++ 文件 |
| `doc_check.py --base main` | **PASS**，23 个改动函数，0 不合格 |
| 串口与硬件实测 | **NOT_RUN** |

`CONFIG_RTK_TRACE_ENABLE=n` 档与 GNSS 关闭档未重编（Stage 2 任务未要求）。
