# N2 — 4G NTRIP 客户端 + RTCM 来源仲裁 + 4G IP 显示（ADR-0021 第一期后半）

- 分支/工作树：`feat/n2-ntrip`，`../RTK_Main-n2`，基线 60b2218
- 门禁：`tools/ci/run_gates.sh --prefix n2 --base 60b2218`（需 `export IDF_PATH=$HOME/esp/esp-idf-v6.1 IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.13_env`）
- 报告：`docs/reports/N2-ntrip-rtcm-source.md`；完成时最后一行单独输出 `N2-FINISHED`
- 设计依据：**`docs/adr/ADR-0021-cellular-ec600u.md` §2.6 / §2.7 / §2.10 / §4 N2 行（已批准）**；本卡只列范围与验收，细节以 ADR 为准；冲突先写进报告，不自行改 ADR。

## 已有基础（N1/OL9 已合入 main）
- `components/cellular/include/cellular/LinkFsm.hpp`：socket 槽框架 `openConn(id, host, port)` / `closeConn` / `sendConn(id, payload, nowMs)`（QISEND 单次 ≤ 256 B）/ `connOpen`，事件 `ConnEvents{onOpened,onClosed,onData,onSendDone}`，L1 退避重开；槽 0–2，NTRIP 用槽 0。
- `RtcmPipe`（`main/modules/gnss/RtcmPipe.hpp`）当前 kLink 单写（`main/modules/bt_link/BtLinkSessions.cpp:111` `rtcmPipe.push`）、kIo 单读。
- 手机 0x11 挂载点占位、0x12 NTRIP 112 B RAM+NVS 占位：`components/link_core/services/PhoneCompatService.cpp:370/389`（`PhoneNtripConfig`，`kNtripMinSetLen 109`），`BtLinkModule::onReadNtrip/onSetNtrip`；NVS `ntrip_cfg`（0x12 原始 112 B）。
- OLED：NET → NTRIP 详情页目前显示 `--`；4G 图标上下行箭头已预留（OL9）。

## 旧固件 0x11/0x12 语义（`P2_V3.1_IDF/main/user_src/user_bt_message.c:298-356`、`user_gsm.c:47-262`，须保持兼容）
- 0x12 112 B：`[1]` RTK_enable、`[8..39]` 域名 32 B、`[40..55]` IP（前 4 字节为 IPv4 a.b.c.d，`0.0.0.x` 或 `255.255.255.x` 视为无效 → 用域名）、`[56..59]` 端口 int32（小端，按旧固件 memcpy 语义）、`[60..75]` 用户名 16、`[76..91]` 密码 16、`[92..107]` 挂载点 16、`[108]` RTK_status（查询时回填：0 opening / 1 open / 2 closed）。SET 回 `01 01`。
- 0x11：`[0]=1 [1]=n`，从 `[4]` 起 n×16 B 挂载点名。旧固件经 4G `GET / HTTP/1.1` 拉 sourcetable。本固件 BT `kMaxPayload=256` → n ≤ 15；超出截断并在报告注明（kMaxPayload 1 KB 随 WP-FENCE 另做，本卡不改冻结头）。
- 旧请求：`GET /<mount> HTTP/1.0` + `User-Agent: NTRIP NTRIPClient/...` + `Authorization: Basic`。

## 范围
1. **4G IP 显示**（用户 2026-11-27 要求）：`LinkFsm` 解析 `+QIACT: 1,1,1,"a.b.c.d"` 第 4 字段，保存 IPv4（≤ 16 B）到快照；L2 断开/阶段离开 Ready 时清空。`net status` 增 `ip` 行；OLED NET→4G 详情增 `IP` 行（空则 `--`，过长走现有 marquee）。主机测试：带/不带 IP、IPv6/畸形字段、断开清空。
2. **`components/cellular/NtripClient`**（纯逻辑、无 IDF、无堆）：请求生成（Rev1 `GET /<mount> HTTP/1.0`、Basic 认证、`User-Agent: NTRIP RTKMain/<ver>`、`Host`）；响应解析 `ICY 200 OK` / `HTTP/1.x 200` / `SOURCETABLE 200 OK` / 401 / 404 / 其他；sourcetable `STR;` 行抽取挂载点名（≤ 15 个、每个截 16 B）到 `ENDSOURCETABLE`；跨块的头部/行分帧；状态机 Idle→Connecting→Requesting→Streaming / FetchingTable → Error(原因)；数据静默 ≥ 30 s 视为断流 → 关闭并经 L1 退避重连；连续认证失败停止重试直到配置变更。
3. **门控 GGA 上行**：取 Q1 门控之后的 GGA（ADR-0018 §2.6，REQ-017；参考现有发往手机的门控 GGA 路径），`ntrip.gga_interval` 默认 10 s，0 = 不发，1–60 s；只在 Streaming 时发送；门控未通过则不发。
4. **设置键**（ADR-0018 注册表，`Owner::kNet`）：`ntrip.enable`（默认 0）、`ntrip.host`（≤ 63）、`ntrip.port`（默认 2101）、`ntrip.mount`（≤ 31）、`ntrip.user`、`ntrip.pass`（只写，读回打码）、`ntrip.gga_interval`、`rtcm.source`（`auto|phone|ntrip`，默认 auto）。`Caller::kMqtt` 一律 locked。改动立即生效（重连），不需重启。手机 0x12 SET/QUERY 映射到这些键（保持 112 B 布局；IP 字段有效时优先 IP，否则域名；`[108]` 回填当前 NTRIP 状态）；旧 `ntrip_cfg` blob 首次启动迁移到新键后保留不删（报告说明）。0x11 触发一次 sourcetable 拉取（异步，完成前回最近一次缓存，无缓存回 n=0），与流连接互斥时按 ADR 处理并在报告说明选择。
5. **RTCM 来源仲裁**（ADR-0021 §2.7）：活动来源 `kPhone` / `kNtrip`；auto：`ntrip.enable` 且最近 5 s 内有 NTRIP 数据 → NTRIP，否则手机；3 s 去抖；非活动来源丢弃计数（新增 `RtcmDropReason::kSource`）；基准站模式沿用 `kMode`。`RtcmPipe` 写入端改为“仲裁后单写者”：判定与写入在同一短临界区（不得在临界区内阻塞/拷大块），kIo 消费端不变；kNet 交付按块写入，不解析 RTCM 帧。仲裁状态与每来源字节/块/丢弃计数发布到 DataCenter。
6. **展示**：控制台 `ntrip status`（所有档位，密码打码）、DEV 档 `ntrip connect|disconnect|table`；`rtcm stats`（`main/modules/rtcm/RtcmCmds.cpp`）增活动来源与每来源计数。OLED NET→NTRIP 详情：状态、主机:端口、挂载点、字节数、最近数据龄期；定位页 RTCM 来源显示 `NTRIP`/`APP`；4G 图标下行箭头在 NTRIP 收数据时点亮、上行在发 GGA 时点亮（保持 ≥ 200 ms 再熄，避免闪烁过快）。
7. 文档：phone_protocol 中 0x11/0x12 从“占位”改为实现说明；ADR-0021 若有偏离写报告由我改；PROGRESS 不改。

## 配置接口设计（用户 2026-11-27：实际配置入口是手机导航 App 与网页，控制台只用于调试）
- **单一来源**：所有 `net.*`/`ntrip.*`/`rtcm.source` 只在 settings 注册表定义一次，access 含 `kPhone | kWeb | kConsole`（`kMqtt` locked）；App 0x12、网页 WS `set`、控制台三条入口都转成同一 `fw::Command` 走同一校验与保存路径（ADR-0017 §2.5），不得各写各的 NVS 或各做各的校验。
- **组提交**：NTRIP 参数是一组。0x12 一帧带全部字段 → 新增“组写”命令，全部字段先校验、全部通过才一次保存（全有或全无），失败不留半份配置；失败回 `01 00`（成功仍 `01 01`），写入 phone_protocol。网页按字段逐条 `set` → NtripClient 对配置变更做 1 s 合并后再重连，避免改一项断一次。
- **网页**：`writeDomain` 目前不支持 `KeyKind::kText`（`main/modules/web/WebLogic.cpp:202`）→ 增加 `{"maxLen":N}`；密码类键加 secret 标记：只写，读回 `""` + `"set":true/false`，日志/状态/caps 不出明文。`main/web/ui/app.js` 增“4G / NTRIP”分组（仅 `kCellular` 板型显示）：`net.enable`、`net.apn`、`ntrip.enable/host/port/mount/user/pass/gga_interval`、`rtcm.source`，一键保存（逐条 set、遇错停止并提示）。WiFi 模式下 4G 关闭（ADR-0021 Q4），页面注明“下次蓝牙模式启动生效”，挂载点列表获取在网页置灰；status 组显示最近一次蓝牙模式下的 NTRIP/4G 结果（若无则 `--`）。
- caps 单帧 ≤ 1 KB（ADR-0017 §2.5）：新增键后实测 caps 长度写进报告；超限则分帧，不得截断。
- 控制台只做 DEV 调试（`ntrip status|connect|disconnect|table`、`config set`），验收不得依赖控制台完成配置。
- HIL 用户路径：导航 App 0x12 写入测试 caster → 连上；网页修改挂载点 → 重启回蓝牙模式生效。测试账号由我在 HIL 时提供，**不得写进仓库、测试夹具或日志**（主机测试用假账号）。

## 不做
- NTRIP over TLS、NTRIP Rev2 chunked、MQTT/围栏/旧 TCP JSON/ThingsBoard（N3/WP-FENCE）；kMaxPayload 扩大；WiFi STA 来源。
- 不改冻结协议头；若需改 `Types.hpp` 等冻结文件，只做追加并在报告列出，由我重算 frozen hash。

## 约束
- 运行期无堆；DRAM 增量 ≤ 1.5 KB（ADR §3：NTRIP 请求+设置镜像 ≤ 512 B，其余为 sourcetable 缓存 15×16 B 与计数），IRAM 0，Flash 与 N1 合计 ≤ 40 KB（N1 已用 ~29.9 KB，超出先报告）。`net.enable=0` 或非 kCellular 板型时：资源与行为与现状一致（NtripClient 不运行，仲裁固定手机）。
- kNet 不忙等；所有超时用 tick 推进；遵守 ADR-0018 单写者/线程模型；kNet→RtcmPipe 写入不得阻塞超过 roundBudget。
- 栈：kNet 现 hwm 2368 B（栈 4096），报告给出 N2 后估计；oled 栈 hwm 现 560 B，新增 NTRIP 详情页不得使其低于 528 B（主机估算 + 报告）。

## 验收
- 门禁全绿；主机测试新增用例在基线上失败：请求格式（含 Basic 编码、空用户）、各响应码、头部跨块、sourcetable 跨块/超 15 个/超长名、断流 30 s、认证失败停止重试、GGA 间隔（0/1/10/60、门控不通过）、仲裁 auto 切换与 3 s 去抖、强制 phone/ntrip、基准站模式、丢弃计数、单写者（主机多线程或 TSan 用例）、0x12 布局往返（IP 有效/无效回退域名、端口字节序、状态回填）、0x11 n≤15 截断、`ntrip_cfg` 迁移、IP 解析。
- 报告：资源前后（`idf.py size`、启动 free/min）、栈估计、状态机图、对 ADR 的偏离。
- HIL 步骤（由我与用户在 P2 v1.41 测试板执行，串口 `/dev/ttyACM1`）：配置真实 caster（用户提供账号）→ Streaming，记录开机到首个 RTCM 耗时；外场 RTK Fixed；拔天线/`net reset` 断网 60 s 内恢复；手机与 NTRIP 来源切换（auto 去抖、强制）；导航 App 经 0x12 设置/读取、0x11 拉挂载点；`ntrip.gga_interval` 0/10；IP 显示（`net status` 与 OLED）。
