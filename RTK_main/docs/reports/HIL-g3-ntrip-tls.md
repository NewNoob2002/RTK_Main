# HIL-g3 — NTRIP over TLS（EC600U `QSSLOPEN` + `ca/ntrip`）

- **日期**：2026-12-11（UTC+08:00）
- **对象**：`feat/req-gap-closure` 工作树中未提交的 G3 改动（需求 REQ-014 / REQ-021，见 `docs/requirements/REQ-GAP-STATUS.md`）
- **镜像**：ESP-IDF v6.1.1，`builds/review-g3-idf/rtk_main.bin`，1,663,152 B，SHA-256 `2ff31f690eb7470f2ade44e98e21546807cf689d3feb823be5ab9576cdbc503d`；同一工作树 `tools/ci/run_gates.sh --prefix review-g3` 49/49 PASS
- **台架**：P2 v1.41，SN `1826M0056`，ESP32 rev 3.1，EC600U + CM680；控制台 UART0 `/dev/ttyACM0` 2 Mbaud；室内无定位
- **测试 caster**：自建 VPS 上的 RTK Cert Lab。2102 端口为 NTRIP over TLS（仅 TLS 1.2，服务端证书由自建“RTK NTRIP Test CA”签发，SAN 为 IP），2101 端口为明文；两者都把请求中继到原有 caster `47.103.96.216:8080/Office`。可切换服务端模式：`tls_valid`（正确证书）、`tls_wrong_ca`（另一 CA 签发）、`tls_wrong_san`（SAN 与主机不符）
- **证据**：已忽略目录 `RTK_main/builds/g3-hil-logs/`（控制台日志按步骤编号）；服务端事件取自 Cert Lab `/api/status`

## 结果

| # | 项目 | 结果 | 实测 |
|---|---|---|---|
| T0 | 升级兼容 | PASS | 从 V3.1.4（无 `ntrip_tls` 键）Wi-Fi OTA 升级，HTTP 200，47.0 s，切到 `app0` 并确认 `valid`。升级后 `ntrip.tls=0`，原明文 NTRIP 配置保持并继续 `streaming`。`02-ota.log`、`03-post-ota.log`、`04-pre-ca.log` |
| T1 | 导入 NTRIP CA | PASS | Web `POST /ca?target=ntrip` 返回 `state=valid size=1155 cn="RTK NTRIP Test CA" not_after=2036-12-05`，回蓝牙模式后 `ca info ntrip` 一致。`05-ca-import.json`、`06-bt.log` |
| T2 | TLS 正常证书 | PASS | `config set ntrip.host/port/tls` 切到 `:2102` + `tls=1`，约 2.6 s 进入 `streaming`（首次 `QIOPEN` 返回 567 是切换时旧明文连接的残留结果，被丢弃后正常重连）。服务端 `RELAY_OK TLSv1.2/ECDHE-RSA-AES256-GCM-SHA384 reused=0`，GGA 每 10 s 上送。`07-t1-tls-valid.log` |
| T3 | 错误 CA | PASS | 服务端 `TLSV1_ALERT_UNKNOWN_CA`（设备拒绝证书）；设备 `QSSLOPEN` 返回 579，退避 2/4/8/16 s，`ntrip state=error error=link`，RTCM 计数不再增长。没有回落到明文或不校验。`08-tls_wrong_ca.log` |
| T4 | 主机名不符 | PASS | 服务端 `SSLV3_ALERT_BAD_CERTIFICATE`；设备表现同 T3。`08-tls_wrong_san.log` |
| T5 | 重启保持 | PASS | `sys reboot` 后 `ntrip.tls=1`、`ntrip.port=2102` 保持，重新 `streaming`，服务端 `reused=0`（每次完整握手，`session_cache` 已禁用）。`10-reboot.log` |
| T6 | 运行中删除 CA | PASS | `ca del ntrip` 后立即 `streaming → error`，`error=tls_ca_unavailable`，`conn0` 回到 `idle`，不再发起连接。`11-ca-missing.log` |
| T7 | 切回明文 | PASS | `tls=0` + `:2101` 后正常 `streaming`；`tls` 开关切换时旧 TLS 连接被关闭重建。`12-plain2101.log` |
| T8 | 恢复原配置 | PASS | 恢复 `47.103.96.216:8080`、`tls=0`，`streaming`。`13-restore.log` |

## 观察

- 服务端日志中切换瞬间有一次 `TLS_FAIL ... http request`：切到 2101 时，模块向旧的 2102 TLS 连接发出了一次明文请求，随后连接被替换。只影响切换的那一次，连接重建后正常。
- 服务端在 T5 里记录了一次 `TIMEOUT ... no NTRIP request`：重启前建立的 TLS 连接随设备复位断开，属预期。
- `QSSLOPEN` 证书失败统一返回 579；G3 初版归为 `error=link`，后续在 `feat/ntrip-tls-errors` 中已区分 579 为 `error=tls_handshake`（见下节）。网页与 App 端尚未透出该细分错误码，若客户需要在 App 上看到原因，另开工作项。
- 控制台 `ntrip status` 未显示 `tls` 字段，需用 `config get ntrip.tls` 查看。

## 后续补充：`feat/ntrip-tls-errors`（区分 TLS 握手失败 579）

- **改动**：`NtripError::kTlsHandshake`（`tls_handshake`），`LinkFsm::connFailed` 在调用 `onOpened(false)` 回调前写入 `lastError`/`lastErrorCode`，`NetModule::connOpened` 识别 EC600U `+QSSLOPEN` 返回码 `579` 上报 `tls_handshake`（TCP 端口拒绝/不可达返回 `566`，仍报 `link`）；补充主机回归测试并更新 `docs/adr/ADR-0021-cellular-ec600u.md`。
- **模组码实测依据**（2026-12-11 P2 台架探针）：CA 不符、主机名不符、对端为明文端口均返回 `579`；端口拒绝与不可达返回 `566`。模组不细分“证书不受信”与“对端非 TLS”。
- **门禁**：`tools/ci/run_gates.sh --prefix ntrip-err` **49/49 PASS**，`rtk_main.bin` 1,663,312 B。
- **固件端到端 HIL**：**`NOT_RUN`**（按 2026-12-11 用户指示暂不执行新固件 HIL，待后续统一补测错误 CA 显示 `tls_handshake` 与端口不通显示 `link`）。

## 未覆盖

- PointPerfect Flex 或其他公网 TLS caster（REQ-021）：需要客户账号。
- TLS 1.3：EC600U 配置为 `sslversion 3`（TLS 1.2），服务端也仅开 1.2。
- 密码套件固化（G4）：本次协商为 `ECDHE-RSA-AES256-GCM-SHA384`，未限定列表。
- 4G 长时间断网恢复后的 TLS 重连，断电（非软件复位）场景。
