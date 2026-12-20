# Wi-Fi 维护终端 WebSocket 协议 v1（`/ws/console`）

依据：[ADR-0031](../adr/ADR-0031-wifi-maint-console.md)。固件侧（`main/modules/web/WebConsole*`、`components/cli`）与上位机侧（`DeviceTool/core/rtkconsole`、`cmd/rtkcon`）共用本文；任何线路字段变更须同步两端与主机测试。

## 1. 传输与会话约束

- **端点**：`ws://192.168.10.12/ws/console`（仅 Wi-Fi SoftAP 模式可用）。
- **鉴权方式**：**不要求 `WebAuth` 的 `rtk_sid` Cookie**；握手升级后进入 `UNAUTHENTICATED` 状态，必须通过本协议第 3 节的 **ECDSA P-256 挑战-应答**认证。
- **Host 校验**：开启强制门户时，仅接受规范 Host `192.168.10.12` 或 `192.168.10.12:80`。
- **帧类型**：全通道一律使用 **WebSocket Binary 帧（opcode = 0x02）**，禁止分片帧（`final=true`）；收到 Text 帧或分片帧时设备以 Close 码 `1003` 关闭。
- **单帧长度上限**：
  - 上行帧 ≤ `512 B`（超长以 Close 码 `1009` 关闭）；
  - 下行帧 ≤ `1024 B`（与 `/ws` 共用同级帧尺寸预算）。
- **并发上限**：同时仅允许 **1 个** `/ws/console` 客户端。已有连接存活时，新连接升级后立即收到 `B` 帧（`reason=1 BUSY`）并由设备关闭（Close 码 `4409`）。
- **整数编码**：全部多字节整数采用 **小端序（Little-Endian）**。

## 2. 帧格式总览

所有 Binary 帧以 **1 字节类型标签（ASCII 大写字母）** 开头，紧跟定长/变长二进制载荷：

### 2.1 客户端 → 设备（上行）

| 类型字节 | 名称 | 载荷格式 | 状态要求 | 说明 |
| :---: | --- | --- | --- | --- |
| `'A'` (`0x41`) | Auth Response | `mode(u8: 0=在线挑战, 1=离线挑战)` + `sig[64]`（大端 `r[32] \|\| s[32]`） | 未认证 | 提交对在线或离线挑战的 ECDSA P-256 原始签名 |
| `'R'` (`0x52`) | Request Offline Challenge | 空（0 B） | 未认证 | 申请 300 s 有效的离线挑战（用于远程人工协助）；设备返回 `'N'`（`flags.bit1=1`）后主动关闭本次连接，释放唯一槽位 |
| `'C'` (`0x43`) | Command | `seq(u16 LE)` + `cmdline(UTF-8/ASCII, 1..255 B, 不含末尾 \r\n)` | 已认证 | 执行一条 CLI 命令 |
| `'S'` (`0x53`) | Stream Control | `flags(u8)`：`bit0` = 启用 `L` 异步日志流（1 开 / 0 关）；其余位须为 0 | 已认证 | 动态开关异步日志推流 |
| `'H'` (`0x48`) | Heartbeat | 空（0 B） | 任意 | 保活心跳（建议每 15 s 发送一次） |

### 2.2 设备 → 客户端（下行）

| 类型字节 | 名称 | 载荷格式 | 说明 |
| :---: | --- | --- | --- |
| `'N'` (`0x4E`) | Nonce / Challenge | `proto_ver(u8=1)` + `flags(u8: bit0=pubkey_ready, bit1=offline_mode)` + `ttl_s(u16 LE)` + `sn_len(u8)` + `sn[sn_len]` + `challenge[32]` | 连接建立后主动下发在线挑战（`ttl_s=15`），或响应 `'R'` 下发离线挑战（`ttl_s=300`）；`pubkey_ready=0` 时设备随后关闭连接（Close `4403`）。未认证前不下发 `profile` 与 `pubkey_fp` |
| `'K'` (`0x4B`) | Auth Result | `status(u8)` + `retry_after_s(u16 LE)` + `[status==0 时附带: profile(u8: 0=dev,1=prod) + pubkey_fp[8]]` | `0=OK`；`1=BAD_SIG`；`2=EXPIRED`；`3=THROTTLED`（此时 `retry_after_s` 为冷却秒数）；`4=DISABLED` |
| `'O'` (`0x4F`) | Command Output | `raw_bytes[1..1023]` | 当前执行中的 WS 命令输出流（含 `OK\n` / `ERR ...\n` 回执） |
| `'L'` (`0x4C`) | Async Log | `raw_bytes[1..1023]` | 后台异步日志流（`FW_LOG*` / `ESP_LOG`），仅在已认证且 `L` 订阅开启时发送 |
| `'E'` (`0x45`) | Command End | `seq(u16 LE)` + `rc(i32 LE)` + `flags(u8: bit0=o_truncated)` | 对应 `seq` 命令执行结束且 `O` 缓冲已排空；`rc=0` 成功，非 0 失败；`o_truncated=1` 表示本次命令输出曾因背压发生截断 |
| `'D'` (`0x44`) | Dropped Stats | `o_dropped(u32 LE)` + `l_dropped(u32 LE)` | 自连接建立以来 `O`/`L` 通道因背压丢弃的累计字节数（有新增丢弃时周期汇报，最多 1 Hz；独立于 `E` 发送顺序） |
| `'B'` (`0x42`) | Busy / Reject | `reason(u8)` + `seq(u16 LE)` | `1=SESSION_BUSY`（已有客户端在线）、`2=CMD_INFLIGHT`（上一条命令未结束）、`3=BAD_FRAME`、`4=UNAUTH`、`5=OTA_PAUSED`（仅告知日志暂停，不断链） |

## 3. 认证状态机与签名规范

### 3.1 摘要计算（双方必须逐字节一致）

```text
domain   = "RTK-MAINT-WS-V1"          // 15 字节 ASCII，无 NUL
sn_bytes = UTF-8 / ASCII 设备 SN       // 来自 N 帧的 sn[sn_len]
msg      = domain || uint8(sn_len) || sn_bytes || challenge[32]
digest   = SHA-256(msg)                // 32 字节
```

- 签名算法：**ECDSA over NIST P-256（secp256r1）**，对 `digest` 签名；
- **规范校验（Canonical 约束）**：
  - 编码格式：64 字节固定长度大端原始格式 `r[32] || s[32]`（不使用 ASN.1 DER）；
  - 固件与客户端共同强制 `1 <= r < n`、`1 <= s < n`（拒绝零值、越界值及非曲线公钥点）；
  - 客户端生成签名时统一规范化为 **low-S**（`s <= n/2`），固件验签同样校验 low-S，消除签名延展性歧义；
- 公钥指纹 `pubkey_fp[8]`：`SHA-256(0x04 || X[32] || Y[32])[0..8]`，在认证通过后的 `'K'` 帧中返回。

### 3.2 超时、重放与限速

- **在线模式**：连接建立后若 **15 s** 内未收到有效 `'A'`（`mode=0`）或 `'R'` 帧，设备发 `'K'`（`status=2 EXPIRED`）并关闭连接（Close `4401`），防止未认证连接长期占用唯一槽位；
- **离线模式**：设备仅维护 **1 个**离线挑战槽（有效期 **300 s**）；收到 `'R'` 帧覆盖刷新该槽并下发 `'N'`（`offline_mode=1, ttl_s=300`）后立即关闭连接（Close `1000`），不占用 WS 槽位；
- **防重放**：在线挑战与离线挑战均仅可校验 **1 次**（无论成败立即作废；认证失败后断开需重新发起挑战）；
- **全局限速**：连续验签失败 **5 次** 进入 **30 s** 冷却期；冷却期内连入发送 `'K'`（`status=3 THROTTLED`, `retry_after_s>0`）并关闭连接（Close `4429`）；任一次成功验签清零失败计数。

### 3.3 离线签名流程（远程协助忘密码场景）

1. 现场客户端连入 `/ws/console` 发送 `'R'` 申请离线挑战，收到 `'N'`（`ttl_s=300`）后自动断开释放槽位，并打印 `SN` 与 64 字符 `challenge` 十六进制串；
2. 现场人员在 5 分钟内将该二元组发给持有管理员私钥的工程师；
3. 工程师在本地执行 `rtkcon sign --sn <SN> --challenge <hex> --key <admin.pem>`，得到 128 字符 low-S 签名 hex；
4. 现场客户端重连 `/ws/console`，忽略新连接自带的在线 `'N'` 帧，直接发送 `'A'`（`mode=1` + `sig[64]`），验签通过后即可执行 `factory web-reset` 重置 Web 密码或采集诊断日志。

## 4. 命令执行与输出分流语义

1. **严格单在途与 `seq` 规则**：同一时刻只允许 1 条 WS 命令在途；`seq(u16)` 按精确等值匹配（允许自然回绕，无窗口比较歧义）；上一条未发出 `'E'` 帧前再发 `'C'` 帧，设备回 `'B'`（`reason=2 CMD_INFLIGHT`）并忽略新命令。若在命令执行期间客户端断开连接，`ws_cli` 等待当前 handler 自然返回并释放命令互斥锁，残留 `O` 字节直接丢弃。
2. **与串口并发**：若 UART0 REPL 正在执行命令，WS 命令在内部互斥锁上排队等待其结束后依次执行，二者互不破坏 `ReplyState` 与单次执行权限上下文。
3. **输出归属判定与严格 `O... → E` 屏障**：
   - `ws_cli` 任务在执行 `C` 命令期间通过 `cli::outWrite` / `cli::outPrintf` 输出的字节（含 stdout 与超长格式化回落路径）归入 **`O` 通道**；
   - 其他任务（包括 `FW_LOG*` / `ESP_LOG` 与后台模块日志）输出的字节归入 **`L` 通道**；
   - `httpd` 排空时严格优先发送 `O` 通道，且**仅在 `O` 环形缓冲彻底读空后**才下发 `'E'` 帧（若本次命令期间 `O` 发生过满丢弃，则置 `'E'` 帧 `flags.bit0 = o_truncated = 1`），随后才解除单在途锁；
   - `'D'` 帧按 1 Hz 独立汇报累计丢弃字节数，不与 `'E'` 绑定先后顺序。
4. **背压与丢弃**：
   - 任一通道环形缓冲满时直接丢弃新写入字节并递增 `o_dropped` / `l_dropped`，**绝不阻塞业务任务或串口输出**；
   - 客户端收到 `'D'` 帧后应在终端醒目提示丢弃字节数。
5. **自定义 WebSocket Close 码**：
   - `4401`：认证超时或验签失败；
   - `4403`：固件未配置管理员公钥（维护通道不可用）；
   - `4409`：已有维护会话在线；
   - `4429`：认证失败次数过多，处于限速冷却期；
   - `1001`：设备即将重启、退出 Wi-Fi 模式或进入关机静默。

## 5. 关键联动时序

- **Web 密码重置（`factory web-reset`）**：
  - 认证通过后发送 `C("factory web-reset")` → `ws_cli` 经 `httpd_queue_work()` 投递至 `httpd` 线程并阻塞等待回执（超时 2 s）→ `httpd` 线程独占执行 NVS `auth/web` 擦除（失败则保持原凭据不动）、恢复默认密码并吊销所有现有 `rtk_sid` 会话 → 回执成功后 `ws_cli` 返回 `O("Web password reset to default\nOK\n")` + `E(seq, 0, 0)`；
  - 不会断开当前 `/ws/console` 连接。
- **Web OTA 期间**：OTA 启动时设备暂停 `L` 推流并可发送 `B(reason=5)` 提示；OTA 失败恢复 `L` 推流；OTA 成功触发重启前按 `1001` 优雅关闭。
- **空闲超时**：设备 45 s 未收到任何上行帧（`H`/`C`/`S`）且**当前无在途命令（`cmdInflight == false`）**时，以 Close `1000` 关闭连接释放槽位；长耗时命令执行期间不触发空闲断链。
