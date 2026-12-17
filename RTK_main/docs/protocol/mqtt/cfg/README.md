# MQTT v1 扩展 G6：远程配置 `cfg.keys` / `cfg.get` / `cfg.set`

支持 G6-2/G6-3 的设备在 `dev.caps.ops` 宣告 `cfg.keys`、`cfg.get`、`cfg.set`，各为 `ver:1`。沿用 [MQTT v1](../../mqtt_fence_protocol.md) 的主题、信封、请求 ID 重放、单在途请求与包长规则。请求上限 1500 B，响应上限 1024 B，按 UTF-8 字节计；旧设备对三个操作返回 `2 UNSUPPORTED`。

设备能力快照示例：`{"max_down_bytes":1500,"max_up_bytes":1024,...}`，其中 `max_inflight` 为 1。一次只允许一个未结请求；完成顺序保留最近 8 个终态应答。写操作、错误与冲突应答在该窗口内精确重放。`cfg.keys` / `cfg.get` 为大载荷只读操作，至少保存最近一条成功应答的完整载荷以支持在途重试；更早的缓存 ID 若目标状态已变化，则按当前设置快照重建（与 `fence.get` 的有界缓存模型一致）。

## `cfg.keys`

`args` 为 `{}` 或 `{"page":n}`，`page` 从 0 开始；省略等同 0。设备以固定页大小 5 项分页，每页应答保证不超过 1024 B。成功 `data` 为：

```json
{"keys":[{"k":"gnss.rate","type":"enum","mode":"rw","min":1,"max":20,"enum":[1,2,5,10,20]}],"page":0,"pages":11,"cfg_rev":3}
```

- `k` 为注册键名或虚拟只读键名；`type` 为 `bool`、`int`、`enum`、`text`、`source`、`sat_track` 等；`mode` 为 `rw`、`staged` 或 `ro`。
- `type=bool` 时给出 `min:0,max:1`；整数、枚举、文本和 `sat_track` 在取值域可用时给出 `min`/`max`，枚举和 `source` 另给 `enum`。
- `bearer` 组（`net.apn`、`net.user`、`net.pass`、`net.auth`、`mqtt.host`、`mqtt.port`、`mqtt.user`、`mqtt.pass`、`mqtt.client_id`、`mqtt.tls`）的 `mode` 报 `staged`，经 `cfg.set` 走两段提交（见下文）。
- 只读白名单键（`gnss.const.*`、`gnss.out.*`、`gnss.ppp`、`gnss.sat_track`、`gnss.cutoff`、`gnss.gga_gate.enabled`、`net.enable`、`mqtt.enable`）报 `ro`。
- 虚拟只读键 `pair.phone_confirm`、`pair.factory_bypass` 也随页返回，`mode` 为 `ro`，不进入设置注册表，无写路径。
- `page >= pages` 回 `3 OUT_OF_RANGE`（`data={}`）；`page` 类型错误回 `1 BAD_REQUEST`。
- 未开放键（`bt.wl.add`、`bt.wl.del`、`bt.pair_next`、`factory.sn`、`phone.height`、`phone.sn_pn`）不出现在 `keys` 中。

## `cfg.get`

`args` 为 `{"keys":["ntrip.host","ind.netlost.threshold_s"]}`，单次 1–16 个键，不允许重复。成功 `data` 为 `{values:{k:v},cfg_rev}`：

- 布尔键返回 JSON 布尔值，整数/枚举键返回 JSON 整数，文本与来源键返回 JSON 字符串。
- 密钥类（`ntrip.pass`、`mqtt.pass`、`net.pass`）只写：已设置返回 `"***"`，未设置返回 `""`。
- 虚拟只读键返回配对策略的当前布尔值。
- 未注册键回 `2 UNSUPPORTED`；已注册但不在 MQTT 白名单的键回 `7 NOT_AUTHORIZED`，`data={"key":k}`；列表为空、重复或超过 16 个回 `1 BAD_REQUEST`。
- 若成功结果无法装入 1024 B 上行，回 `10 PAYLOAD_TOO_LARGE`，`data={}`。
- 明文会话仍允许 `cfg.keys` 与 `cfg.get`。

## `cfg.set`

`args` 为 `{"items":{k:v,...},"if_rev":u32?}`。一次只能包含同一配置组的 1–16 个键；`if_rev` 可选。成功 `data` 有两种形态：

- 普通组：`{"applied":true,"cfg_rev":u32}`；
- `bearer` 组实际发生变化并暂存成功：`{"staged":true,"applied":false,"cfg_rev":u32}`，其中 `cfg_rev` 仍为暂存前的当前值；
- `bearer` 组整单与当前值相同（无变化）：按普通成功处理 `{"applied":true,"cfg_rev":u32}`，不写候选、不启动试连、`cfg_rev` 不变。

处理顺序固定为：白名单 → MQTT 模式 → 类型/范围 → 组合约束 → 试连 BUSY 检查（`bearer`）→ `if_rev` → 提交。任一键失败即整单拒绝，不写入任何字段；同组多键经设置服务一次提交（同一持久化记录整写，gnss 组由接收机/门控执行方原子受理）。

- 跨组请求回 `1 BAD_REQUEST`。JSON 值类型必须与键类型一致（布尔用 `true/false`，整数/枚举用十进制整数，文本/来源用字符串）；类型错误回 `1`，数值/文本超范围回 `3` 且 `data={"key":k}`。
- 值未变化的键视为成功、不写入；整单全部与当前值相同时 `cfg_rev` 不变。
- 携带 `if_rev` 且与当前 `cfg_rev` 不符回 `9 VERSION_CONFLICT`，`data={"cfg_rev":当前值}`。
- `ntrip.tls`、`mqtt.tls` 发生切换时，同一单必须同时包含对应的 `host` 与 `port`（`ntrip.host`/`ntrip.port` 或 `mqtt.host`/`mqtt.port`），否则回 `1 BAD_REQUEST`；与当前值相同的同值写不受此限。
- 写操作仅在已通过证书校验的 TLS 会话接受；明文会话（未校验证书或非 TLS）的 `cfg.set` 一律回 `7 NOT_AUTHORIZED`，`data={}`。
- 唯一交接槽被占用时回 `5 BUSY`；持久化失败回 `6 STORAGE_FAIL`；未注册键回 `2 UNSUPPORTED`。误设 `mqtt.enable=0`、`gnss.gga_gate.enabled=0` 等不在白名单的键回 `7 NOT_AUTHORIZED`。
- 执行方拒绝（例如接收机 NACK / 超时不生效）回新增配置扩展码 `67 CFG_APPLY_FAIL`，`data={"key":k,"owner":owner}`（本卡执行方为 `gnss`），持久值保持旧值。

### `bearer` 两段提交与回滚

`bearer` 组完全复用 [CA3 的 MQTT 提交与对账时序](../ca3/README.md#mqtt-提交与对账)：

1. 校验通过且与正式记录有差异后，写入候选记录 `net/cfg_new`（仅 `net.*` 变化）与 `mqtt/cfg_new`（仅 `mqtt.*` 变化），正式记录继续生效；旧配置保持在线。设备先在旧链路以 QoS 1 发布 `{staged:true,applied:false,cfg_rev}` 应答；发布失败则丢弃候选并保持旧会话。
2. 收到匹配的发布成功结果后，以单调时钟开启 60 s 试连窗口。设备断开旧连接，按候选配置完成 PDP（仅 `net.*` 变化时重做）、TLS（候选为 TLS 时）、MQTT CONNECT 和必需的 QoS 1 订阅。试连连接不发布 `online:true`，也不处理业务请求。
3. 窗口内全部成功才发起正式写入，并在写入成功后 `cfg_rev` +1、清除候选、复用已通过验证的会话发布 `online:true` 并恢复业务。
4. 试连失败、超时或正式写入失败时清除候选、保持正式记录与 `cfg_rev` 不变、恢复旧配置重连；模组结果无法关联时先复位模组隔离迟到通知。上线后通过 `dev.cfg` 上报结果，失败原因 `reason` 为 `pdp`、`tls`、`mqtt`、`timeout`、`storage`、`aborted`。
5. 上电只加载正式记录并清除遗留候选；写正式记录前掉电使用旧配置，正式提交成功后掉电使用新配置。异常重启可能缺失结果事件，平台上线后应查询对账。
6. 试连期间（含暂存应答、试连及正式结算在途），远程对 `bearer` 组与 MQTT CA 的写入/删除回 `5 BUSY`；本地（网页/手机/控制台）对承载组写入与 MQTT CA 写/删也按各自协议的忙语义拒绝。其他组读写与 NTRIP/HTTP CA 不受影响。

`cfg_rev` 为持久化 u32，普通组每次成功提交 +1，`bearer` 仅在正式提交成功时 +1；一次本地提交同时修改 `bearer` 与 `report` 两个组时仍只 +1，但会为该次提交的每个受影响组各发一条 `dev.cfg` 事件。`cfg.set` 的 `cfg_rev` 应答对暂存为暂存前值，对普通提交为提交完成后的当前值。

## 事件 `dev.cfg`

任意来源（`mqtt`、`web`、`phone`、`console`）修改白名单键并成功提交后，设备在 `p2/<SN>/evt` 以 QoS 1、非保留方式发布：

```json
{"v":1,"evt":"dev.cfg","cfg_rev":4,"group":"ntrip","src":"mqtt"}
```

`group` 为 `ntrip`、`gnss`、`report`、`netlost`、`spk`、`bearer`；`src` 为 `console`、`web`、`phone`、`mqtt`（内部来源归为 `console`）。

承载组试连结果另带 `applied` 与失败 `reason`：

```json
{"v":1,"evt":"dev.cfg","cfg_rev":4,"group":"bearer","src":"mqtt","applied":false,"reason":"tls"}
{"v":1,"evt":"dev.cfg","cfg_rev":5,"group":"bearer","src":"mqtt","applied":true}
```

`applied=true` 仅用于正式提交成功且 `cfg_rev` 已递增的结果，不带 `reason`；`applied=false` 必带 `reason`，取值为 `pdp`、`tls`、`mqtt`、`timeout`、`storage`、`aborted`。非承载组事件不带 `applied`/`reason`。事件可能因掉电或离线队列覆盖而丢失；平台收到事件或上线后应通过 `cfg.keys` / `cfg.get` 对账。

## 错误码

复用通用码 `1 BAD_REQUEST`、`2 UNSUPPORTED`、`3 OUT_OF_RANGE`、`5 BUSY`、`6 STORAGE_FAIL`、`7 NOT_AUTHORIZED`、`9 VERSION_CONFLICT`、`10 PAYLOAD_TOO_LARGE`，并新增配置扩展码 `67 CFG_APPLY_FAIL`。错误应答的 `data` 形态：

| code | data |
| ---: | --- |
| 1/2/5/6/10 | `{}` |
| 3/7 | `{"key":k}`（明文 `cfg.set` 的 `7` 与 `cfg.keys` 页越界的 `3` 为 `{}`） |
| 9 | `{"cfg_rev":u32}` |
| 67 | `{"key":k,"owner":"gnss"}` |

试连期间对 `bearer` 组或 MQTT CA 的远程写入回 `5 BUSY`（`data={}`）；对 MQTT CA 的远程查询仍正常。

## 已知限制

- **配置记录与 `cfg_rev` 分两次 NVS 写入。** 业务记录先提交，随后才写 `cfg_rev`；若在这两次写入之间掉电，`cfg_rev` 可能落后一次（或写入失败后由 kLink 限频补写）。平台对账必须以 `cfg.get` 返回的实际值为准，`cfg_rev` 仅作变更提示，不能单独作为同步完成的依据。
- **承载组正式双写支持掉电前滚恢复。** 同时修改 `net.*` 与 `mqtt.*` 时，设备在写正式记录 `net/apn_v3`、`mqtt/cfg` 之前先持久化提交标记 `mqtt/cfg_cmt`，全部正式写入完成后才先清标记再清候选。双写窗口内掉电重启后，上电见有效标记会自动从候选前滚完成两条正式记录，无标记则丢弃候选保留完整旧配置；仅在持续 Flash 硬件故障导致上电前滚也失败的极端情况下需依赖平台对账。
- **明文会话与重放缓存。** 明文会话只能读配置，不能远程修改；接入明文 broker 的设备需经 TLS 或本地入口（网页/手机/控制台）修改配置。将 TLS 切换为明文后，该会话后续新的远程写入会被拒绝（读取正常）；但若在缓存窗口内以相同请求 `id` 在明文会话重放一条先前已在 TLS 会话完成并缓存的 `cfg.set`，会直接返回缓存的终态应答（如 `code=0`）而不再重检会话安全性。
- **`cfg.get` 不提供跨组原子快照。** 单次 `cfg.get` 按请求键顺序逐项读取当前已提交值，若读取期间本地入口并发修改不同配置组，返回结果可能混合修改前后的不同组值；平台需强一致视图时应结合 `cfg_rev` 再次查询对账。
- `cfg.get` / `cfg.keys` 的旧 ID 重放按当前快照重建，只保证最近一条成功应答的完整载荷精确重放；平台不要依赖更早 ID 的历史快照语义。
- 离线事件邮箱有界，平台长时间离线时可能只保留最近若干条 `dev.cfg`，上线后需全量对账。

[Schema](cfg.json) 与 [一致性向量](vectors.json) 由 `tools/mqtt_spec_check/check_spec.py` 校验。
