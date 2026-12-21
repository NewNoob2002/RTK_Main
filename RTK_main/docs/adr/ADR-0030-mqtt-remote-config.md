# ADR-0030 MQTT 远程配置 `cfg.*`（G6）

- 状态：**已实施（特性分支 `feat/g6-remote-config`，真机 G6-5 HIL 回归 PASS，待合入 `main` 与平台联调）**（2026-12-15 起草，2026-12-16 落地 G6-1～G6-5）
- 日期：2026-12-15
- 覆盖需求：REQ-018（可编程配置 API）、REQ-006（断网告警可配）、REQ-014（TLS 与证书校验）、REQ-016/017（配对与 GGA 门控不得远程放宽）、REQ-019（授权）
- 相关：ADR-0018（设置服务与键注册表）、ADR-0021（EC600U，`mqtt.*`/`ntrip.*` 键）、ADR-0026（围栏 MQTT）、ADR-0027（外置喇叭）、ADR-0029（cfg NVS 布局）、[MQTT v1 协议](../protocol/mqtt_fence_protocol.md)、[CA3 扩展](../protocol/mqtt/ca3/README.md)

## 背景

- 客户 REQ-018 要求可编程配置 API。现在 MQTT 只有 `fence.*`、`alarm.*`、`dev.*`、`cfg.ca.*`，`cfg.*` 在协议 §1 第 3 条中仅为预留域。
- 设置服务（ADR-0018）已有 `Caller::kMqtt` 和 `access::kMqtt` 位（`components/settings/include/settings/Types.hpp`），但 `components/settings/src/Registry.cpp` 的 39 个注册键**没有一个带 `kMqtt`**，所以通道本身不用重新设计，只缺协议操作和白名单。
- 断网告警（G2，`main/def/NetLostConfig.hpp`）和外置喇叭参数（`spk_params_t`）目前都不在注册表中，只能经 DEV 控制台或专用帧修改，量产设备只能用默认值。
- REQ-019 的授权由 Nav App 激活码负责（2026-12-11 决定）。MQTT 侧的身份与写权限由 broker 账号/ACL 决定，固件只负责白名单和不变量。
- REQ-014 要求链路**具备** TLS 1.2/1.3 并校验证书，不禁止客户接入明文服务器。客户可能同时使用 TLS 与明文两类 broker/caster（如自建平台与第三方），因此 `mqtt.tls`、`ntrip.tls` 必须可双向切换，不能做成"只升不降"。

## 决定

### 1. 开放原则

1. 只开放客户现场运维确有需要、且改错不会让设备永久失联的键。
2. 改错会切断 MQTT 自身的键（承载组）走与 CA3 相同的"暂存 → 试连 → 提交或回滚"流程。
3. 任何远程操作都不得降低 REQ-016/017 的基线：配对和 GGA 门控不可远程放宽。TLS 开关随服务器一起切换（§2），但启用 TLS 时证书校验不可关闭。
4. **配对策略（`main/def/PairPolicy.hpp`）不新增任何修改入口**（2026-12-15 用户决定），网页、手机、MQTT 都不能写；MQTT 只读，用于诊断。

### 2. 键白名单

| 组 | 键 | MQTT 权限 | 其他入口 |
|---|---|---|---|
| `ntrip` | `ntrip.enable`、`ntrip.host`、`ntrip.port`、`ntrip.mount`、`ntrip.user`、`ntrip.pass`（只写，读回 `***`）、`ntrip.rev2`、`ntrip.gga_interval`、`rtcm.source` | 写 | 不变 |
| `ntrip` | `ntrip.tls`（双向，与 `ntrip.host`/`ntrip.port` 同单提交） | 写 | 网页/手机放开为 `kStandardAll` |
| `gnss` | `gnss.rate`、`gnss.gga_gate.min_sats` | 写 | 不变 |
| `report` | `mqtt.interval` | 写 | 不变 |
| `netlost`（新键） | `ind.netlost.enable`、`ind.netlost.threshold_s`、`ind.netlost.beep`、`ind.netlost.mask` | 写 | 新增网页入口；手机入口待 Nav App 排期 |
| `spk`（新键） | `spk.volume`、`spk.mute_s`、`spk.delay_s`、`spk.lost_volume`、`spk.lost_tone`、`spk.led`、`spk.vibrate` | 写 | 与现有喇叭参数存储共用（`StorageModule::saveSpeaker`） |
| `bearer` | `net.apn`、`net.user`、`net.pass`、`net.auth`、`mqtt.host`、`mqtt.port`、`mqtt.user`、`mqtt.pass`、`mqtt.client_id` | 写，两段提交（§5） | 不变 |
| `bearer` | `mqtt.tls`（双向，与 `mqtt.host`/`mqtt.port` 同单提交） | 写，两段提交（§5） | 不变（`kStandardAll`） |
| 只读 | `gnss.const.*`、`gnss.out.*`、`gnss.ppp`、`gnss.sat_track`、`gnss.cutoff`、`gnss.gga_gate.enabled`、`net.enable`、`mqtt.enable`；配对策略以只读虚拟键 `pair.phone_confirm`、`pair.factory_bypass` 返回（不进注册表，无写路径） | 读 | — |
| 不开放 | `bt.wl.add`、`bt.wl.del`、`bt.pair_next`、`factory.sn`、`phone.height`、`phone.sn_pn` | 读写都拒绝 | — |

理由：
- `gnss.gga_gate.enabled` 写 0 违反 REQ-017，`net.enable`/`mqtt.enable` 写 0 等于远程把设备踢下线，所以只读。
- 白名单、配对窗口、配对策略远程可写会违反 REQ-016"须本机显式操作"。
- `gnss.out.*`、`gnss.const.*` 只影响本地蓝牙输出和测量软件，远程改动没有客户场景，误改后排查成本高。

断网告警参数（与 `NetLostConfig::valid()` 一致）：

| 键 | 类型/范围 | 默认 |
|---|---|---|
| `ind.netlost.enable` | bool | 1 |
| `ind.netlost.threshold_s` | 10–3600 | 300 |
| `ind.netlost.beep` | bool（每 5 s 两短声） | 0 |
| `ind.netlost.mask` | 1–7，bit0 PDP / bit1 NTRIP / bit2 MQTT | 7 |

LED 节奏（1 s/1 s）、蜂鸣节拍、优先级（1，低于围栏）固定不开放，保证 REQ-022 各台一致。

### 3. 协议操作

沿用 MQTT v1 的主题（`p2/<SN>/req`/`resp`/`evt`）、信封、请求 ID 重放缓存、单在途请求与包长规则；下行受 `dev.caps.limits.max_down_bytes`（现 1500 B，`main/modules/net/MqttFence.hpp` `kRxBytes`）约束。支持的设备在 `dev.caps.ops` 宣告以下操作，各为 `ver:1`；旧设备回 `2 UNSUPPORTED`。

| 操作 | `args` | 成功 `data` | 读写 |
|---|---|---|---|
| `cfg.keys` | `{}` 或 `{"page":n}` | `{keys:[{k,type,mode,min,max,enum}],page,pages,cfg_rev}`，`mode` 为 `rw`/`staged`/`ro` | 读 |
| `cfg.get` | `{"keys":["ntrip.host",...]}`，单次 ≤16 个 | `{values:{k:v},cfg_rev}`，密钥类返回 `"***"`（未设置为 `""`） | 读 |
| `cfg.set` | `{"items":{"k":v,...},"if_rev":u32?}` | 普通组：`{applied:true,cfg_rev}`；承载组：`{staged:true,applied:false,cfg_rev}` | 写 |

规则：
1. 一次 `cfg.set` 只能包含**同一组**的键；`bearer` 组必须单独发送。跨组回 `1 BAD_REQUEST`。
2. 全部键先校验（白名单 → 模式 → 类型/范围 → 组合约束），任一失败整单拒绝，不做部分写入。同组多键经设置服务 `postNetGroup` 一次提交，复用现有分组原子写。
3. `cfg_rev`：u32，持久化，每次成功提交 +1，用于平台对账。带 `if_rev` 且不符回 `9 VERSION_CONFLICT`。
4. 值与当前值相同的键视为成功、不计写入；整单全相同时 `cfg_rev` 不变。
5. 写操作只在已通过证书校验的 TLS 会话上接受（同 CA3）；明文会话只允许 `cfg.keys`/`cfg.get`，写操作回 `7 NOT_AUTHORIZED`。理由：明文会话无法防止中间人伪造下行，远程改 broker 地址等于设备劫持。代价：接入明文 broker 的设备只能本地（网页/手机/控制台）改配置，平台需在文档中说明。
6. `mqtt.tls`、`ntrip.tls` 切换时，同一单内必须同时给出对应的 `host` 与 `port`（防止只改协议导致必然失败）；缺少回 `1 BAD_REQUEST`。
7. 生效：`ntrip` 组提交后重开 NTRIP 会话；`gnss` 组下发接收机命令；`netlost`/`spk` 组即时生效（`spk` 在喇叭在线时同步下发 v2 参数帧）。
   `spk` 组语义（SPK1，2026-12-21 修订）：`cfg.get spk.*` 返回**生效值**——P2 未显式设置时为喇叭 0xB3 回读值（喇叭上位机设置），无回读时为协议默认；`cfg.set spk.*` 以生效值为底合并后整条保存，保存后视为 P2 显式设置，此后以 P2 为准下发（`alarm_protocol.md` §4.5、ADR-0027 §4a）。

结果码：复用 `1/2/3/5/6/7/9/10`。
- 未注册的键：`2 UNSUPPORTED`；
- 已注册但不在白名单或只读：`7 NOT_AUTHORIZED`，`data={key}`；
- 范围越界：`3 OUT_OF_RANGE`，`data={key}`；
- 承载组试连中：`5 BUSY`。

新增配置扩展码 `67 CFG_APPLY_FAIL`（存储已写但执行方拒绝，如接收机 NACK），`data={key,owner}`；此时持久值保持旧值。

### 4. 事件

`p2/<SN>/evt` 发布 QoS 1、非保留 `dev.cfg`：`{v:1,evt:"dev.cfg",cfg_rev,group,src}`，`src` 为 `mqtt`/`web`/`phone`/`console`。任何来源的白名单键变更都发，让平台感知本地修改。承载组结果另带 `applied` 与失败 `reason`。

### 5. 承载组两段提交

完全复用 CA3 的时序与约束（[CA3 README §MQTT 提交与对账](../protocol/mqtt/ca3/README.md)）：
1. 校验通过后写入候选记录 `mqtt/cfg_new` 或 `net/cfg_new`，旧配置保持生效；在旧链路以 QoS 1 发布 `staged:true` 应答，发布失败则丢弃候选。
2. 发布确认后开始 60 s 单调时钟窗口：断开旧连接，以候选配置完成 PDP（仅 `net.*` 变更时）、TLS、MQTT CONNECT 和必需订阅。
3. 窗口内成功才正式写入并复用新会话（当 `net` 与 `mqtt` 双记录同单提交时，先写提交标记 `mqtt/cfg_cmt` 再依次落盘正式记录，完成后清除 `cfg_new` 与 `cfg_cmt`）；失败或超时清除候选，恢复旧配置重连，必要时复位模组。上线后发 `dev.cfg`，`applied=false`，`reason` 为 `pdp`/`tls`/`mqtt`/`timeout`/`storage`/`aborted`。
4. 上电若检测到遗留提交标记 `mqtt/cfg_cmt`，按标记前滚补写正式记录后清理（保证双写掉电原子性且不重复递增 `cfg_rev`）；否则只加载正式记录并清除遗留候选 `cfg_new`。试连期间拒绝本地与远程对承载组和 MQTT CA 的写入（回 `5 BUSY`），其他组读写不受影响。

### 6. 本地入口同步修改

- `mqtt.tls` 保持 `kStandardAll`；`ntrip.tls` 由 `kLocalOnly` 放开为 `kStandardAll | kMqtt`，手机/网页可双向切换，便于客户在 TLS 与明文服务器间切换。TLS 打开时一律校验证书，不提供"TLS 但不校验"选项；`ntrip.ca_custom` 暂不入注册表（仍仅 0x12 v1 设置）。
- 新键 `ind.netlost.*` 的访问位为 `kStandardAll | kMqtt`，`spk.*` 为 `kLocalOnly | kMqtt`（手机侧喇叭参数仍走现有专用帧）。WebUI 在系统设置页新增"断网告警"卡片（开关、阈值、蜂鸣、三个链路勾选框）。
- 控制台 `ind netlost set` 保留，改为经设置服务提交，确保 `dev.cfg` 与 `cfg_rev` 一致。
- 配对策略保持现状：仅 DEV `bt pair policy set`，不新增网页/手机/MQTT 写入。

## 后果

- 正面：满足 REQ-018 的远程配置；量产设备可远程调整断网告警、NTRIP（PointPerfect 等）和上报周期；TLS 与明文服务器可按需切换。
- 代价：注册表新增 11 个键（`ind.netlost.*` 4 个、`spk.*` 7 个，总计 55 键）及 `cfg_rev` 记录，按 ADR-0029 分别存放在 `alarm`（`net_lost`、`spk`）与 `sys`（`cfg_rev`）命名空间，承载组暂存/提交标记存放在 `net/cfg_new`、`mqtt/cfg_new`、`mqtt/cfg_cmt`；承载组两段提交复用了统一的试连与回滚状态机。
- 风险：承载组改错的恢复依赖旧配置仍可用；若旧配置本身已失效（例如 SIM 已更换），只能本地恢复。平台需在文档中说明此限制。
- 不做：通用 OTA `ota.*`、日志 `log.*`（仍预留）；配对策略远程/本地新增写入入口；GNSS 输出与星座远程配置。

## 验收

1. 主机测试：白名单与模式矩阵（每键 × `Caller` × 值），跨组拒绝，整单原子性，`if_rev` 冲突，TLS 切换缺 host/port 拒绝，`cfg_rev` 持久化与重放缓存。
2. 规格：`docs/protocol/mqtt/cfg/`（`cfg.json` + `vectors.json`）由 `tools/mqtt_spec_check/check_spec.py` 校验。
3. HIL：`ntrip` 组远程切换 caster 并恢复串流；`netlost` 组远程修改阈值后 B8 复测；承载组错误 broker 地址 60 s 内回滚、正确地址提交；TLS→明文 broker 远程切换成功后该会话写入被拒、读取正常；明文→TLS 远程切换走 CA 校验。
