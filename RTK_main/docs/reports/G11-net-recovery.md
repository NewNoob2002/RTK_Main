# G11 网络恢复时延（REQ-006、021）

基线 `b1a9ca6`，ESP32 / ESP-IDF v6.1.1。**三种场景改前、改后均无有限的端到端最坏时间，≤10 s 未验收。** 即使只发生一次 PDP 掉线，首次 L2 冷却也已占满 10 s。以下均为源代码定时器预算，非实测。时间从固件识别状态变化开始，外部断网持续时间、任务调度、AT 共享排队、重同步、配置变更、CA 更新及新的失败均可能增加耗时。路径相对 RTK_main，行号按本次修改后源码。

## 分场景结论

| 场景 | 改前 | 改后 |
| --- | --- | --- |
| A 短掉 PDP，收到 pdpdeact | L2 首轮等 10 s，单轮含重拨命令预算约 203 s。PDP 就绪后两服务首试均无额外退避，但 MQTT 再失败可能等 60 s | L2 不变，两服务首试仍为 0 s 额外退避，MQTT 再失败等 1 s |
| B PDP 在线，服务器不可达 | broker 恢复时可能剩余 60 s 退避。串流槽重开不唤醒 MQTT。caster 连续失败依次等 2/4/8/16 s，第五次升级 L2 | broker 单独故障最多剩余 30 s 退避。串流槽重开成功时，已在退避的 MQTT 剩余等待降至 0 s。caster 策略不变 |
| C 模组重启或 L3 | 重启 URC 直接同步，自动 L3 断电保持 30/60/120/300 s，再同步、查卡、注册和激活；就绪后同 A | 同样的 L3 时间；PDP 就绪后立即尝试，MQTT 再失败从 1 s 起 |

B 中若服务器在一条未完成的命令期间恢复，仍须等待该命令结果或超时及必要的清理。表中 30 s 只限制单次退避。PDP、caster、broker 都可能持续失败，反复触发新的周期。

## 各阶段的等待依据

- **断开至检出**。模组 URC 可以直接触发状态变更。无 URC 时，`components/cellular/include/cellular/Policy.hpp:43–52` 和 `components/cellular/src/LinkFsm.cpp:490,1569–1599` 给出 30 s 巡检间隔，注册丢失持续 180 s 升 L3。巡检不直接验证服务器。NTRIP 连续静默 30 s 超时（`components/cellular/include/cellular/NtripClient.hpp:54`、`components/cellular/src/NtripClient.cpp:505–515`）。MQTT keepalive 配置 60 s（`main/modules/net/MqttClient.cpp:1476`），模组上报时间无固件保证。物理断开到检出无统一上界。
- **检出至 PDP 就绪**。`LinkFsm.cpp:2149–2158,817–839,495–499,1431–1477,1494–1562`，`Policy.hpp:39,51,77–85`。pdpdeact 进入强制去激活的 L2，CPIN 查询 1 s 与冷却并行。假设每步首次提交成功，首轮 10 + QIDEACT 40 + 可选 QICSGP 1 + QIACT? 1 + QIACT 150 + 查 IP 1 = 203 s。L2 策略上限 120 s，普通连续激活失败第三次就升 L3，前三次冷却为 10/20/40 s。Ready 清 L2/L3 计数（849–858）。
- **模组恢复**。`LinkFsm.cpp:749–765,774–809,866–883,1259–1260,1328–1357`、`Policy.hpp:40–48,56`。自动 L3 最长单次保持 300 s，人工复位最短 2 s。上电等待 0.5 s 包含在 10 s 同步窗口内，切波特率可将余量延至 5 s。SIM 每 2 s 轮询，无卡等待可重复；注册窗口 180 s，超时重新 L3。若首次查卡成功、无强制去激活，注册后 PDP 单轮命令最多 153 s。重启 URC 自身不加 L3 冷却。
- **PDP 至 NTRIP**。`LinkFsm.cpp:645–666,1636–1705,1927–1937,378`、`Policy.hpp:38,50,80–85,96`。原有 notifyAllClosed 已把有效槽改为 WantOpen 并清除期限及失败数。L1 表的名义上限为 60 s，第五次失败升级，实际单次最长 16 s，四次共 30 s。收到数据才清失败数，避免 TCP 成功后随即被断开而持续快重试。可选旧槽清理 10 s，TLS 七条配置各 1 s（LinkFsm.cpp:26–34），打开结果期限从提交起 150 s。打开成功后即进入 Requesting（NtripClient.cpp:193–200），请求最多 448 B，按 256 B 至多两次发送，各 5 s（`main/modules/net/NetModule.cpp:1098–1135`）。静默计时从打开开始，收包刷新，不能把 30 s 当作整个响应上限。两次认证失败停止自动尝试（NtripClient.hpp:56,207–210）。
- **PDP 至 MQTT**。`main/modules/net/NetModule.cpp:1553,1825–1828,1894–1909`，两服务共用 AT，先调度 NTRIP，MQTT 不依赖串流成功，轮询睡眠上限 50 ms 不代表通道可用期限。`MqttClient.cpp:34–46,210–225,941–958,1284–1301` 中普通命令 0.6 s，带载荷 1.3 s，CA 上传 3.5 s。AT 完成后另等 OPEN 120 s、CONNECT/SUBSCRIBE/上线发布各 25 s（异步预算合计 195 s），失败清理 CLOSE 结果可等 30 s。按 `MqttProto.hpp:48–74`、`MqttClient.cpp:1435–1514` 的正常成功路径，明文单轮预算为 11 × 0.6 + 2 × 1.3 + 195 = 204.2 s，TLS 加查 CA 和七条配置为 209 s，若还需删除和重传 CA 则为 213.1 s。两服务都恢复的时刻取二者较晚值，不把并行等待相加。

## 实现与测量口径

- `MqttClient.cpp:35,456–463,642–655,802–810` 在 PDP 未就绪时清失败数，成功上线仍清零。选择 30 s 封顶，将持续失败时单次最大空等减半，同时保留 1/2/4/8/16/30 s 指数退避，稳定封顶时每分钟约两次尝试（不计命令耗时和链路恢复事件）。没有实测支持更短间隔。未改 L2/L3、协议、NVS 或冻结文件。
- `NetModule.cpp:412–436`、`MqttClient.hpp:115–121` 在串流槽从错误状态重开时只唤醒退避中的 MQTT，不中断在途、关闭或在线会话。首次打开及源表不触发。原有 NTRIP 请求偏移清零后即可重发。立即指无需等待旧退避，仍遵守 AT、CA 与配置门控。
- `NetModule.cpp:1913–1921` 每轮采样，`main/def/NetDef.hpp:117–163` 用固定大小值和 DataCenter 锁保护，状态改变才写入，无每轮堆分配。控制台 `net status`（4G 在位）和 `mqtt status` 末尾追加相同字段（`NetCmds.cpp:97–104,167,470`）。未在 docs/web 或 docs/protocol 找到这两个命令的输出清单。
- `recovery_valid=0` 表示尚无掉线。任一被观察到的下降沿重置样本，包括主动停用、重新配网和后续再次掉线。`last_down_ms` 为最近一次下降沿的 32 位开机毫秒。`pdp_recovery_ms`、`ntrip_recovery_ms`、`mqtt_recovery_ms` 分别为从该时刻到 configReady、Streaming、Online 的累计毫秒。未受影响为 0，未恢复或未启用为 4294967295。仅在一次 32 位计时周期内解释，支持跨回绕；新下降沿覆盖旧样本，同一轮内消失又恢复的状态可能漏采。Streaming 不代表已收到有效 RTCM 或定位已固定。

## 验证

主机假 UART 覆盖 `test/cellular/TestLinkFsm.cpp` 的 16 s 退避中掉 PDP、重建后 1 s 内模拟重开、连续失败升级与收数据清零，以及 `test/cellular/TestMqtt.cpp` 的退避前 1 ms 不重试、30 s 封顶、两种恢复唤醒、成功清零、跨回绕乱序恢复及单服务掉线。主机时间由测试驱动，不是设备实测。

全量运行 `tools/ci/run_gates.sh --base b1a9ca6`，IDF_PATH 指向 ~/esp/esp-idf-v6.1（v6.1.1），使用 idf6.1_py3.13_env。首次沙箱运行遇到 LeakSanitizer 的 ptrace 限制，改在沙箱外完整复跑。初版重复存储样本使 NetBlock 超预算 24 B，改为只使用 DataCenter 槽后通过原静态断言，未调整预算。最终结果如下。

```text
G1-frozen                    PASS
G2-host                      PASS
G2b-host-asan                PASS
G2-app_fw                    PASS
G2b-app_fw-asan              PASS
G2-services                  PASS
G2b-services-asan            PASS
G2-stream_demux              PASS
G2b-stream_demux-asan        PASS
G2-bt_reconnect              PASS
G2b-bt_reconnect-asan        PASS
G2-cli                       PASS
G2b-cli-asan                 PASS
G2-gnss                      PASS
G2b-gnss-asan                PASS
G2-nvs_store                 PASS
G2b-nvs_store-asan           PASS
G2-web_proto                 PASS
G2b-web_proto-asan           PASS
G2-settings                  PASS
G2b-settings-asan            PASS
G2-ota                       PASS
G2b-ota-asan                 PASS
G2-cellular                  PASS
G2b-cellular-asan            PASS
G2-main_host_check           PASS
G2b-main_host_check-asan     PASS
G2-t13_host_check            PASS
G2b-t13_host_check-asan      PASS
G2-gnss-all                  PASS
G2b-gnss-all-asan            PASS
G2-webui-certs               PASS
G5-format                    PASS
G6-doc_check                 PASS
G6b-arch_lint                PASS
G6c-arch_lint_tests          PASS
G3-idf                       PASS
G3-sdkconfig-fresh           PASS
G3-idf-trace-off             PASS
G3-idf-wifi-off              PASS
G3-idf-ota-off               PASS
G3-idf-production            PASS
G3-idf-console-none          PASS
G3-idf-none-wifi             PASS
G3b-rtk_pure-esp32           PASS
G3b-rtk_pure-esp32c3         PASS
G5b-tidy                     PASS
G7b-runtime                  PASS
G7c-no-cli-deps              PASS
rtk_main.bin 1727136 B
---- summary (base b1a9ca6) ----
49 passed, 0 failed
```

## HIL — NOT_RUN

未连接硬件。获台架授权后，在蜂窝板启用两项服务并确认初始串流和在线。每轮记录版本、信号、TLS、外部故障开始及撤除时刻、状态输出、首个有效 RTCM 与 broker 在线证据，保存每个下降沿，分别统计断开至恢复和故障撤除至恢复的中位数、最大值、超过 10 s 次数及未恢复次数。每轮等稳定后再做下一轮。

1. 短掉 PDP 做 5 次。按台架允许的天线操作规程断开并恢复天线，确认是否实际出现 pdpdeact，无 PDP 下降沿的样本单列。
2. 服务器故障分别对 caster、broker、两者同时各做 5 次。保持蜂窝可用，阻断测试端点至出现退避后解除，核对重开时 MQTT 唤醒及持续故障时重试间隔。若升级 L2，单列该样本。
3. 模组重启做 5 次，自动 L3 故障注入另做 5 次。分开记录重启 URC、断电保持、同步、注册、激活及服务恢复时间，勿把人工复位当成自动 L3。
