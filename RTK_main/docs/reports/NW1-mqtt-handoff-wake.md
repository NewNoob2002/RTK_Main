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

## HIL — P2 4G MQTT 延迟 A/B（2026-12-04）

P2 v1.41，SN `1826M0056`，使用同一 SIM、围栏内容和 VPS（`34.150.68.236:8883`，MQTT TLS 1.2）。两组均在 `radio=wifi` 下采样，以覆盖 kLink 的 Wi-Fi/4G 等待分支。设备的 MQTT 走 EC600U 4G，主机通过 `wlan1` 连接 SoftAP 执行 OTA，`wlan0` 维持办公网络。

### 镜像与 OTA

| 组 | 源码 | 固件标识 | 应用镜像 SHA-256 |
| --- | --- | --- | --- |
| A | `main@363b229` | `V3.1.0`，1,672,336 B，`app1 valid` | `65bdc301326b3fd5149977be639e42098dbc5b1e76491fe32b26a61ed36e0403` |
| B | `feat/nw1-handoff-wake@2827d77` | `V3.1.0`，1,672,576 B，`app0 valid` | `d94ccb70179564adb7cd5a4d4f8c175032ca279401fe768209b2038269ca0b8b` |

- 台架原镜像显示 `V3.1.0`、DEV 档、trace 编入，源码提交无法从控制台确认。测试前 MQTT 为 `backoff`、`last_error=5`。刷入带 VPS CA 的 A 后恢复上线。
- ESP-IDF v6.1（本机 `~/esp/esp-idf`），用 `idf.py build` 重建独立的 A/B 目录。两组默认版 `sdkconfig` 逐字节一致，均内嵌同一 VPS CA 并启用 trace。默认 A/B 与另建的 B trace-off 版编译、链接均为 0 告警，首次配置各有 10 条已知 CMake 告警（CMP0225 及 SDK 组件校验）。冻结文件校验 168/168 通过。
- 两次 `POST /ota` 首次均返回 HTTP 200；串口确认写入长度、OTA 软件重启、新运行槽与 `state=valid`。A/B 镜像及构建、串口日志见 `RTK_main/builds/nw1-hil-*/` 和 `/tmp/opencode/nw1-hil/`。

### 测量

- 从 VPS 上通过现有 `fence-svc` 的诊断接口发起操作，按服务端分配的 ID 串行执行 QoS 1 请求。VPS MQTT 订阅者对同一 ID 的 `req` 和 `resp` 使用单调时钟计时。JSONL 同时保留服务端内部 `serviceMs`，可交叉核对。
- 每组按 list → get → patch 顺序各采 20 次。每次发起前等待约 1.25–1.70 s；服务端正常对账也走同一设备锁。读取固定槽 1 的第 0 页（总页数 1）。用当前 `if_ver` 交替将槽 1 的 `led_warn` 写为 0 和 1，第 20 次恢复原值 1。
- 每个成功样本保留首发的完整端到端延迟。P90 取升序后第 18 个值。下表单位为 ms，Δ 为 B−A，正数表示变慢。原始采样见 `/tmp/opencode/nw1-hil/latency.json`，按请求 ID 的明细见 `a-measure.jsonl` 和 `b-measure.jsonl`。

| 操作 | 中位数 A / B / Δ | P90 A / B / Δ | 最小 A / B / Δ | 最大 A / B / Δ |
| --- | ---: | ---: | ---: | ---: |
| `fence.list` | 326.7 / 250.5 / -76.1 | 666.5 / 279.9 / -386.6 | 284.4 / 193.3 / -91.1 | 2809.3 / 502.5 / -2306.8 |
| `fence.get` | 309.4 / 238.9 / -70.6 | 362.8 / 253.1 / -109.6 | 201.6 / 190.1 / -11.5 | 2906.7 / 259.9 / -2646.9 |
| `fence.patch` | 516.3 / 451.7 / -64.6 | 563.9 / 473.9 / -89.9 | 304.2 / 275.4 / -28.9 | 1011.9 / 737.1 / -274.8 |

两种计时口径均观察到三项延迟下降。服务端内部中位数 A → B 分别为 list 333.5 → 252.5 ms、get 314.5 → 240.5 ms、patch 558.5 → 494.0 ms。本轮实测中位数降幅为 64.6–76.1 ms，高于任务卡预期的 25–50 ms。基线 list/get 各有接近 3 s 的长尾样本。顺序 A/B 包含 4G 和服务端调度波动，且只各运行一轮，无法从本数据单独估计任务唤醒的贡献。

### 设备与数据复核

| 采样结束时 | A | B |
| --- | ---: | ---: |
| MQTT `connects` / `rx_msgs` | 1 / 272 | 1 / 268 |
| MQTT `rx_dropped` / `pub_fail` | 0 / 0 | 0 / 0 |
| 内部堆当前可用 / 启动后最低 / 当前最大块（B） | 68,924 / 57,808 / 65,536 | 68,988 / 57,860 / 65,536 |
| `uart.4g` 高水位（B，容量 1,024 B） | 301 | 308 |
| `uart.4g` `fifo_ovf` / `buffer_full` | 0 / 0 | 0 / 0 |
| 采样期间意外重启 / panic | 0 / 0 | 0 / 0 |

- 两组各 60 个样本全部首次应答，业务失败、超时、请求重试均为 0。两组堆水位均通过设备内置预算检查，采样期间串口只见连续运行，OTA 和模式切换触发计划内的软件重启。
- 四次快照的 8 条已使用围栏记录 CRC32 和内容 SHA-256 一致，空槽保持空闲。按协议，40 次成功 patch 使 `set_ver` 从 77 经 97 增至 117，槽 1 的版本累计递增 40。最终恢复启动前的蓝牙模式，NW1 继续运行于 `app0 state=valid`，MQTT 在线。重启后再读 8 条记录，确认内容哈希及 `set_ver=117`。主机 `wlan1` 恢复原连接。
- 蓝牙模式下的延迟 A/B 和 40 点 `fence.put` 延迟采样为 NOT_RUN。

NW1 FINISHED
