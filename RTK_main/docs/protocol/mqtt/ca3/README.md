# MQTT v1 扩展 CA3

支持 CA3 的设备在 `dev.caps.ops` 宣告 `cfg.ca.get`、`cfg.ca.set`、`cfg.ca.reset`，各为 `ver:1`。沿用 [MQTT v1](../../mqtt_fence_protocol.md) 的主题、信封、重放规则及错误编码。请求上限 1500 B，响应上限 1024 B，按 UTF-8 字节计。每台设备只允许一个在途请求。平台收到每页成功应答后才发下一页。旧设备对 CA3 操作返回 `2 UNSUPPORTED`。

- `cfg.ca.get` 的 `args` 为 `{"target":"mqtt"}`，合法目标为 `mqtt`、`ntrip`、`http`。成功的 `data` 返回 `target` 和 `state`。状态为 `none`、`valid`、`expired` 或 `time_unknown`。有证书时还返回原始 PEM 的 `sha256`、`size`、第一张证书的 `cn` 和证书链最早到期日 `not_after`（UTC `YYYY-MM-DD`）。MQTT 槽另返回 `pending_sha256`，无候选时为 `null`。查询只返回摘要和元数据。
- `cfg.ca.set` 每页都带 `target`、`sha256`、`size`、`page`、`pages`、`pem_b64`。SHA-256 为完整原始 PEM 的 64 位小写十六进制值。原文大小为 1–4096 B，使用标准 base64 和规范填充。页号从 0 开始，固定原文页长 768 B，尾页为剩余字节，`pages=ceil(size/768)`。首片须为第 0 页，后续页须保持目标、摘要和大小一致。错序、会话不符、断线或 60 s 无有效进展会丢弃未完成上传。同 ID、同负载的重试不会重复追加或延长超时。
- `cfg.ca.set` 的成功应答带 `data.target`、`data.sha256`、`data.staged`、`data.applied`。非末页两标记均为 `false`。MQTT 末页暂存成功为 `true/false`，NTRIP 和 HTTP 末页持久化成功为 `false/true`。NTRIP 和 HTTP 的成功表示存储提交。
- `cfg.ca.reset` 以相同的 `args` 删除目标，成功的 `data` 返回 `target`。空槽返回 `32 NOT_FOUND`。删除自定义 MQTT CA 后，后续连接沿用固件配置，有预装 CA 的构建可重新使用预装 CA，其余 TLS 构建需本地导入证书才能恢复。MQTT 目标必须已有可用的自定义 CA 才可从平台轮换。

所有 `set` 和 `reset` 仅接受于已通过证书校验的活动 TLS 会话。生产 broker 应禁止保留请求并限制写入角色。设备证书时钟优先使用 GNSS UTC；室内无 GNSS 时回退到 4G 网络时间（EC600U `AT+QLTS`），样本 24 h 内有效，与 GNSS 相差超过 300 s 时以 GNSS 为准并告警。两者都缺失时槽状态可为 `time_unknown`；已判定过期的证书在时间源丢失后保持 `expired`，不会回到 `time_unknown`。MQTT 候选试连仍由模组执行服务端证书校验。请求 `ts` 用于既有协议语义。

## MQTT 提交与对账

1. 末页通过摘要和证书校验后，设备写入 `mqtt_new`。原 CA 保持生效，设备先在旧链路以 QoS 1 发布末页应答。应答发布失败时放弃候选。
2. 收到匹配的发布成功结果后，以单调时钟开始 60 s 试连窗口。关闭旧连接，以候选证书按同一配置完成 TLS、MQTT CONNECT 和必需的 QoS 1 订阅。设备在窗口内取得确认才发起正式槽写入。在途正式写入由存储结果结算，候选会话在成功提交后才发布保留的 `online:true` 并处理业务。
3. 写入成功后复用通过验证的候选会话。失败或超时则保留旧正式槽，由旧 CA 恢复连接。模组结果无法关联时先复位模组，旧链路恢复耗时另计。重新上线后通过 `p2/<SN>/evt` 发 QoS 1、非保留 `dev.ca`，包含 `v=1`、`evt`、`target="mqtt"`、候选 `sha256` 和 `applied`。失败还带 `reason`，枚举为 `tls`、`mqtt`、`timeout`、`storage`、`aborted`。
4. 上电只加载正式槽，清除遗留候选。平台收到暂存应答后等最终事件，或上线后用新 ID 查询正式摘要。设备有候选期间暂停业务应答，正常查询返回 `pending_sha256:null`。事件可能因掉电或链路故障缺失。

若 Flash 故障恰好发生在 NVS 写出新正式记录后、清理旧记录时，设备本次报告 `storage`。重启后 NVS 可能恢复已通过试连的新记录，平台以重启后查询的正式摘要为准。

CA3 使用 `1 BAD_REQUEST`（字段或编码错误）、`3 OUT_OF_RANGE`（数值范围）、`4 CRC_MISMATCH`（完整 PEM 的 SHA-256 不符）、`5 BUSY`、`6 STORAGE_FAIL`、`7 NOT_AUTHORIZED`、`8 TXN_INVALID`（会话参数、顺序或超时）、`10 PAYLOAD_TOO_LARGE`、`32 NOT_FOUND`，并分配配置扩展码 `64 CA_PARSE_FAIL`、`65 CA_NOT_CA`、`66 CA_EXPIRED`（链上任一证书过期或尚未生效）。

[扩展 Schema](ca3.json) 与 [一致性向量](vectors.json) 由 `tools/mqtt_spec_check/check_spec.py` 校验。页数、跨页摘要、会话和试连时序由实现校验。
