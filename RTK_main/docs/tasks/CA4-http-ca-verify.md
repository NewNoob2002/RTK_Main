# 任务卡 CA4 — 4G HTTP(S) CA 证书验证与测试框架（初步规划）

状态：**已批准**（2026-12-09，分支 `feat/http-ca-verify`，基于 `main` `c959f80`，与 `feat/mqtt-v11-std` 独立解耦）
前置基础：[CA1 证书存储核心](CA1-fw-core.md)、[CA2 WebUI 证书管理](CA2-webui.md)、[CA3 MQTT 远程轮换](CA3-mqtt-ca-rotation.md)、[ADR-0021 EC600U 网络层](../adr/ADR-0021-cellular-ec600u.md)。
配套协议与测试矩阵：[HTTP(S) CA 验证接口与测试矩阵](../protocol/http_ca_verify.md)。

---

## 1. 目标与范围

当前固件已在 `CaStore`、WebUI（`/ca?target=http`）、蓝牙（`0x34`）、MQTT（`cfg.ca.*`）与控制台（`ca info/del http`）完整支持 `mqtt`、`ntrip`、`http` 三类 CA 证书的持久化管理，其中 `ca/mqtt` 已接通 EC600U TLS 会话与实机验证，但 `ca/http` 尚未对接 4G HTTPS 协议栈进行端到端证书链验证。

### 本期目标
1. 打通 `CaStore` 对 `ca/http` 槽的按需 PEM 借用与版本追踪，与 `ca/mqtt` 共享既有第 3 档单一事务暂存区，零新增常驻堆。
2. 基于 EC600U 原生 `AT+QHTTP*` + 独立 SSL 上下文 `3`，实现可复用的纯逻辑 4G HTTPS 初步探测客户端（`HttpProbe`），严格校验服务端证书链、有效期、CN/SAN 与 SNI，并强制禁用 SSL 会话缓存；设计保持与上层载荷格式解耦，为后续自定义协议传输（JSON 或其他格式）及 OTA 等场景提供基础。
3. 提供控制台诊断命令（`http probe` / `http status` / `http abort`）与主机仿真单测（常规 + ASan/UBSan），并预留 Nav App 蓝牙报文接口（对照 MQTT 的 `0x33`/`0x34` 架构，待与软件同事对齐帧格式后接入）。
4. 预留 VPS 多证书 HTTPS 测试端点与真机 HIL 验收规范，**本期暂不部署 VPS**，待固件子卡全部合入后再按预留规范实施联调。

### 明确非目标
- 本期仅做轻量级 HTTPS `GET` 证书链探测与有界响应摘要，不实现具体业务载荷协议（JSON 业务交互、OTA 写 Flash 分区等另立卡复用）。
- 本期不涉及 NTRIP over TLS（`ca/ntrip` 另立卡）。
- 严格不修改 [frozen.sha256](../frozen.sha256) 中的任何冻结文件，不放宽 [NetBlock.hpp:28](../../main/app/NetBlock.hpp) 静态内存预算，不触碰公司服务器 `47.116.180.163`。

---

## 2. 总体架构与关键约束

### 2.1 EC600U 硬件与上下文隔离

| 资源 | 既有占用 | CA4 HTTP(S) 分配 | 隔离原则 |
| --- | --- | --- | --- |
| PDP Context | `1`（NTRIP / MQTT 共用） | `1`（复用 `LinkFsm` 已激活 PDP） | 依赖 `LinkFsm::configReady()`，不独立激活/去激活 PDP |
| Socket / Client ID | NTRIP `QIOPEN` 0/1；MQTT `client_idx=2` | EC600U 独立 HTTP 服务（`AT+QHTTP*`） | 与 TCP/MQTT 客户端编号无冲突 |
| SSL Context ID | MQTT `sslctxid=2` | **`sslctxid=3`** | 独立配置，不污染 MQTT 证书绑定 |
| UFS 证书缓存路径 | `UFS:n3a_<16hex>.pem` / `UFS:n3a_trial.pem` | **`UFS:http_<16hex>.pem`** | 按 SHA-256 前 16 位十六进制命名，换证自动失效重传 |

### 2.2 强制 TLS 校验策略（继承 CA3 HIL 实机经验）

每次 HTTPS 探测建链前显式下发全部 7 条 `AT+QSSLCFG`（SSL Context `3`）：
1. `sslversion=3`（TLS 1.2）
2. `seclevel=1`（必须验证服务端证书）
3. `cacert="UFS:http_<16hex>.pem"`
4. `ignorelocaltime=0`（严格校验有效期）
5. `ignorecertitem=0`（严格校验证书项与主机名/SAN）
6. `sni=1`（启用 SNI，适配反代与多域名证书）
7. **`session_cache=0`**（禁用 SSL 会话缓存，确保换证与反例测试均执行完整握手，避免 CA3 HIL 曾发现的旧会话复用绕过校验问题）

### 2.3 `CaStore` 扩展设计
- 现有 `CaStore` 仅对 `Target::kMqtt` 暴露 `mqttCa()` / `acquireMqttPem()` / `releaseMqttPem()`（[CaStore.hpp](../../main/modules/ca/CaStore.hpp)）。
- 扩展方案：
  - 将修订号追踪推广为按目标数组 `s_revisions[kTargets.size()]`（MQTT/NTRIP/HTTP 独立递增，每次 `publish(target, ...)` 递增对应目标修订号）。
  - 新增 `caSlot(Target)`（返回 `hash / revision / size / state`，兼容保留 `mqttCa()` 包装）、`acquirePem(Target, Owner, uint32_t revision, std::span<const uint8_t> &pem)` 与 `releasePem(Owner)`。
  - 在 `ca::Owner` 中新增 `kHttpProbe`（区分 Web 上传用的 `Owner::kHttp`），与 `Owner::kMqtt` / `kPhone` / `kRemote` 共享同一把全局事务锁；若 `acquirePem` 返回 `Result::kBusy`，`HttpProbe` 在 `kNet` 侧短暂退避重试，**绝不在 `kNet` 上阻塞等待**。
  - 保持现有第 3 档堆白名单（仅 `CaStore.cpp` 内部单次 ≤ 4137 B 暂存，上传完成或取消后立即可释放），零新增白名单文件。

### 2.4 `AtEngine` 最小适配
- EC600U 的 `AT+QHTTPURL=<len>,<timeout>` 与 `AT+QFUPL=` 相同，使用整行 `CONNECT` 作为提示符后再发送定长载荷（URL 字节）。
- 需在 [AtEngine.cpp](../../components/cellular/src/AtEngine.cpp) 中将 `CONNECT` 提示符识别与 `payload` 上限规则同步支持 `AT+QHTTPURL=`（URL 上限 ≤ 256 B，小于既有 `kMaxPayload=512 B`），并保证 `AT+QHTTP*` 终结后不会误吞同批 UART 字节中的异步结果 URC（`+QHTTPGET:` / `+QHTTPREAD:`）。

### 2.5 `HttpProbe` 纯逻辑状态机与调度优先级
- **分层**：纯 C++20 逻辑放 `main/modules/net/HttpProbe.{hpp,cpp}`（无 IDF/FreeRTOS 头），由 `NetModule` 在 `kNet` 单线程调度。
- **调度优先级**：`LinkFsm`（注网/健康检查） > `NtripClient`（实时差分流） > `MqttClient`（业务控制） > `HttpProbe`（按需探测，仅在 `AtEngine` 空闲且无紧急 MQTT/NTRIP 命令时推进）。
- **状态流转**：
  ```
  kIdle → kCaList → [kCaDelete] → kCaUpload(QFUPL) → kTlsCfg(7步)
       → kHttpCfg(contextid/sslctxid/responseheader)
       → kUrl(QHTTPURL + CONNECT) → kGet(QHTTPGET + URC)
       → [kRead(QHTTPREAD, 可选有界读体)] → kDone / kError
       → (取消/超时/掉线/关机) → kStop(QHTTPSTOP) → kIdle
  ```
- **静态 RAM 预算**：`HttpProbe` 嵌入 `NetModule::Runtime`（即 `NetBlock`），必须严格满足 [NetBlock.hpp:28](../../main/app/NetBlock.hpp)（`sizeof(NetBlock) + sizeof(FenceModule) <= 13,376 B`）。设计目标为 `sizeof(HttpProbe) <= 320 B`（URL 上限 192 B，响应预览/摘要 ≤ 64 B 或借用 `NetModule` 已有空闲临时区）。

---

## 3. 控制台与 Nav App 预留接口

### 3.1 控制台接口（本期落地）

| 命令 | 档位 | 功能 |
| --- | --- | --- |
| `http probe <https://url>` | DEV | 检查 `ca/http` 可用性后发起一次单次 HTTPS GET 证书验证；拒绝非 `https://`、超长或含控制/引号字符的 URL |
| `http status` | 全部档位 | 输出当前状态（`idle/running/ok/failed`）、目标 URL（脱敏查询串）、CA 状态与 SHA-256 前缀、HTTP 状态码、EC600U 错误码、失败步骤、握手与总耗时（ms） |
| `http abort` | DEV | 取消在途探测并触发 `AT+QHTTPSTOP` 清理 |

### 3.2 Nav App 蓝牙报文预留（待与软件同事对齐后实施）
- **证书管理（已就绪）**：蓝牙 `0x34` 已经支持 `target=http` 的 CA 分包上传、摘要查询（`INFO`）与删除（`DELETE`），无需修改即可供 App 使用。
- **HTTP 配置/探测与状态回报（预留，对照 MQTT `0x33`）**：
  - 固件侧在 DataCenter 暴露只读状态快照 `HttpProbeStatus`（含 `state / step / err / httpCode / caState / elapsedMs`）与 `NetVerb` 触发/中止命令，使后续接入蓝牙 `0x33` 扩展或独立 HTTP 报文（含既有 `0x32` 占位）时只需新增协议编解码胶水，无需改动 `HttpProbe` 与 `NetModule` 核心状态机。
  - 具体报文号、字段字节序与错误码映射表待与软件同事协商确定后，另立对接子卡实施。

---

## 4. VPS 测试环境（预留，暂不部署）

> 本节仅定义对接契约，**暂不对任何 VPS 进行部署或配置变更**；严格不修改公司服务器 `47.116.180.163`。

后续立项部署测试 VPS（优先独立端口或香港测试机 `34.150.68.236` 旁路 Caddy/Nginx 容器）时，需提供 4 组 HTTPS 测试端点以覆盖完整证书验证矩阵：
1. **正常链（CA-A 签发）**：有效期内、SAN 匹配域名/IP，返回 `200 OK` 与固定校验体（验证正向通过）。
2. **错误根（CA-B 签发）**：设备仅导入 CA-A，预期 TLS 握手拒绝（非 0 错误码）。
3. **过期证书（CA-A 签发，已过期）**：设备通过 GNSS/服务器获得可靠时间后，验证 `ignorelocaltime=0` 拦截；同时验证 `CaStore` 对过期根 CA 的本地拦截。
4. **主机名/SAN 不匹配（CA-A 签发，SAN 为无关域名）**：验证 `sni=1` + `ignorecertitem=0` 拦截。

---

## 5. 任务拆卡、子分支与子 Agent 分配（已批准执行）

基于 `feat/http-ca-verify` 按依赖顺序拆分子分支（隔离 worktree）与子 Agent 落地，每张卡独立初审并跑通对应门禁：

| 任务卡 | 子分支 / Worktree | 负责范围 | 依赖 | 状态 |
| --- | --- | --- | --- | --- |
| **CA4-1** | `feat/http-ca-store` | `CaStore` 按目标泛化修订号与 `acquirePem/releasePem`（`Owner::kHttpProbe`），`ca_check` 补齐三目标隔离、并发互斥与版本冲突单测 | 无 | 并行启动 |
| **CA4-2** | `feat/http-ca-client` | `AtEngine` 支持 `AT+QHTTPURL=` `CONNECT` 提示符；实现纯逻辑 `HttpProbe` 状态机、URC 解析与错误码映射；`test/cellular/TestHttpProbe.cpp` + ASan/UBSan 全路径测试 | 无 | 并行启动 |
| **CA4-3** | `feat/http-ca-net-cli` | `NetModule` 集成 `HttpProbe`（`kNet` 调度、CA 绑定/退避、关机与断链清理、`NetBlock` RAM 核对）、DataCenter `HttpProbeStatus` 快照（供控制台与后续蓝牙报文复用）、`http probe/status/abort` 控制台命令、`main_host_check` 集成测试与 ESP-IDF 全门禁验收 | CA4-1 + CA4-2 | 待 CA4-1/2 合入 |
| **CA4-4（预留）** | `feat/http-ca-vps-hil` | 测试 VPS 多证书 HTTPS 端点部署、自动化 HIL 脚本 `tools/hil/http_ca_hil.py` 与 P2 真机实测报告 | CA4-3 + 用户批准部署 | 预留暂缓 |
| **CA4-5（预留）** | `feat/http-ca-nav` | 与软件同事对齐 Nav App 蓝牙报文布局（对照 `0x33`/`0x34`）并补齐蓝牙配置/探测/状态回报 | 协议对齐后启动 | 预留暂缓 |

---

## 6. 验收标准

1. **主机测试（常规 + ASan/UBSan）**：`ca_check`、`test_at_engine`、`test_http_probe`、`net_logic_check`、`main_host_check` 100% 通过，覆盖 CA 未导入/过期/忙碌/换证、UFS 缓存命中与上传校验、URL 非法输入、TLS 握手失败、`+QHTTPGET` 超时/非 200、取消/断链/关机清理与并发 NTRIP/MQTT 干扰。
2. **代码与资源门禁**：`idf.py build`（主构建 + `CONFIG_RTK_TRACE_ENABLE=n`）0 警告、`NetBlock.hpp:28` 静态 RAM 预算通过、`g7b_check.py` 0 新增堆白名单、`doc_check.py --base HEAD` 0 不合格、`clang-format` 与 `frozen.sha256` 全绿。
3. **真机 HIL（归属预留卡 CA4-4）**：完成正例、错误根、过期证书、SAN 不匹配、换证无会话复用（`session_cache=0`）、并发 NTRIP/MQTT 稳定运行与堆/栈高水位实测。

---

## 7. 已确认决策记录（2026-12-09）

1. **触发入口**：首期实现控制台 `http probe/status/abort`；同时在架构与 DataCenter 快照上预留 Nav App 蓝牙报文对接能力（对照 MQTT 的 `0x33`/`0x34`），待与软件同事对齐协议后补齐。
2. **能力定位**：HTTPS 可用于自定义协议（JSON 或其他格式）及通用传输，不仅限 OTA；本期先以轻量级 `HttpProbe`（RAM ≤ 320 B）完成 CA 证书链探测与验证，与业务载荷解耦。
3. **分支基线**：`feat/http-ca-verify` 基于 `main` 独立开发，与 `feat/mqtt-v11-std` 解耦。
