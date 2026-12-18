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
| R2 有定位静默退避 30→300 s | PASS | 见下节窗边结果 |
| R1 无定位挂起后获得定位立即重连 | PASS | 见 2026-12-18 结果 |
| 真实 PointPerfect（`NEAR-RTCM`） | 见 2026-12-18 真实 PointPerfect 结果 | 获得定位后恢复一项因降雨 NOT_RUN |

收尾：设备已恢复 `34.150.68.236:2101` / `Office`（`streaming`）；VM 测试 caster 已停止（2103 无监听），脚本留在 `/home/rtk-mqtt-test/g8/gga_gated_caster.py`。

## HIL 结果（2026-12-17 20:32–20:58，窗边有定位，P2 `1825L0001`）

设备未接串口，经 MQTT（`cfg.get`/`cfg.set`、遥测）和 VM 测试 caster 日志观测。VM 2103 端口运行 `gga_gated_caster.py silent`，回 `ICY 200 OK` 后不发负载，挂载点 `G13S`。

| 项 | 结果 | 依据 |
| --- | --- | --- |
| R2 静默退避 | PASS | 7 次会话均在建链后 1–2 s 上行 GGA，30.4 s 静默后断开（第 5 次为 31.2 s）。上次断开到下次请求的间隔依次为 31、61、120、241、300、300 s。遥测定位为 `dgps`→`single`，卫星 20–26 颗 |
| 改配置解除等待 | PASS | `cfg.set` 设置 `ntrip.port=2101`、`ntrip.mount=Office`，返回 `applied:true`，`cfg_rev` 为 110。随后遥测 GGA 差分龄期回到 1–2 s，定位恢复 `dgps` |

收尾：设备为 `34.150.68.236:2101` / `Office`，VM 2103 静默 caster 已停止。

## HIL 结果（2026-12-18 09:59–10:12，室内开机后移至窗边，P2 `1825L0001`）

经 MQTT 和 VM 测试 caster 日志观测，时间为 VM UTC。VM 2103 端口运行 `gga_gated_caster.py`，收到 GGA 后才下发 RTCM，挂载点 `G13R1`。

| 项 | 结果 | 依据 |
| --- | --- | --- |
| R1 无定位挂起 | PASS | 室内开机，遥测 `fix:none`。00:59:27 经 `cfg.set` 切到测试 caster。00:59:21–00:59:51 的会话无 GGA 上行，0 字节，30.4 s 后断开。之后约 9 min 50 s 无任何重连请求 |
| R1 获得定位后立即重连 | PASS | 设备移至窗边。01:09:39 遥测仍为 `none`，01:09:44 首次为 `single`，同一秒 caster 收到 `GET /G13R1`，01:09:46 收到首个 GGA。01:09:54 遥测 `net_rtk:1`。会话持续 121.1 s，共下发 1254 B，直到改配置结束，期间无静默超时 |

遥测周期为 5 s，定位到建链的时延上限为 5 s。收尾：`cfg.set` 设为 `2101`/`Office`（`cfg_rev` 为 112），之后遥测恢复 `dgps`，差分龄期 0.5–1.5 s，VM 2103 caster 已停止。

## HIL 结果：真实 PointPerfect（2026-12-18 10:14–10:42 本地时间，窗边，P2 `1825L0001`）

时间为 VM UTC。凭据经 MQTT `cfg.set` 写入，未进仓库和日志。上海不在 PointPerfect Flex 覆盖区（见 G8），因此用 VM 中继 `ntrip_gga_relay.py`（2103 明文 → `ppntrip.services.u-blox.com:2102` TLS，`NEAR-RTCM`）观测会话，并分两轮改写 GGA。

| 项 | 结果 | 依据 |
| --- | --- | --- |
| 直连 2102 TLS | 仅观察 | 01:14:22 配置生效。遥测差分龄期从 19 s 持续增长到 74 s 以上，`net_rtk:0`，符合覆盖区外 0 字节。无会话侧日志，未单独判定 |
| R2：真实 PP 有定位但不下发 | PASS | GGA 保持上海原位置。6 次会话均上行 GGA（每次 29 条），`down=14B`（仅 `ICY 200 OK`），32.3–32.6 s 后断开。请求间隔 63、92、152、272、332 s，扣除会话时长后为 30、59、119、240、299 s，封顶 300 s。退避期间约 11% 的时间处于连接 |
| 有数据时不误判静默 | PASS | GGA 改写为台北。01:36:49 会话持续 88.9 s，下发 72,644 B、720 帧（1005/1032/1033/1074/1084/1094/1124/1230），CRC 错误 0，`net_rtk:1`，期间无 30 s 超时 |
| 运行中丢定位后挂起 | PASS | 01:37:17 遥测 `fix:none`（窗外降雨，此前已降至 7 星、HDOP 4.2）。GGA 停止后，PP 于 01:38:18 断开，相隔约 65 s。该会话有数据，设备于 01:38:21 按 L1 重试一次，`gga=0`，32.6 s 后断开。此后至 01:42:18 改配置，约 3 min 25 s 无重连，不再计费 |
| 真实 PP 下获得定位后恢复 | NOT_RUN | 降雨导致无法重新定位。该路径已由 2026-12-18 的测试 caster R1 覆盖 |

收尾：01:42:18 `cfg.set` 设为 `34.150.68.236:2101` / `Office`，清空 `ntrip.user`/`ntrip.pass`（`cfg_rev` 为 115），01:42:34 起遥测 `net_rtk:1`。VM 2103 中继已停止。
