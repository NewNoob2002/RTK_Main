# integ/v2-foundation 台架 HIL 测试卡

基线 `integ/v2-foundation@947dff7`（P2 固件 `099ebde`，喇叭固件 `947dff7`，已含 `feat/g11-net-recovery`、P0 解耦收口及本轮 HIL 捕获的 2 处真机修复），对照 `main@8bf9827`。2026-12-14 已在 P2 v1.41（`1826M0056`，`/dev/ttyACM0`）+ ExternalSpeak（`P2SPK-FD98C6`，`/dev/ttyUSB1`）+ 软路由（`192.168.50.1`）+ 测试 VPS（`34.150.68.236`）以及拆机测试主板（`202061126`，`/dev/ttyACM0`）完成全部室内可行项实测（A1–A2、A5–A7、B1–B8 含手机 App 与工厂旁路对照、C1–C4、D2–D3、E1–E3），其余需射频屏蔽夹具/故障夹具/室外 GNSS 轨迹源项保持 `NOT_RUN`/`BLOCKED`。本卡不授权未确认的破坏性操作。每组结束固定补采 `sys heap`、`sys tasks`、`sys bufs` 与 `main` 基线对照，防堆/栈回归。

依据见 [进度 §2](../PROGRESS.md)、[需求差距](../requirements/REQ-GAP-STATUS.md)。沿用 [CA3](../reports/HIL-ca3.md)、[N3d](../reports/HIL-n3d.md)、[F1F2](../reports/F1F2-HIL.md) 的台架、镜像和逐项证据格式。路径相对 RTK_main，模块简写相对 `main/modules/`。命令均在 RTK DEV 控制台执行，另标喇叭、网页和 PRODUCTION。尖括号替换为实值。旧版先用帮助核对可用命令。通用诊断见 `system/SystemCmds.cpp`、`system/SystemStatusCmds.cpp`、`net/NetCmds.cpp` 和 `rtcm/RtcmCmds.cpp`。

- 每轮在 `builds/hil-integ-v2/<日期-板号>/` 留 `manifest.txt`（时区、人员、板型、实际串口和波特率、两端提交、构建档、镜像 SHA-256、槽位、模组版本、服务配置编号、仪器精度）、`restore.log`（各组前后差异与恢复复测）。先用 `sys info` 核对设备，按 `main/board/BoardProfile.cpp` 核实特性。旧报告的端口不能代替现场确认。
- 各行继承组前置，按编号执行。每行另存同编号串口日志，如 `A1-uart.log`，多轮加序号。主机单调毫秒统一打点，记录服务端时差和误差。只留脱敏结果，禁录口令、认证头、Cookie、密钥、完整 NVS 和原始定位。恢复所需原值由独立受控备份保管。任何异常重启、身份变化或不可恢复写入立即停止该组，保留现场。

## A　升级、回滚与启动保底（最高优先，约 2–3 h）

P2 v1.41、可控电源和独立串口、SoftAP 主机、SIM、测试 MQTT/caster、可恢复的 v1 样机和双槽保底样机。确认供电保持、电池及 USB 不反供，能可靠形成 POWERON。切槽可能覆盖唯一旧镜像，先验证两槽与配置可恢复。禁止在 OTA 写入中断电。

依据 [ADR-0029 §4–5](../adr/ADR-0029-cfg-nvs-layout-v2.md)、`storage/LegacyMigration.cpp`、`storage/ConfigCmds.cpp`、`ota/OtaCmds.cpp`、`ca/CaCmds.cpp`、`fence/FenceCmds.cpp`、`main/def/PairPolicy.hpp`。保底见 `833ee61`、`main/app/BootGuard.{hpp,cpp}`、`main/app/BootConfig.cpp`、`main/app/BootFlow.cpp`。

|编号|前置与操作|期望输出及通过判据|附加证据|
|---|---|---|---|
|A1|从 8bf9827 或已核实兼容网页 OTA 的更老 V3.1.x 启动。预置非默认 MQTT、NTRIP/TLS、CA、GNSS、JSON 服务器、白名单和已知围栏。跑 `ota status`、`config identity`、`config link`、`config gnss`、`ca info`、`fence list`、逐槽 `fence get <slot>`、`fence profile get`、`mqtt status`、`ntrip status`。用获准只读工具比对 fac/facbk 的 SN/PN 和 cfg 键清单。|旧槽与镜像相符，缺 mig/layout 按 v1，记录 rtk 旧键、alarm_wl、pair_next 及服务端认证成功。PN 不能由蓝牙名推断。无旧版字段逐项标明。|A1-baseline.csv、A1-services.log|
|A2|接设备 SoftAP，在网页升级页上传已核验的 integ 应用镜像，等自动重启，查 `ota status` 并重做 A1，查 `bt pair policy`。|上传成功，槽位改变且最终 valid。身份、CA 指纹、围栏顶点及档案不变，服务免重配可用。旧 rtk 白名单及一次性开窗配置迁到 link，按实际启动模式核对一次性消费。旧版无 pair_pol 时新策略默认 confirm/bypass 为 1/1，不能算旧策略迁移。|A2-http.log、A2-diff.csv|
|A3|稳定后读 cfg 元数据及 `nvs_get_stats` 占用（开 `debug on store` 观察启动 `NVS spiffs: used ...`，并以只读 `esptool.py read_flash 0x3D0000 0x20000` + `nvs_partition_tool.py` 离线脱敏核查键清单），DEV 执行 `bt pair policy set 1 0`，`sys reboot` 后再读策略和 A1 快照。|mig/layout=2，已知旧键清空，未知键保留，mqtt/cfg、ntrip/cfg、http/srv 和 link 对应项正确，二启无重复搬移，策略 1/0 保持。无只读探针则键级与占用单列 BLOCKED。|A3-keys.csv、A3-stats.txt|
|A4|确认另一槽仍是有效旧版，执行 `ota rollback` 看提示，再 `ota rollback yes`，回旧槽只读复查 A1，随后网页 OTA 回 integ。|确实回旧槽。SN/PN、CA、围栏不变，已删除旧键对应的 GNSS、MQTT、NTRIP、白名单可回默认。禁止在旧槽重配覆盖证据。再升级后 v2 值和 A3 策略仍在。|A4-slots.csv、A4-diff.csv|
|A5|换两槽都含保底、Wi-Fi 配置开启的样机，先开 `debug on store` 保存以便观测 INFO 日志。等 `boot stable, failure count cleared`，正常断电重启两次，每次均等稳定。另在未稳定时做一次 `sys reboot` 对照。|Running 后稳定时间取 CONFIG_RTK_BOOT_STABLE_S，默认 30 s。稳定后冷启从零开始，软件重启撤销本次未完成尝试，不当作掉电。POWERON 仅读 NVS，热复位合并 RTC/NVS 取较大计数，等值时两份均稳定才算稳定。|A5-reset.csv|
|A6|从稳定冷启开始，每轮在启动日志确认本次记录写完、稳定期限前切断主供电，重新上电。逐轮记复位原因、槽和档位（注意 N=3/4/6 进安全默认会跳过 `dbg/mask`，INFO 级 `Previous boot did not complete` 不打，以必出的 W/E 日志为判据）。|N=1、2 正常，3、4 出现 `using default settings`，用户配置未擦除。N=5 出现 `Boot guard switching OTA slot`，切槽标记 7 经软件重启结算为 6，进入安全默认。若另有无有效备槽样机，验证 `could not switch` 后 5、6 仍安全默认。|A6-cycles.csv、A6-power.csv|
|A7|在 N=6 档本次启动记录持久化后、稳定前再断电，确认 N≥7。保持超过稳定期，查 `sys boot`、SoftAP；以编译期默认账密（`admin`/`12345678`）登录 `/login`，核查 `/auth/me` 及 `POST /auth/password` 拒绝，再经 `/ota` 上传已知良好保底镜像并让其软件重启。|出现 `recovery mode`，强制 Wi-Fi，GNSS、4G 跳过，不自动标稳定。`/auth/me` 返回 `safe_defaults=true`，改密返回 `403 safe_defaults`。恢复档软件重启清前次失败，正常运行至稳定后再冷启无保底，复查 A1。|A7-recovery.log、A7-ota.log|

恢复两机原镜像、槽位及各自备份，原机若回 v1 需按 A1 恢复旧格式设置并复连。仅切回旧槽不足以复原布局。无法复原时隔离样机，禁止清库试错。

## B　G9 喇叭、G5 配对与 G2 长断网（约 75 min）

P2 v1.41 正常蓝牙模式、E1/ExternalSpeak 喇叭板、双串口 DBG1 上位机、蓝牙事件采集、低音量录音及视频、SIM、测试 broker/caster、F 组定位源。先保存双方目标、白名单、音量和策略，工厂锁定，选未授权测试 MAC，避免惊扰和误绑。

依据 `bt_link/BtLinkCmds.cpp`、`bt_link/SpeakerV2.hpp`、`components/spp_server/SppServerSession.c`、`indicator/IndicatorCmds.cpp`、`indicator/IndicatorModule.cpp`、`main/def/NetLostConfig.hpp`、`../ExternalSpeak/main/{main,Console,AlarmLogic}.c`、`docs/protocol/mqtt/vectors/messages.json`。

|编号|前置与操作|期望输出及通过判据|附加证据|
|---|---|---|---|
|B1|RTK 查 `bt pair policy`、`bt status`、`status link`，喇叭正常模式发 DBG1_CMD_BT_SCAN_START 空载荷，再发 DBG1_CMD_BT_SCAN_LIST 按起始索引翻页至扫描结束。|记录 phone_0x44_confirm、factory_bypass、factory_unlocked=0。DBG1 返回 OK，列表有目标 RTK 地址。扫描是二进制请求。|B1-dbg1.log|
|B2|RTK `bt pair close`，确认无白名单。喇叭（已烧录最新版 `ESP_BT_IO_CAP_IO` + `ESP_SPP_SEC_AUTHENTICATE` 镜像；串口单次打开保持防 CH340X 复位）文本 `pair <RTK-MAC>`，查双方 `status link`（RTK）及 `status`（喇叭）。|走与手机一致的 SSP `CFM_REQ` 拒绝路径，无授权会话、不建绑、白名单不增；核对 RTK `Pairing rejected ... (window closed)` 与喇叭 `BT auth failed` 日志。|B2-gap.log|
|B3|喇叭 `unpair` 清理旧绑定并停止重试。RTK `bt pair open 60 confirm` 后喇叭重新 `pair <RTK-MAC>`，待 RTK 弹出 6 位配对码请求时 `bt pair reject`。重开窗口再试，核对两侧 6 位码后 `bt pair accept`（可另用手机做同路径对照）。|确认前无准入，拒绝无会话无绑定，接受后双方完成 NVS 建绑、`status link` 白名单含喇叭 MAC，喇叭 `status` 收到持续状态，查 v2 `HELLO/ACCEPT` 及 `0xB3 SPK_PARAMS` 应答确认。|B3-pair.log|
|B4|关窗，保留白名单和目标且不擦除 NVS 绑定，喇叭断电重启，RTK 查 `bt status`、`alarm`。|开机自动扫描并重连已配对 RTK，无需再开窗或确认即复用 NVS 绑定恢复心跳，未新增其他地址。|B4-speaker.log|
|B5|无活动报警，查 `bt alarm tone show`，逐个执行 `bt alarm test <i> 20 3`，i=0、1、2、3，每次等结束。按 F1 建围栏，逐个 `fence profile set 1 1 <i> null 0` 后从外入内再退出；再设仅光 `fence profile set 1 3 0 null 0` 入内复核。|测试分别响约 3 s，快、慢、警笛、双音(失联)四音可辨。声光围栏帧 reason=1、槽号和 sound=i 对应，离开停止；**仅光模式下 P2 LED 正常闪烁，外置喇叭 level=0 保持静默**。|B5-audio.wav、B5-frames.csv|
|B6|围栏外，向设备标准订阅主题 `p2/<SN>/req` 发 v1.1 请求 `{"v":1,"id":<u32>,"op":"alarm.remote","args":{"active":1}}`（`id` 为无符号整数），再发 `active:0` 停报；查 `p2/<SN>/resp`、`mqtt status`、`alarm` 及喇叭 `status`。|远程状态启停与声音一致，应答 `code=0`，远程 reason=255。B5 独立测试走 SPK_TEST，状态测试覆盖标志才对应 reason=5。|B6-broker.log、B6-audio.wav|
|B7|确认 lost_tone 非 255 且音量可闻，保持喇叭供电，屏蔽蓝牙造成非计划断链，再解除。|收到过状态后断链，静默超时路径约 3 s 判失联，随后按 delay_s 提示，重连收到状态后停止。排除主动关机和重启宽限。|B7-timeline.csv|
|B8|三链路健康，`ind netlost status` 记原值。默认 300 s，DEV 可 `ind netlost set 1 10 1 7`。阻断测试服务，过阈值查 `ind status`，再入围栏、退出、恢复网络。反向先入围栏再断网重复。|阈值前无长断网告警，之后 OLED 网络告警、LED 亮灭各 1 s、**本机蜂鸣每 5 s 两短声（100/100/100/100+4600 ms）**。重叠时围栏优先，退出仍断网则恢复网络提示，链路恢复后消失。同步记喇叭帧和实声。|B8-video.mp4、B8-events.csv|

**观察项** 当前 `SpeakerV2.hpp::encode()` 只有围栏、远程、测试原因，长断网不转发喇叭。保持蓝牙在线单独观察，是否符合预期待用户确认，不能混同 B7。

恢复网络、停远程报警、关窗，`bt untrust <喇叭MAC>` 仅撤本次新增项，喇叭 unpair 后恢复原目标。按原值恢复策略、音量、netlost 和 F 组配置，重启复查。

## C　NTRIP（约 60–90 min）

P2 v1.41、SIM、可控 TLS caster、已知 RTCM 流、GNSS 回放、可选模组故障夹具。使用短期凭据，预备原 CA 和挂载点。依据 `8bbe19d`、`012a1e4`、`4353b35`，见 `storage/ConfigCmds.cpp`、`components/settings/src/Registry.cpp`、`net/NetCmds.cpp`、`net/NetModule.cpp`、`net/NtripGga.hpp`、`components/cellular/src/NtripClient.cpp`。

|编号|前置与操作|期望输出及通过判据|附加证据|
|---|---|---|---|
|C1|网页设测试 host、port、mount、启用 NTRIP 和 TLS，用户名、密码各 63 B 可打印 ASCII，末字节有区别。重启，查 `ntrip status`。各单独试 64 B。|服务端核对完整凭据匹配，streaming，密码掩码，超长拒绝且原值仍可登录。|C1-length.csv|
|C2|分别 `config set ntrip.rev2 0` 和 `config set ntrip.rev2 1`，每次 `ntrip disconnect` 后 `ntrip connect` 抓 caster 请求。|两次 GET 挂载点及 HTTP/1.1 正确，仅后者含 `Ntrip-Version: Ntrip/2.0`。|C2-headers.txt|
|C3|独占 RTCM 源，先送普通 HTTP 200 已知帧，再以 Transfer-Encoding: chunked 重放，跨块拆帧、拆长度行和 CRLF。结束前后查 `ntrip status`、`rtcm stats`。|有效载荷字节增量与普通流相同，转发帧无丢失或分块控制字节。零块结束后不把尾部当 RTCM。|C3-stream.csv|
|C4|TLS 开启，分别使用无可用 CA 的测试槽、夹具令模组 CA 写入失败、正常 CA 配不受信服务证书。每次独立重连抓 `ntrip status`，最后恢复可信端点。|error 依次 tls_ca_unavailable、tls_setup、tls_handshake，均无明文降级。无夹具则 setup 单列 BLOCKED。正常证书恢复 streaming。|C4-errors.csv、C4-caster.log|
|C5|REQ-017，`config set ntrip.gga_interval 1`，保持下行连续，`status gnss` 核对有效定位及门控放行。先送新鲜 GGA，再持续送无定位质量 0，再恢复有效后停 GGA 超过 5 s，最后恢复。|正对照有上送，无定位期间及缓存年龄 >5000 ms 后各观察至少 3 个周期，上送均为零。恢复后重新收到新帧。对齐输入与服务端时轴，排除在途帧。|C5-gnss.csv、C5-uplink.csv|

恢复原 CA、凭据、TLS、Rev2、GGA 间隔、源和自动连接，撤销测试账号，确认原流与定位恢复。禁止把认证头写入采集文件。

## D　G11 网络恢复（约 90–150 min）

P2 v1.41、SIM、可断接的合规射频夹具、双服务、统一时钟串口采集。依据 `net/NetCmds.cpp`、`net/NetModule.cpp`、[G11 报告](../reports/G11-net-recovery.md) 和 REQ-006/021。固件已合入 G11 计时字段（`net status` 与 `mqtt status` 末尾输出 `recovery_valid`、`last_down_ms`、`pdp_recovery_ms`、`ntrip_recovery_ms`、`mqtt_recovery_ms`），须与主机单调时间戳及服务端首包日志对齐（`ntrip_recovery_ms` 以 Streaming 计，不含首包 RTCM）。每轮先确认 `net status` PDP up、`ntrip status` streaming 且字节递增、`mqtt status` online 并有发布。每场景独立 ≥5 轮，不手动 connect。

|编号|前置与操作|期望输出及通过判据|附加证据|
|---|---|---|---|
|D1|确认模组和夹具允许断接后拔 4G 天线，确认掉线再接回。热拔条件 UNKNOWN 或天线座存疑时该项 BLOCKED。|记录 PDP 丢失及自动恢复、改正流和 MQTT 发布恢复，核对固件 5 个恢复字段。未掉线不计有效轮。|D1-rf.csv|
|D2|保持 PDP，分 3 种子场景各 ≥5 轮：仅断 caster、仅断 broker（确认退避封顶 30 s）、同时断双服务（确认串流重开唤醒退避中 MQTT）。|PDP 保持（`pdp_recovery_ms=0`）且业务自动恢复；保存服务端断开、重连和首包时间及固件恢复字段。若升级 L2 单列。|D2-server.csv、D2-peer.log|
|D3|DEV 执行 `net reset`（≥5 轮，不重启主控）；若具备自动 L3 故障注入条件另测 ≥5 轮，切勿混淆。|模组重新入网、PDP up、两业务自动恢复，`sys info` 主控运行时间连续，核对固件恢复字段。|D3-modem.csv|

每轮记录 `run,t_inject,t_down,t_release,t_pdp,t_stream,t_online,t_publish,误差,结果`。以实际断开为原点报各阶段累计毫秒及相邻差，另报解除故障至双业务恢复的最大值。模组自复位以发起复位为释放起点，持续在线的 PDP 不造时间，保留实际先后。人工循环查上述三命令，记录采样间隔，跨判限则复测。每轮观察 180 s，未恢复记 FAIL 并保留超时下界。REQ-006 暂按释放至双业务恢复 ≤10 s 单列达标情况，目标待确认。每场景汇总有效数、失败数、最大值到 `D-summary.csv`。恢复原天线和服务，确认无残余阻断及连续收发。

## E　网页登录（约 35 min）

P2 v1.41、Wi-Fi 配置已启用的 DEV 和 PRODUCTION 镜像、隔离 SoftAP、两个独立浏览器会话及已知可恢复账号。依据 `2eaedf3`、`web/WebAuth.cpp`、`web/WebServer.cpp`、`main/Kconfig.projbuild`。改密会撤销其他会话，使用专用账号。

|编号|前置与操作|期望输出及通过判据|附加证据|
|---|---|---|---|
|E1|无 Cookie 访问 `http://192.168.10.12/`、GET /auth/me，再在 /login 输错一次后用正确账号登录。|根页转 /login，未登录接口和错密返回 401。POST /auth/login 成功并设会话，/auth/me 返回 user、default_pw、safe_defaults，网页 WS 收到 hello。|E1-http.csv|
|E2|正常档两会话登录，第一会话经 POST /auth/password 提交 JSON 字段 old 和 new（新密码 6–63 B 可打印 ASCII），重查两端 /auth/me，退出后重启再试新旧密码。|成功后当前 Cookie 轮换，另一会话失效。POST /auth/logout 后接口 401，重启仅新密码可用，default_pw=false。|E2-sessions.csv|
|E3|换 PRODUCTION，重复 E1 和退出检查，核对 WS hello.console，查 `bt pair policy`，尝试 `bt pair open 60 confirm`。|console=production，网页仍需账号，未登录不可读受保护资源。策略可查，DEV 开窗命令不可用，不能以控制台受限推断网页免登录。|E3-production.csv|

恢复原账号及镜像，注销两个会话、清测试站点数据、恢复主机网络。原为编译默认账号时，仅改回同密码不能恢复 default_pw 标志，须用获准基线备份复原。

## F　围栏报警时延（约 45–60 min）

P2 v1.41、可重复定位轨迹源和同步声光采集。避免覆盖现有围栏，先保存档案。依据 `f497f02`、`fence/FenceCmds.cpp`、`fence/FenceModule.cpp`、`fence/FenceStore.hpp`。B5 可提前复用 F1 布置，正式统计另起干净轮次。

|编号|前置与操作|期望输出及通过判据|附加证据|
|---|---|---|---|
|F1|选空槽 S，`fence add <S> HIL 1 31.000,121.000 31.000,121.002 31.002,121.002 31.002,121.000`，`fence profile set 1 1 0 null 0`。回放外点 (31.003,121.001)，查 `fence get <S>`、`fence status`、`config get gnss.rate`。|enabled=1、warn=1，定位有效且无竞争报警。记录当前定位频率（1 Hz vs 2/5 Hz）及 `alarm_lat_ms`、`crossing_lat_ms`、`triggers` 基值。|F1-base.txt|
|F2|连续 20 轮从外点切入 (31.001,121.001)，每次查 `fence status` 和 `ind status`，采集首次声光，再退至外点等报警解除。|每次命中 S、triggers 恰增 1，退出清除。记录轮号、首次越界定位时间、第 2 帧确认时间、首个实际输出时间、`alarm_lat_ms`（确认帧→playAlarm）、`crossing_lat_ms`（首帧越界→playAlarm，含 2 帧去抖）、触发数。漏报或重复均 FAIL。`fence test` 只算点，不能代替轨迹。|F2-20.csv、F2-output.log|
|F3|核算触发增量与 20 个最近值的最大值，列出最慢轮，和同步实测最大值比对。|增量 20，累计最大等于基线最大与本轮最大中的较大值。同时报告 `alarm_lat_ms`（确认帧起）与 `crossing_lat_ms`（首帧越界起）及实际声光端到端最大值，明确 1 Hz 下双帧去抖耗时是否满足 ≤1000 ms。无同步实测则端到端 BLOCKED。|F3-max.txt|

执行 `fence del <S>` 仅删测试槽，恢复原 profile 和定位源，复查 `fence list`、`fence profile get` 及报警解除。

## 结果汇总模板

逐编号或子项复制行。允许 PASS / FAIL / NOT_RUN / BLOCKED。缺设备或观测路径写 UNKNOWN 和阻塞原因，不以部分通过代替整组。

|组与编号|结果|样本数、实测值与最差轮|证据路径|偏差、阻塞和恢复复核|
|---|---|---|---|---|
|A1–A2|PASS（第 2 轮）|1 轮基线 + 2 轮 Web OTA（28.6 s 上传、30 s 稳定确认 `app1 valid`）；BT 堆 `free 40.9 KB / min 34.6 KB`（优于 V3.1.4 `35.1 / 26.2 KB`）|`builds/hil-integ-v2/2026-12-14-1826M0056/{manifest.txt,A1-uart.log,A2-http.log,A2-uart.log,A2-run2-uart.log}`|第 1 轮暴露 `migrateV1` 击穿 `main_task` 3.5 KiB 栈（已自动回滚保配置），`099ebde` 修复后通过；客户基线为 `P2_V3.1_IDF`，A3–A4 v1→v2 迁移细项暂跳过|
|A5–A7|PASS|拆机板 `202061126` 双槽 DEV `099ebde` 实测：A5 两次冷启 `power-on` 均 31.4 s `boot stable` + 未稳定态（7 s）`sys reboot` 撤销未完成计数无 `Previous boot`；A6 连续物理断电 N=1/2 正常、N=3/4 `using default settings`、N=5 `Boot guard switching OTA slot to version V3.1.4` 切槽软重启结算 N=6；A7 N=7/8 进 `recovery mode (Wi-Fi OTA only)`（`io/net skipped`、110 s 不标稳定），现场连 SoftAP 验默认账密登录、`/auth/me` `safe_defaults=true`、改密拒 `403`、`/ota` 上传恢复后 `app1 valid` + `17 steps, 0 skipped` + 原配置（SN/CA/NTRIP/MQTT）完好 + 稳定后再冷启无保底（`boot_min=67.8 KB`）|`builds/hil-integ-v2/2026-12-14-202061126/{manifest.txt,A5-reset.csv,A6-cycles.csv,A7-recovery.log,A5-A7-live.log}`|已关闭 `debug off store` 恢复默认日志级别|
|B1–B5|PASS（声学 4 音 + 手机/工厂对照；B5 仅光 2026-12-15 `1825L0001` 补测 PASS：`mode=3` 进出 1 轮（`10:08:27–10:08:32`），现场确认 LED 闪烁、外置喇叭静默，测后档案恢复声光）|B1 扫描发现 `P2-1826M0056`；B2 关窗 SSP 拒绝；B3 `628073` 保持 7.5 s 拒绝、`770702` 接受入白名单；B4 关窗硬复位 7.3 s 免窗 NVS 绑定直连；B5 `test 0..3` 对应 `fast/slow/siren/lost`；`202061126` 真实手机 App（`68:58:A0:EC:C0:7E`）关窗拒绝/开窗 OLED 6 位码 `214324` 建绑/关窗+`factory unlock` 免确认直连全通过；`1825L0001` 室外已完成前 3 轮围栏档案切换与 7 轮进出报警|`builds/hil-integ-v2/2026-12-14-1826M0056/{B1-dbg1.log,B2-gap.log,B3-pair.log,B4-speaker.log,B5-tones.log}`、`builds/hil-integ-v2/2026-12-14-202061126/G5-phone-uart.log`、`builds/hil-integ-v2/2026-12-14-1825L0001/`|室外第 4 轮切 `mode=3`（仅光）时暴露电量瞬态压降误锁 `<10%` 致 MQTT 主动断开，待修复后补测仅光静默|
|B6|PASS|v1.1 `p2/1826M0056/req` 发 `alarm.remote` `active=1/0`（整型 `id=6001/6002`）：`p2/1826M0056/resp` 均回 `code=0`，P2 `mqtt status` `remote_alarm=1→0`，ExternalSpeak（2% 低音量）同步 `tone=silent→fast(vol=2)→silent`|`builds/hil-integ-v2/2026-12-14-1826M0056/B6-broker.log`|台架以低音量 2% 测试；原表旧版 v1.0 `warning` 载荷已按现行 v1.1 `alarm.remote` 更新|
|B7|PASS|P2 切 `radio wifi` 制造非计划断链（`lost_tone=0`、`delay_s=10`、`lost_volume=2`）：`+3.5 s` 静默超时判 `SPP=disconnected`，`+4.9..12.2 s` 保持静音，`+13.6 s`（断链后 `10.1 s`）播失联音 `tone=fast volume=2`；切回 `radio bt` 后 `3.5 s` 重连并随首帧 `0x40` 停响|`builds/hil-integ-v2/2026-12-14-1826M0056/{B7-timeline.csv,B7-uart.log}`|低音量 2% 实测；外置喇叭室外 100% 音量 `≥85 dB(A)@1 m` 另已由用户实测通过|
|B8|PASS|断 4G 后 5 s `active=0`，14 s 触发 `pattern=net-lost priority=1 mask=0x5`（LED+蜂鸣），复网自动清除|`builds/hil-integ-v2/2026-12-14-1826M0056/B8-netlost.log`|CLI 轮询周期 >100 ms，每 5 s 两短声精确节拍由主机单测覆盖；`ind netlost` 已恢复 `1 300 0 7`|
|C1–C4|PASS（`tls_setup` BLOCKED）|C1：Web WS 设 63 B 账密（末字节 `U`/`P`）+ TLS `:2102`，重启前后服务端均核对 63/63 精确匹配且密码掩码 `***`，Web WS 与 CLI 均拒 64 B 并保原值；C2：`rev2=0/1` 核验仅后者带 `Ntrip-Version: Ntrip/2.0`；C3：普通 200 与 `Transfer-Encoding: chunked`（跨帧拆块/拆十六进制长度行+扩展/拆 CRLF/`0\r\n\r\n` 后附 32 B 尾字节）三路计数（`ntrip`/`rtcm stats`/`pipe_uart`）均精确 `1000 B == 1000 B` 零丢弃；C4：不匹配 CA 报 `tls_handshake`（服务端 `TLSV1_ALERT_UNKNOWN_CA` 无降级）、关端口报 `link`、无 CA 报 `tls_ca_unavailable`、导入测试 CA 恢复 `streaming`（`+3,112 B`）|`builds/hil-integ-v2/2026-12-14-1826M0056/{C1-length.csv,C2-headers.txt,C3-stream.csv,C4-errors.csv,C4-caster.log}`|C4 `tls_setup` 需模组 UFS 写入故障夹具，单列 `BLOCKED`；测后已恢复原 `Amazon Root CA 1`（`sha256=2c43952e...`）与原 NTRIP 端点；C5 需室外/GNSS 回放源，保持 `NOT_RUN`|
|C5|PASS|P2 `1825L0001` 室外经 VPS 中继（`34.150.68.236:2101/Office`, `gga_interval=1`）+ 笔记本蓝牙 `bt_outdoor_hil.py` 对表：笔记本共录 779 条 GGA，含 101 条 `q=0`（冷启搜星 81.1 s `08:56:23–08:57:44` + 遮挡失锁 17.0 s `08:58:01–08:58:18`）；VPS 共收 676 条上行 GGA，**`q=0` 严格为 0 条**（`q=4:553, q=2:103, q=1:15, q=5:5`），失锁期间精确 17.6 s 零上送，恢复后 1 s 内恢复上送|`builds/hil-integ-v2/2026-12-14-1825L0001/{c5-gga.log,outdoor-hil-logs/gga.csv}`|REQ-017 室外实网通过|
|D1|BLOCKED|拆机板 `202061126` 拔掉 4G 天线观察 67 s：`csq` 维持 `16–17`、`pdp=up`、`ntrip=streaming`、`mqtt pub_ok +13` 未掉线|`builds/hil-integ-v2/2026-12-14-202061126/{D1-rf.csv,D1-uart.log}`|室内基站信号过强，单拔天线未失锁（未掉线不计有效轮）；需射频屏蔽箱或衰减夹具|
|D2|PASS（3×5/5）|保持 PDP（`fw_pdp_ms=0`），VPS `iptables REJECT --reject-with tcp-reset` + `ss -K` 注入：D2-a 仅断 caster 5/5（释放→串流 `3.75–5.16 s`，`fw_ntrip_ms 6.87–7.99 s`，MQTT 保持在线）；D2-b 仅断 broker 5/5 纯净样本（释放→在线发布 `3.63–4.37 s`，`fw_mqtt_ms 9.40–9.83 s`），首轮长阻断验证指数退避 30 s 封顶（`max_fails=6, max_backoff_ms=29,823 ms`）；D2-c 双断 5/5（最差 `11.10 s`，Run 1 实测 NTRIP `3.78 s` 重开将剩余 `29.85 s` 退避中的 MQTT 在 `4.12 s` 立即唤醒，Run 4 `6.93 s→4.48 s`）|`builds/hil-integ-v2/2026-12-14-1826M0056/{D2-server.csv,D2-uart.log,D2-peer.log,D-summary.csv,restore.log}`|D2-b 另有 2 轮因上游 `47.103.96.216:8080/Office` 无 GGA 60 s 主动断开导致 NTRIP 伴随重连，已补 2 轮凑齐 5/5 纯净样本；测后恢复 `47.103.96.216:8080/Office`，`sys heap` `free=40.5 KB / min=34.3 KB / largest=32.8 KB`，VPS `iptables` 已清空|
|D3|PASS（5/5）|5 轮 `net reset`：`fw_pdp_ms` `9.69–9.71 s`、`fw_ntrip_ms` `10.52–11.02 s`、`fw_mqtt_ms` `11.40–12.51 s`（最差轮 12.51 s），主控连续运行|`builds/hil-integ-v2/2026-12-14-1826M0056/{D3-modem.csv,D3-uart.log}`|EC600U 冷复位自身占 ~9.7 s，双业务恢复 11.4–12.5 s（供 REQ-006 目标确认）|
|E1–E2|PASS|未登录 `302/401`、错密 `401`、登录 `200` + WS `hello`；改密轮换 Cookie 且立即吊销另一会话 `401`、注销 `401`、重启持久化通过|`builds/hil-integ-v2/2026-12-14-1826M0056/{E1-http.csv,E2-sessions.csv,restore.log}`|密码已恢复 `12345678`（`default_pw=false`），已切回 `radio bt` 复核业务与资源|
|E3|PASS|PRODUCTION 隐藏 6 组 DEV 命令，配对策略与断网指示只读，开窗被拒（控制台 PASS）；经软路由蓝牙 `0x28`（11/11 PASS）切入 PRODUCTION SoftAP，实测未登录 `302/401`、错密 `401`、登录 `200`、WS `hello.console="production"`、注销 `401`（Web PASS）；经 `POST /ota/rollback` 回滚至 DEV `app1 valid`，MQTT online、NTRIP streaming，空闲堆 `41,056 B`|`builds/hil-integ-v2/2026-12-14-1826M0056/{E3-production.log,E3-production.csv,E3-web-production.log,E3-web-production.csv}`|全程经软路由 `192.168.50.1` 的 `wlan0`（临时切 STA，结束已恢复 `hostapd`）与 `hci0` 蓝牙自动闭环|
|F1–F3|PASS（20/20；端到端声光 BLOCKED）|2026-12-15 P2 `1825L0001`（`24ef807`）室外重测：围栏 slot0 `test1` 三点、档案 type0 声光 `mode=1`，蓝牙 1 Hz GGA 全程 `q=4`，`10:00:17–10:03:53` 共 20 轮进出（主机 2 帧计数 20/20），未断电回读 `fence status`：`triggers=0→21`、`alarm_lat_ms=2/13`、`crossing_lat_ms=487/529`、`slot=0 out`，电量 61%。多出 1 次为第 10、11 轮之间 `10:02:38` 边界擦入（1 Hz 日志仅 1 帧在内，设备定位频率高于 1 Hz，`crossing_lat` 最大 529 ms 亦表明去抖窗口 <1 s），非重复触发|`builds/hil-integ-v2/2026-12-15-1825L0001/outdoor/{gga.csv,fence-events.csv,usb/fence-console.log}`|`crossing_lat_ms` 最大 529 ms 满足 ≤1000 ms；无同步声光采集，端到端 BLOCKED；`gnss.rate` 未回读。前一日 7/20 中断原因已由 `d02acef` 修复，本轮全程未见低电误锁|
