# 4G HTTP(S) CA 证书验证接口与测试矩阵

状态：**已批准（v0.1 探测基线）**（CA4 任务卡已归档：`git show b9035a6:RTK_main/docs/tasks/CA4-http-ca-verify.md`）

维护控制台权限门控不改变 CA 验证协议，详见 ADR-0031。
适用模组：Quectel EC600U（参考 *Quectel ECx00U & EGx00U HTTP(S) Application Note* 与 *SSL Application Note*）
用途定位：覆盖 4G HTTPS 证书链验证与通用 HTTP(S) 传输基础（支持后续自定义 JSON/二进制协议或文件下载演进，不仅限于 OTA）。

---

## 1. EC600U AT 指令序列与超时约定

| 阶段 | AT 命令 | 期望交互 / 终结 | AT 超时 | 异步 URC 超时 | 说明 |
| --- | --- | --- | ---: | ---: | --- |
| CA 缓存查询 | `AT+QFLST="UFS:http_<16hex>.pem"` | `+QFLST: "<path>",<size>` + `OK`（缺失时 `+CME ERROR: 405`） | 600 ms | — | 长度与 `CaStore` 一致则跳过上传 |
| CA 清理（按需） | `AT+QFDEL="UFS:http_<16hex>.pem"` | `OK` | 600 ms | — | 仅在同名文件长度不符时删除 |
| CA 上传（按需） | `AT+QFUPL="UFS:http_<16hex>.pem",<size>,3,0` | `CONNECT` → 发送 PEM → `+QFUPL: <size>,<xor_hex>` + `OK` | 3500 ms | — | 校验长度与 16 位 XOR，结束后立即归还 `CaStore` 借用 |
| SSL 配置（7 步） | `AT+QSSLCFG="sslversion",3,3`<br>`AT+QSSLCFG="seclevel",3,1`<br>`AT+QSSLCFG="cacert",3,"UFS:http_<16hex>.pem"`<br>`AT+QSSLCFG="ignorelocaltime",3,0`<br>`AT+QSSLCFG="ignorecertitem",3,0`<br>`AT+QSSLCFG="sni",3,1`<br>`AT+QSSLCFG="session_cache",3,0` | `OK` | 600 ms/条 | — | 独占 SSL Context `3`，每次探测强制关闭会话缓存 |
| HTTP 配置（3 步） | `AT+QHTTPCFG="contextid",1`<br>`AT+QHTTPCFG="sslctxid",3`<br>`AT+QHTTPCFG="responseheader",0` | `OK` | 600 ms/条 | — | 复用 `LinkFsm` 已激活 PDP `1`，绑定 SSL `3` |
| 设置 URL | `AT+QHTTPURL=<url_len>,10` | `CONNECT` → 发送 URL 字节 → `OK` | 2000 ms | — | 仅允许 `https://`，`url_len <= 192` |
| 发起 GET | `AT+QHTTPGET=30` | `OK` → 异步 `+QHTTPGET: <err>[,<http_code>[,<content_len>]]` | 1000 ms | 35000 ms | `<err>==0` 表示 TLS 校验与 HTTP 响应成功 |
| 读取体（可选） | `AT+QHTTPREAD=10` | `CONNECT` → 最多保留前 64 B 摘要（其余排空） → `OK` → `+QHTTPREAD: <err>` | 2000 ms | 12000 ms | 首期仅做有界摘要，不缓存大响应体 |
| 异常/中止清理 | `AT+QHTTPSTOP` | `OK` 或 `ERROR`（空闲时允许忽略） | 1000 ms | — | 取消、超时、断链或关机时释放模组 HTTP 状态 |

> **实现核对项**：在 CA4-2 实现与 CA4-4 真机联调时，须以 EC600U 实际固件核验 `AT+QHTTPURL` 的提示符格式（`CONNECT`）及 `+QHTTPGET` 返回的 TLS 失败错误码表。

---

## 2. 诊断结果与错误分类

### 2.1 本地前置错误（不发网络请求）
| 错误标识 | 触发条件 |
| --- | --- |
| `bad_url` | 非 `https://` 前缀、长度越界（> 192 B）或含非法字符（空白、控制字符、`"`、`\`、CR/LF） |
| `not_ready` | 4G 未就绪、PDP 未激活、低电门控关闭或正在关机 |
| `no_ca` | `ca/http` 槽未导入证书（`State::kNone`） |
| `ca_expired` | `ca/http` 槽证书已过可靠时钟有效期（`State::kExpired`） |
| `ca_busy` | `CaStore` 全局事务缓冲正被其他通道占用（重试超时后返回） |
| `ca_mismatch` | `AT+QFUPL` 返回长度或 16 位 XOR 校验不匹配 |
| `busy` | 已有在途 HTTPS 探测 |
| `aborted` | 用户 `http abort`、PDP 掉线或系统关机中止 |

### 2.2 网络与 TLS 诊断输出
- `state`：`idle` / `running` / `ok` / `failed`
- `step`：当前或失败步骤名（`ca_list` / `ca_upload` / `ssl_cfg` / `http_cfg` / `url` / `get` / `read` / `stop`）
- `err`：本地错误码或 EC600U `+QHTTPGET` `<err>` 原始数字（0 表示成功）
- `http_code`：HTTP 状态码（如 `200` / `404`；TLS 或连接失败时为 `0`）
- `content_len`：响应体长度（未知为 `0`）
- `ca_sha256`：本次使用 `ca/http` 证书的 SHA-256 前 16 位十六进制
- `elapsed_ms`：从发起探测到终态的耗时（ms）

---

## 3. CA 证书验证测试矩阵

| 用例编号 | 场景 | 设备 `ca/http` 配置 | 服务端证书 | 预期结果 | 阶段 |
| --- | --- | --- | --- | --- | --- |
| T1 | 正常 HTTPS 验证 | 已导入 CA-A | CA-A 签发、有效、SAN 匹配 | `state=ok, err=0, http_code=200` | 主机 + HIL |
| T2 | 错误根 CA 拒绝 | 已导入 CA-A | CA-B 签发（无关根） | `state=failed, step=get, err!=0, http_code=0` | 主机 + HIL |
| T3 | 未导入 CA 拒绝 | 空（`kNone`） | 任意 | 本地立即拒绝 `no_ca`，不发网络包 | 主机 + HIL |
| T4 | 本地已过期 CA 拦截 | 导入已过期 CA（可靠时钟下） | 任意 | 本地拒绝 `ca_expired` | 主机 + HIL |
| T5 | 服务端叶证书过期 | 已导入 CA-A | CA-A 签发但 `notAfter` 已过期 | `ignorelocaltime=0` 触发握手失败 `err!=0` | HIL |
| T6 | 域名/SAN 不匹配 | 已导入 CA-A | CA-A 签发但 SAN 为其他主机名 | `sni=1` + `ignorecertitem=0` 触发握手失败 | HIL |
| T7 | 换证不复用旧 TLS 会话 | 先跑通 T1 → 删 CA-A 导入 CA-B → 再测原端点 | CA-A 签发 | 因 `session_cache=0` 强制完整握手，必须失败 | HIL |
| T8 | 三目标 CA 隔离 | 改删 `ca/http` 时 `ca/mqtt` 保持在线 | — | MQTT 会话零断链、SSL Context 2 不受影响 | 主机 + HIL |
| T9 | 并发抗干扰 | NTRIP + MQTT 运行中发起 `http probe` | CA-A 签发 | NTRIP 差分流与 MQTT 心跳不中断，探测正常完成 | 主机 + HIL |
| T10 | 中止与断链恢复 | `http probe` 途中执行 `http abort` 或掉 PDP | — | 发出 `AT+QHTTPSTOP`、归还 CA 缓冲、下一次探测正常 | 主机 + HIL |

---

## 4. VPS 测试端点预留约定（待 CA4-4 启用）

> **当前状态：预留未部署**。后续启用时按以下约定搭建独立测试端点，不修改现有 MQTT 或公司平台配置：

- **测试域名 / 端口约定（示例占位）**：
  - `https://<test-host>:<port-ok>/ca-test/ok` — CA-A 签发有效证书，返回 `200 OK`，正文 `RTK-HTTP-CA-OK\n`
  - `https://<test-host>:<port-wrong-ca>/ca-test/ok` — CA-B 签发（用于 T2）
  - `https://<test-host>:<port-expired>/ca-test/ok` — CA-A 签发已过期叶证书（用于 T5）
  - `https://<test-host>:<port-bad-san>/ca-test/ok` — CA-A 签发错误 SAN 证书（用于 T6）
- **自动化脚本预留**：`RTK_main/tools/hil/http_ca_hil.py`（通过串口自动调用 `ca info/del`、导入测试 CA、驱动 `http probe` 并收集 T1–T10 证据与堆/栈水位）。

---

## 5. Nav App 蓝牙报文对接（0x32 v1 与 0x34）

- **证书传输（复用 `0x34`）**：`0x34` 已完整支持 `target = 0x03 (http)` 的分包上传、摘要查询（`INFO`）与删除（`DELETE`），结果码与状态枚举（`0=none / 1=valid / 2=expired / 3=time_unknown`）与 `mqtt` 一致。
- **配置、TLS/CA 开关与状态回报（已接入 `0x32` v1，见 [phone_protocol.md](phone_protocol.md)）**：
  - 在保留 `0x32` 原 42 B（v0）旧版布局的基础上，通过 `QUERY` 首字节 `0x01` 协商 52 B（`ext_ver=1`）扩展帧，新增 `tls_enable`（0/1）、`tls_state`（0..3）、`ca_flags`（bit0=`ca_custom`）、`ca_state`（0..3）、`conn_state`（0..5）、`conn_error`（0..10）、`http_code`（u16 LE）与 `action`（0 保存 / 1 连接测试 / 2 中止）。
  - `HttpProbe` 同步支持三种运行模式：TLS+CA 严格校验证书（`tls=1, useCa=1`，控制台默认）、TLS 不校验证书（`tls=1, useCa=0`，`seclevel=0`）及明文 HTTP（`tls=0`，跳过 SSL 配置），状态经 `http::phoneStatus()` 统一折算回报给 App。
