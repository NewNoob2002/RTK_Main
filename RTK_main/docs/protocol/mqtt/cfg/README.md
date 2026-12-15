# MQTT v1 扩展 G6：远程配置 `cfg.keys` / `cfg.get` / `cfg.set`

支持 G6-2 的设备在 `dev.caps.ops` 宣告 `cfg.keys`、`cfg.get`、`cfg.set`，各为 `ver:1`。沿用 [MQTT v1](../../mqtt_fence_protocol.md) 的主题、信封、请求 ID 重放、单在途请求与包长规则。请求上限 1500 B，响应上限 1024 B，按 UTF-8 字节计；旧设备对三个操作返回 `2 UNSUPPORTED`。

设备能力快照示例：`{"max_down_bytes":1500,"max_up_bytes":1024,...}`，其中 `max_inflight` 为 1。一次只允许一个未结请求；完成顺序保留最近 8 个终态应答。写操作、错误与冲突应答在该窗口内精确重放。`cfg.keys` / `cfg.get` 为大载荷只读操作，至少保存最近一条成功应答的完整载荷以支持在途重试；更早的缓存 ID 若目标状态已变化，则按当前设置快照重建（与 `fence.get` 的有界缓存模型一致）。

## `cfg.keys`

`args` 为 `{}` 或 `{"page":n}`，`page` 从 0 开始；省略等同 0。设备以固定页大小 5 项分页，每页应答保证不超过 1024 B。成功 `data` 为：

```json
{"keys":[{"k":"gnss.rate","type":"enum","mode":"rw","min":1,"max":20,"enum":[1,2,5,10,20]}],"page":0,"pages":11,"cfg_rev":3}
```

- `k` 为注册键名或虚拟只读键名；`type` 为 `bool`、`int`、`enum`、`text`、`source`、`sat_track` 等；`mode` 为 `rw`、`staged` 或 `ro`。
- `type=bool` 时给出 `min:0,max:1`；整数、枚举、文本和 `sat_track` 在取值域可用时给出 `min`/`max`，枚举和 `source` 另给 `enum`。
- 本代设备 `bearer` 组（`net.apn`、`net.user`、`net.pass`、`net.auth`、`mqtt.host`、`mqtt.port`、`mqtt.user`、`mqtt.pass`、`mqtt.client_id`、`mqtt.tls`）的 `mode` 报 `staged`，但实际 `cfg.set` 见下文仍回 `2 UNSUPPORTED`，待 G6-3 打开两段提交。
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

`args` 为 `{"items":{k:v,...},"if_rev":u32?}`。一次只能包含同一配置组的 1–16 个键；`if_rev` 可选。成功普通组 `data` 为 `{"applied":true,"cfg_rev":u32}`。

处理顺序固定为：白名单 → MQTT 模式 → 类型/范围 → 组合约束 → `if_rev` → 提交。任一键失败即整单拒绝，不写入任何字段；同组多键经设置服务一次提交（同一持久化记录整写，gnss 组由接收机/门控执行方原子受理）。

- 跨组请求回 `1 BAD_REQUEST`。JSON 值类型必须与键类型一致（布尔用 `true/false`，整数/枚举用十进制整数，文本/来源用字符串）；类型错误回 `1`，数值/文本超范围回 `3` 且 `data={"key":k}`。
- 值未变化的键视为成功、不写入；整单全部与当前值相同时 `cfg_rev` 不变。
- 携带 `if_rev` 且与当前 `cfg_rev` 不符回 `9 VERSION_CONFLICT`，`data={"cfg_rev":当前值}`。
- `ntrip.tls` 发生切换时，同一单必须同时包含 `ntrip.host` 与 `ntrip.port`，否则回 `1 BAD_REQUEST`；值未变化的同值写不受此限。`mqtt.tls` 的切换约束同样适用，但本代 `bearer` 组先回 `2 UNSUPPORTED`。
- 写操作仅在已通过证书校验的 TLS 会话接受；明文会话（未校验证书或非 TLS）的 `cfg.set` 一律回 `7 NOT_AUTHORIZED`，`data={}`。
- 本代 `bearer` 组一律回 `2 UNSUPPORTED`，`data={"group":"bearer"}`；`cfg.keys` 中其 `mode` 仍报 `staged`。
- 唯一交接槽被占用时回 `5 BUSY`；持久化失败回 `6 STORAGE_FAIL`；未注册键回 `2 UNSUPPORTED`。误设 `mqtt.enable=0`、`gnss.gga_gate.enabled=0` 等不在白名单的键回 `7 NOT_AUTHORIZED`。
- 执行方拒绝（例如接收机 NACK / 超时不生效）回新增配置扩展码 `67 CFG_APPLY_FAIL`，`data={"key":k,"owner":owner}`（本卡执行方为 `gnss`），持久值保持旧值。

`cfg_rev` 为持久化 u32，每次成功提交 +1；一次本地提交同时修改 `bearer` 与 `report` 两个组时仍只 +1，但会为该次提交的每个受影响组各发一条 `dev.cfg` 事件。`cfg.set` 的 `cfg_rev` 应答取提交完成后的当前值。

## 事件 `dev.cfg`

任意来源（`mqtt`、`web`、`phone`、`console`）修改白名单键并成功提交后，设备在 `p2/<SN>/evt` 以 QoS 1、非保留方式发布：

```json
{"v":1,"evt":"dev.cfg","cfg_rev":4,"group":"ntrip","src":"mqtt"}
```

`group` 为 `ntrip`、`gnss`、`report`、`netlost`、`spk`、`bearer`；`src` 为 `console`、`web`、`phone`、`mqtt`（内部来源归为 `console`）。事件可能因掉电或离线队列覆盖而丢失；平台收到事件或上线后应通过 `cfg.keys` / `cfg.get` 对账。

## 错误码

复用通用码 `1 BAD_REQUEST`、`2 UNSUPPORTED`、`3 OUT_OF_RANGE`、`5 BUSY`、`6 STORAGE_FAIL`、`7 NOT_AUTHORIZED`、`9 VERSION_CONFLICT`、`10 PAYLOAD_TOO_LARGE`，并新增配置扩展码 `67 CFG_APPLY_FAIL`。错误应答的 `data` 形态：

| code | data |
| ---: | --- |
| 1/2/5/6/10 | `{}`（`bearer` 的 `2` 例外：`{"group":"bearer"}`） |
| 3/7 | `{"key":k}`（明文 `cfg.set` 的 `7` 与 `cfg.keys` 页越界的 `3` 为 `{}`） |
| 9 | `{"cfg_rev":u32}` |
| 67 | `{"key":k,"owner":"gnss"}` |

## 已知限制

- **配置记录与 `cfg_rev` 分两次 NVS 写入。** 业务记录先提交，随后才写 `cfg_rev`；若在这两次写入之间掉电，`cfg_rev` 可能落后一次（或写入失败后由 kLink 限频补写）。平台对账必须以 `cfg.get` 返回的实际值为准，`cfg_rev` 仅作变更提示，不能单独作为同步完成的依据。
- 本代固件 `bearer` 组仍为 `staged` 只读模式：`cfg.set` 返回 `2 UNSUPPORTED`，不影响 `cfg.keys`/`cfg.get`；G6-3 才启用两段试连提交。
- 明文会话只能读配置，不能远程修改；接入明文 broker 的设备需经 TLS 或本地入口（网页/手机/控制台）修改配置。
- `cfg.get` / `cfg.keys` 的旧 ID 重放按当前快照重建，只保证最近一条成功应答的完整载荷精确重放；平台不要依赖更早 ID 的历史快照语义。
- 离线事件邮箱有界，平台长时间离线时可能只保留最近若干条 `dev.cfg`，上线后需全量对账。

[Schema](cfg.json) 与 [一致性向量](vectors.json) 由 `tools/mqtt_spec_check/check_spec.py` 校验。
