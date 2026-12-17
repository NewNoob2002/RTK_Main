# G13 NTRIP 连接管理

## 设计与改动

- components/cellular/include/cellular/NtripClient.hpp 和 components/cellular/src/NtripClient.cpp 在 opened 时开始记录定位和负载，累计流量统计保持原语义。仅 streaming 静默超时触发等待。计时使用有符号差，退避封顶 300 s。
- main/modules/net/NetModule.cpp、NetModule.hpp 复用发送前的定位复核，独立 256 B 栈缓冲避开 HTTP 探测和异步发送。等待时关闭槽，不登记 L1 重试。G11 恢复保留两种等待，避免网络抖动缩短计费间隔。有效定位解除 R1 后同轮尝试打开，实际建链仍受关槽、承载及 TLS 准备影响。拉表可独立打开。
- main/def/NetDef.hpp 和 main/modules/net/NetCmds.cpp 为控制台快照提供 wait、remaining_ms、silent_count。waiting_fix 无截止时间，剩余值为 0。silent_backoff 表示 R2。仅在等待原因变化时记录日志。未改 NVS、冻结契约或外部遥测。恢复策略见 docs/adr/ADR-0021-cellular-ec600u.md。
- test/cellular/TestNtripClient.cpp 覆盖过期及门控拒绝、定位唤醒、中途定位、退避序列和回绕、收到数据清零、普通 caster 数据后超时及配置重置。

## 未决与 HIL

网页及 MQTT 是否新增字段待协议确认。HIL 为 NOT_RUN，未授权烧录或串口。授权后按以下步骤验证。

1. 室内无定位启动 PointPerfect Flex，记录首次成功响应和 30 s 超时，检查 waiting_fix、槽释放及无 GGA 上行。保持至少 10 min，期间恢复一次蜂窝链路并单独拉表，确认无串流重开。
2. 移至室外，记录首个通过门控的 GGA、发起打开、连接成功和首个 RTCM 的时间，分别计算调度和建链时延。确认无额外退避及计数归零。
3. 用成功响应但不发负载的测试源保持有效定位，核对各轮退避至 300 s，检查手动启停和改配置可解除等待。
4. 切换 Office，无定位冷启动，确认直接接收 RTCM，无 GGA 上行。有数据后停流 30 s，确认按 L1 重试。

## 验证

设置 IDF_PATH=$HOME/esp/esp-idf-v6.1 和 IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.13_env，运行 tools/ci/run_gates.sh 全量门禁，基线 317e7c7。沙箱内 LeakSanitizer 和本地监听受限，改在沙箱外执行。中间版本出现复杂度、栈帧和 NetBlock 预算失败，拆分函数并改用 GNSS 查询上限后复跑，最终 69 PASS，0 FAIL。默认固件 1757408 B，pollStreamWait、pollNtrip、publishStatus 静态栈帧分别为 304、320、432 B，实机栈水位未测。

| 门禁 | 结果 |
| --- | --- |
| G1-frozen | PASS |
| G2-host | PASS |
| G2b-host-asan | PASS |
| G2-app_fw | PASS |
| G2b-app_fw-asan | PASS |
| G2-services | PASS |
| G2b-services-asan | PASS |
| G2-stream_demux | PASS |
| G2b-stream_demux-asan | PASS |
| G2-bt_reconnect | PASS |
| G2b-bt_reconnect-asan | PASS |
| G2-cli | PASS |
| G2b-cli-asan | PASS |
| G2-gnss | PASS |
| G2b-gnss-asan | PASS |
| G2-nvs_store | PASS |
| G2b-nvs_store-asan | PASS |
| G2-web_proto | PASS |
| G2b-web_proto-asan | PASS |
| G2-settings | PASS |
| G2b-settings-asan | PASS |
| G2-ota | PASS |
| G2b-ota-asan | PASS |
| G2-cellular | PASS |
| G2b-cellular-asan | PASS |
| G2-main_host_check | PASS |
| G2b-main_host_check-asan | PASS |
| G2-t13_host_check | PASS |
| G2b-t13_host_check-asan | PASS |
| G2-gnss-all | PASS |
| G2b-gnss-all-asan | PASS |
| G2c-t13_host_check-tsan | PASS |
| G2-oled_sim-present | PASS |
| G2-external_speak | PASS |
| G2b-external_speak-asan | PASS |
| G2-webui | PASS |
| G2-fence-test | PASS |
| G5-format | PASS |
| G6-doc_check | PASS |
| G6b-arch_lint | PASS |
| G6c-arch_lint_tests | PASS |
| G6d-mqtt-spec | PASS |
| G6e-coredump-tests | PASS |
| G6f-budget_gate_tests | PASS |
| G6g-web-load-selftest | PASS |
| G3-idf | PASS |
| G3d-size-budget | PASS |
| G3-sdkconfig-fresh | PASS |
| G3c-kconfig-invariants | PASS |
| G3-idf-trace-off | PASS |
| G3-idf-wifi-off | PASS |
| G3-idf-ota-off | PASS |
| G3-idf-production | PASS |
| G3d-size-budget-production | PASS |
| G3c-kconfig-production | PASS |
| G3-idf-console-none | PASS |
| G3-idf-none-wifi | PASS |
| G3c-kconfig-none-wifi | PASS |
| G3-idf-comnav | PASS |
| G3b-rtk_pure-esp32 | PASS |
| G3b-rtk_pure-esp32c3 | PASS |
| G3b-rtk_spp_peer | PASS |
| G3b-external_speak | PASS |
| G5b-tidy | PASS |
| G7b-runtime | PASS |
| G7b-runtime-production | PASS |
| G7c-no-cli-deps | PASS |
| G7d-stack-budget | PASS |
| G7d-stack-budget-production | PASS |

## HIL 结果（2026-12-17 18:45–18:59，室内无定位，P2 `1825L0001`）

| 项 | 结果 | 依据 |
| --- | --- | --- |
| SoftAP 网页 OTA（`builds/g13-hil/rtk_main.bin` 1,757,296 B，SHA-256 `bd4bf423…50cd2`） | PASS | `POST /ota` HTTP 200，39.5 s；重启后 31.5 s `<ota> confirmed running image`，`radio=bt` |
| `ntrip status` 新字段 | PASS | `wait none` / `remaining_ms 0` / `silent_count 0` |
| R1 无 GGA 挂起 | PASS | HK VM 2103 端口临时测试 caster（回 `ICY 200 OK`，收到 GGA 才下发）：会话 30.4 s 0 字节后 `ntrip: wait none->waiting_fix`、`state streaming->error error=timeout`；之后约 8 min 无任何重连（caster 日志仅 1 次 `/G13` 请求） |
| 配置变更退出挂起 | PASS | 改回 `2101`/`Office` 后立即 `streaming`，`wait none`，RTCM 正常 |
| R1 有定位后立即重连、R2 静默退避 30→300 s | NOT_RUN | 需室外有定位 |
| 真实 PointPerfect（`NEAR-RTCM`）室内/室外 | NOT_RUN | 需导入凭据，待室外测试 |

收尾：设备已恢复 `34.150.68.236:2101` / `Office`（`streaming`）；VM 测试 caster 已停止（2103 无监听），脚本留在 `/home/rtk-mqtt-test/g8/gga_gated_caster.py`。
