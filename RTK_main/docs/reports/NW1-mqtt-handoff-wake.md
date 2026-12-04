# NW1 MQTT 围栏交接主动唤醒

## 实现

- `FenceModule::postMqtt` 在临界区内发布请求指针和会话号，成功投递后在锁外通知已有的 kLink 所有者任务。未就绪或已有待处理请求时沿用原返回值。
- `FenceModule::serveMqtt` 发布围栏快照，按 release 语义写 `done`，随后调用启动期从 `mqttPort` 注入的回调。`Executors.cpp` 将回调接到 `NetModule::wake()`，复用 `wakeQueue(uartQueue)` 的非阻塞哨兵事件。kNet 仍由 `Requests::complete()` 按 acquire 语义读取结果。UART 队列满时已有事件可供 kNet 消费。
- 蓝牙模式保留 SPP 事件与可读状态检查。`BtLinkModule::wait` 收到进入等待前已挂起的通知时会跳过阻塞，进入阻塞后的通知也会唤醒任务。Wi-Fi/4G 路径使用 `ulTaskNotifyTake` 等待，沿用 `board::linkIdleWaitMs` 和原 tick 换算。执行器仍按原顺序处理命令及模块轮询。
- `WriteGuard`、`SettingAdmission`、事务会话判断、MQTT 协议、QoS、`max_inflight` 和 AT 流程沿用原逻辑，`recv/mode` 继续使用缓存模式。
- 主机回归用例覆盖 SPP 空闲时在 `wait` 之前收到通知，以及围栏完成回调读到已置位的 `done`。

## ESP32 资源

使用 `IDF_PATH=~/esp/esp-idf`（v6.1）、Xtensa GCC 15.2.0，将 `main` 的 `363b229` 归档到独立目录后重建。基线和 NW1 默认版的生成 `sdkconfig` 逐字节相同。分段数值来自 `idf.py size`，镜像取实际 `.bin` 字节数。

| 项（B） | `363b229` | NW1 默认版 | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,186,332 | 1,186,556 | +224 |
| Flash Data | 315,856 | 315,856 | 0 |
| Flash Code + Data | 1,502,188 | 1,502,412 | +224 |
| IRAM | 115,399 | 115,399 | 0 |
| 静态 DRAM | 100,441 | 100,457 | +16 |
| `rtk_main.bin` | 1,672,896 | 1,673,136 | +240 |

静态 DRAM 增量低于 64 B 上限，IRAM 增量为 0 B。`cpp_cost.py diff` 的 ELF 聚合口径为 text +224 B、data +16 B、bss +0 B、Flash +240 B、RAM +16 B。trace-off 镜像为 1,654,032 B。

## 门禁

| 检查 | 结果 |
| --- | --- |
| `clang-format --style=file --dry-run --Werror`（8 个变更的 C++ 文件） | PASS |
| `python3 -I tools/doc_check/doc_check.py --base main` | PASS，6 个改动函数，0 项不合格 |
| `sha256sum -c docs/frozen.sha256` | PASS，168/168 |
| `tools/main_host_check` 普通构建和 CTest | PASS，242/242 |
| `tools/main_host_check` ASan/UBSan 构建和 CTest | PASS，242/242，LeakSanitizer 保持启用 |
| `AGENTS.md` 其余主机套件（含 GNSS 全驱动变体） | PASS，普通与 ASan/UBSan 各 126/126 |
| `idf.py -B builds/nw1 build` 和 `size` | PASS，0 条编译或链接告警，资源见上表 |
| `builds/nw1-trace-off` 构建和 `size` | PASS，确认 `CONFIG_RTK_TRACE_ENABLE=n`，0 条编译或链接告警 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/nw1` | PASS，180 个自有目标文件，0 个 `__cxa_guard` 引用，ELF 异常/RTTI 符号 6/6 在既有白名单内 |
| `git diff --check` | PASS |

构建和门禁日志位于 `builds/nw1-logs/`。基线、默认版和 trace-off 版首次配置各有相同的 10 条 CMake 告警，涉及 `CMP0225` 和 SDK 组件私有 include 校验。Doxygen 门禁通过本机缓存的 lizard 1.26.1 运行。沙箱内 LeakSanitizer 附加线程返回 `EPERM`，已在沙箱外用同一批产物重跑并通过。

## 复审后补充测试

- `FenceCheck.cpp` 初始化 kLink 任务替身，断言首次 MQTT 投递将通知计数加一，邮箱占用时的拒绝保持计数。原完成回调继续通过 acquire 读取 `done`，用例核对首次完成恰好回调一次。
- `MainHostCheck.cpp` 和 `CMakeLists.txt` 新增 `net_wake` 场景，在 concurrent 和 preempt 两种策略下运行。先调用未绑定运行态和已绑定但 UART 队列为空指针时的 `wake()`。随后用静态队列运行 `wait(2000U)`，在 POSIX 条件变量等待前、持有队列锁时发出同步信号。唤醒线程经同一把锁入队，等待线程消费唯一的事件后返回，UART 溢出计数为零。此用例覆盖宿主队列的阻塞与消费，ESP32 调度和实际唤醒延迟仍待 HIL。
- 用普通构建逐个编译并运行六种变异。删除 `postMqtt` 的通知，`fence_check` 在通知计数断言失败。删除 `serveMqtt` 的回调或将其移到 `done.store` 前，`fence_check` 分别在回调次数和 `done` 断言失败。删除 `NetModule::wake()` 的入队调用、移除 `rt_` 空保护、把哨兵替换为 `UART_FIFO_OVF`，两种策略的 `net_wake` 分别因队列未消费、空指针崩溃、溢出计数递增而失败。逐项恢复源码后重建并通过全量回归。
- `cmake --build` 和 `ctest --output-on-failure` 均通过。普通和 ASan/UBSan 各 370/370，其中 `tools/main_host_check` 各 244/244，其余套件含 GNSS 全驱动变体各 126/126。ASan/UBSan 沿用 `AGENTS.md` 的编译选项。沙箱内定向运行遇到 LeakSanitizer 附加限制，沙箱外全量运行保留泄漏检查，并设置 `UBSAN_OPTIONS=halt_on_error=1`。
- `clang-format --style=file --dry-run --Werror`（两个改动的 C++ 文件）、`sha256sum -c docs/frozen.sha256`（168/168）及 `git diff --check` 均通过。

## 待 HIL（NOT_RUN）

1. 在同一台支持 4G 的设备上，用同一个 broker、SIM、配置、客户端和围栏数据，分别运行 `363b229` 与 NW1 默认版。蓝牙和 Wi-Fi/4G 启动模式各做一组 A/B，等 MQTT 上线稳定后再采样。
2. 每组对 `fence.list`、固定单页的 `fence.get`、单点 `fence.patch` 和 40 点 `fence.put` 各收集至少 20 次成功样本。每次用新请求 ID 并维持单条在途。写请求使用匹配的版本号，在两套固定有效数据之间交替写入。记录失败、超时和重试次数。
3. 客户端用单调时钟从发出请求前计到收到同一 ID 的业务响应。按操作和模式记录基线、NW1 的中位数与 P90（排序后第 `ceil(0.9 × 样本数)` 项）及差值。任务卡预期前三项的中位数降低 25–50 ms，40 点 `fence.put` 耗时基本稳定。实际延迟改善待测。

NW1 FINISHED
