# 任务卡 CA3 — MQTT CA 远程两段提交与回滚

范围：REQ-014 / REQ-015 的 MQTT `cfg.ca.*`，基于已合入的 CA1/CA2。线路行为见 [CA3 扩展](../protocol/mqtt/ca3/README.md)，平台联调见[平台确认清单](../handoff/sw-2026-12-08/CA3-platform-checklist.md)。

## 1. 目标与现状

- 实现 `cfg.ca.get`、`cfg.ca.set`、`cfg.ca.reset` 和 `dev.ca` 事件。`mqtt` 目标先暂存、再用新 CA 试连，最终提交或回滚。`ntrip`、`http` 目标收齐并验证后直接写入各自存储槽。
- 复用 CA1 的 `CaStore`、X.509 校验和 MQTT 动态 CA 加载。MQTT 远程上传使用 `mqtt_new` 暂存键，正式槽和其它目标保持单键存储。
- 扩展 Schema 与向量独立于已冻结的 [MQTT 围栏协议 v1.0.1](../protocol/mqtt_fence_protocol.md)。
- 本卡涉及固件、平台协议及联调工具。NTRIP over TLS、4G HTTPS 客户端、密码套件文档和 G3 蓝牙堆优化均有独立范围。

## 2. 线路与分片

- 沿用 `p2/<SN>/req`、`resp`、`evt`、v1 信封和请求 ID 语义。完整实现且验证后才在 `dev.caps.ops` 宣告三项 CA 操作。保留旧 12 项操作、1500 B 下行、1024 B 上行和每台设备 `max_inflight=1`。
- `get` 返回生效证书的 `target/state/sha256/size/not_after/cn`。有候选时 MQTT 暂停业务应答，因此在线查询的 `pending_sha256` 为 `null`。平台按末页应答判断候选是否已暂存。无证书时的返回形式见平台确认清单。
- `set` 每页带 `target/sha256/size/page/pages/pem_b64`。页号从 0 开始，使用标准 base64 和 64 位小写十六进制 SHA-256，按原始 PEM 字节计算。原文 1–4096 B，固定 768 B 切页，尾页为剩余字节，最多 6 页。整包按 JSON UTF-8 字节计量。
- 每页按序、逐页等应答。一致校验 `target/sha256/size/pages` 和分片位置，收齐后复用 CA1 的解析、CA 属性及可靠时钟有效期检查。未完成会话在设备 MQTT 断开或最后一片有效进展后 60 s 作废，页序或会话参数不符终止当前 MQTT 上传。相同 ID 和负载的重发走缓存，不追加分片、不续期。
- 非末页回 `staged=false, applied=false`。MQTT 末页回 `staged=true, applied=false`；NTRIP/HTTP 末页持久化成功回 `staged=false, applied=true`。`reset` 删除指定槽。所有目标的写入和删除均要求活动 TLS 会话已完成证书校验。

## 3. 保存、试连与恢复

1. **暂存。** 校验通过后以现有 blob 格式单键写入 `spiffs/ca/mqtt_new`。`ca/mqtt` 和本地查询的生效摘要继续指向旧 CA。MQTT 目标的远程轮换以当前已验证的 TLS 会话和已导入的可用自定义 CA 为前提。
2. **应答。** 收到旧链路末页 `resp` 的匹配 QoS 1 发布成功结果后才启动试连。发布失败或等待到期时放弃候选并保留旧 CA。平台应在设备上线后用新 ID 查询对账。
3. **试连。** 重新上传候选 PEM，使用同一配置完成实际证书校验、MQTT CONNACK 和 QoS 1 SUBACK。试连从末页发布成功计 60 s。可在期限内发起正式写入，在线公告及业务须等写入成功，已发起的正式写入按存储结果结算。
4. **提交。** 验证通过后单键原子替换 `ca/mqtt`。仅在写入成功后发布生效摘要，清理 `mqtt_new` 并经新链路发 `dev.ca`，候选哈希对应 `applied=true`。已试连成功的会话继续使用相同证书，避免提升后重复重连。进入终态后 `pending_sha256` 为 `null`；暂存键清理失败时，启动仍以正式槽为准并重做清理。
5. **回滚。** 试连失败、超时、配置前提变化或正式写入失败时清理暂存，恢复旧 CA。旧 UFS 文件缺失时，从旧正式槽重新上传。若客户端索引上的旧 AT 结果归属不明，先复位模组。恢复后 `dev.ca` 带候选摘要、`applied=false` 和原因 `tls/mqtt/timeout/storage/aborted`。恢复耗时与 60 s 试连窗口单独计量。
6. **掉电。** 半包上传只在 RAM；启动使用 `ca/mqtt`，清理残留 `mqtt_new`。写正式槽之前掉电使用旧 CA，写成功后掉电使用新 CA。启动只读取正式槽，平台用新 ID 查询生效摘要对账。异常重启可能没有最终事件。

## 4. 任务边界与并发

- `MqttProto` 解析、限制包长、编码响应及能力；`MqttClient`/`NetModule` 推进 AT、发布结果、跟踪试连和 CA 绑定。沿用有界跨任务交接，证书解析与写入在现有非实时执行边界处理；不得让 `kNet` 等待持久化。交换区在执行方完成前保持有效。
- 补齐 `CaStore` 的候选校验、读取、原子提升和清理。试连期间拒绝本地及远程 CA 写入/删除，候选读取仍能借用现有证书缓冲；本地查询继续可用。MQTT 配置或承载变化时终止试连，由正常重连流程接管。清理和回滚回调按候选或连接代次核对，避免迟到完成覆盖当前结果。
- 复用单一有界分片缓冲和现有 AT 上传通路；不上报 PEM，也不记入日志。远程与 HTTP、蓝牙共享上传所有权；控制台删除同样受事务保护。保留 `freset` 和 OTA 后生效槽的既有约定。

## 5. 验收

- **主机测试（常规及 ASan/UBSan）**：用 `ca_check`、`main_host_check` 中相关 MQTT/网络场景及协议向量覆盖 1、768、769、4096、4097 B，1500/1501 B 信封，非法 base64、散列不符、漏页/乱序、重复 ID、断线和 60 s 边界。覆盖无证书、三目标隔离、跨通道并发、末页应答丢失、UFS/建链失败、正式槽写失败、迟到的连接/发布完成以及断电恢复。长度边界用分片层测试，证书校验用真实 PEM fixture。
- **协议兼容**：扩展 Schema 与向量覆盖 3 个操作及 `dev.ca`；旧固件返回 `UNSUPPORTED`，旧客户端仍可读取 `dev.caps` 并使用原有操作；旧冻结契约校验和及 `tools/mqtt_spec_check/check_spec.py` 通过。
- **P2 + EC600U HIL**：BT 模式和 Wi-Fi 配置模式各验证成功切换、候选 CA 无法验证 broker 证书链时回滚、链路超时回滚及旧 UFS 文件缺失时恢复；验证末页应答发布故障、暂存后掉电、正式写入后掉电，记录 `resp`、`online`、`dev.ca` 及重启后的 `cfg.ca.get`。记录试连开始至提交/回滚决策的耗时、旧链路恢复耗时，以及并发 NTRIP/围栏回归。删除 MQTT CA 后以 Web 或蓝牙恢复并实际重连。
- **固件资源**：按 CA1/CA2 的构建档位核对零新增告警、G7b 和冻结校验；记录 Flash、静态 DRAM、`kNet`、存储执行任务栈余量、内部堆最低值与最大连续块。对照同构建的 CA1/CA2 基线，单列既有 G3 `largest=31,744 B`（目标 `32,768 B`）及 CA3 增量。

依据：[REQ-014/015](../requirements/P2-nextgen-customer.md)、[CA1/CA2 HIL](../reports/HIL-ca1-ca2.md)、[CaStore](../../main/modules/ca/CaStore.cpp)、[MQTT CA 绑定](../../main/modules/net/NetModule.cpp)、[MQTT 会话状态机](../../main/modules/net/MqttClient.cpp)。
