# WP-FENCE (F1) — 本地围栏存储、判定、报警与蓝牙 0x60/0x61

状态：待实施（2026-12-02，Architect 起草）。分支 `feat/wp-fence`，worktree `RTK_Main-fence`。
上游：ADR-0026（本卡实现其 §1–§6 与 F1 阶段）、ADR-0022（cfg NVS 区）、`docs/protocol/mqtt_fence_protocol.md` v0.2 §4（记录格式）、
需求 `docs/requirements/P2-nextgen-customer.md` REQ-004/005/009/010、2026-11-25 蓝牙载荷 256→1024 批准。
不在本卡：网页围栏页（F3）、MQTT `fence.*`（F4/N3c）、MQTT Wi-Fi 模式运行（F2）、0x62 手动打点、报警档案编辑入口。

## 1. 目标

设备保存最多 10 个多边形围栏（每个 ≤ 40 点），掉电不丢；每个有效定位 ≤ 1 s 判定进/出并驱动报警（`AlarmSource` 与指示器）；
手机 App 经蓝牙 0x60/0x61 列出、读取、写入、删除围栏；所有写入经同一个 `FenceStore`，带写入方标记、设备生成的版本号和有界改动记录，
为 F3（网页）与 F4（MQTT）留好同一套接口。

## 2. 事实（实施前复核）

| 项 | 现状 | 来源 |
|---|---|---|
| 0x60/0x61/0x62 | 占位应答 | `components/link_core/services/PhoneCompatService.cpp:875-894` |
| 0x43 围栏 | `handleFence` 回失败 | `components/link_core/services/AlarmService.cpp:202` |
| 报警结果入口 | `core::AlarmSource::setFence(uint8_t)` 已预留，无调用方（冻结头） | `components/link_core/include/core/AlarmSource.hpp:33` |
| 存储 | cfg NVS = `spiffs` 分区 128 KB；命名空间 `fence` 已预留（冻结头） | ADR-0022、`components/nvs_store/include/NvsStore.h:23` |
| 帧上限 | `kMaxPayload = 256` | `components/device_proto/include/proto/Frame.hpp:21`（冻结） |
| 定位输入 | `app::data::GnssFix { gnss::Fix fix; uint32_t hAccMm; }` | `main/data/GnssFix.hpp` |
| 指示器 | `PatternId` 已有 fence-enter/fence-exit，优先级 6/5 | `main/def/IndicatorDef.hpp`、`main/modules/indicator/IndicatorEngine.cpp` |
| 注意 | `StorageModule::kSaveFence` / `ShutdownMilestone::kSaveFence` 是关机保存的“队列栅栏”，与围栏功能无关，不要复用或改名 | `main/modules/storage/StorageModule.hpp:22` |

旧固件 0x61 记录格式以 `docs/protocol/phone_protocol.md` 与 `mqtt_fence_protocol.md` §4.1 为准；两者不一致时停下报告。

## 3. 决策

- **D1 模块**：新增 `main/modules/fence/`：
  - `FenceStore`（纯 C++，无平台依赖，可主机测试）：槽数组、版本、CRC、改动记录、`put/patch/del/list/get`。
  - `FenceGeo`（纯 C++）：判定，点在多边形内。
  - `FenceModule`（平台胶水）：NVS 读写、命令队列、定位订阅、`AlarmSource`/指示器接入、控制台。
  - 运行在已有任务上（优先 kIo 或 kLink，按定位快照所在任务选择，写明理由），**不新建任务**。

- **D2 写入接口**：
  - `fw::Status submit(const FenceOp &op, FenceResult &out)`：`FenceOp {kind put|patch|del, slot, src, optional ifVer, record/patch 数据}`。
  - 所有写入方（蓝牙服务、控制台、以后的 Web/MQTT）经有界命令队列（容量 4，满时回 `kBusy`）进入 `FenceModule` 串行执行。
  - 不允许写入方直接调用 NVS。

- **D3 版本**：
  - 槽 `ver` 每次成功写入 +1，`set_ver` 每次任一槽变化 +1，均为 u32，由设备生成，持久化。
  - 带 `ifVer` 时不匹配，回 `kVersionConflict`，不改数据并记入改动记录。
  - 本卡的本地写入方（蓝牙、控制台）不带 `ifVer`，总是生效（ADR-0026 §3：本地为准）。

- **D4 持久化**：
  - `fence/s0`…`fence/s9` 存 blob：`[ver u32][src u8][rsv u8×3][crc u32][record 24+16n]`。
  - `fence/meta` 存 blob：`[layout u8][rsv][set_ver u32][档案表]`。
  - 写入顺序：先写槽，后写 `meta`；任一步失败，RAM 快照不变，回错。
  - 启动时：
    - CRC 错或长度错的槽视为空，打 W 并记入改动记录（`src=kBoot`, `reject`）；
    - `set_ver` 取 `max(meta.set_ver, 各槽 ver 之和的保守值)`，写明算法并测试“写槽后、写 meta 前掉电”的情形。
  - 删除即 `nvs_erase_key`。

- **D5 记录校验**（服务端无关，所有写入方共用）：
  - 点数 3–40；
  - 经纬度范围合法，且非 NaN/Inf；
  - 名称 UTF-8 截断规则按 0x61；
  - `fence_type` 和 `warn_type` 在枚举内；
  - 首尾点重复时自动去重；
  - 自交多边形照常存储，但打 W（判定按偶奇规则，结果确定）。

- **D6 判定**：
  - 定位有效时，每个新定位（按时间戳去重）判定所有启用槽。
  - 判定方法：以槽首点为原点做局部 ENU 平面近似，算 double 点在多边形内。
  - 迟滞：连续 2 个定位一致才切换状态，防边界抖动；新定位到达后 ≤ 1 s 出结果。
  - 无定位或无效定位时：`setFence(kStateNoFix)`，不发进出事件。
  - 状态到报警：
    - 在“禁止进入”区内，或离开“必须在内”区 → `kStateAlert`，指示器播放 fence-enter / fence-exit，输出掩码 = 记录 led/beep/motor 位 & 档案；
    - 恢复正常 → `kStateNormal`，停止对应指示器 `Source`。
  - 多个槽同时报警时：取最高的报警，指示器只播放一个。

- **D7 改动记录**：
  - RAM 环形缓冲，16 条，每条 ≤ 16 B：`{t u32, src u8, op u8, slot u8, code u8, ver u32}`。
  - 时间来源按 ADR-0026 §4 选取，记录里带 `ts_src`：
    - `kGnss`：GNSS UTC；
    - `kServer`：MQTT 请求包装的可选 `ts`，本卡只实现 `TimeBase::setServerEpoch(epochMs)` 接口和主机测试，MQTT 在 F4 接入；
    - `kHost`：浏览器同步时间，本卡只实现 `TimeBase::setHostEpoch(epochMs)` 接口和主机测试，WS `time.sync` 在 F3 接入；
    - `kCell`：4G 网络时间，枚举值预留，不实现；
    - `kUptime`：开机毫秒数。
  - 时间基准做成独立的纯 C++ `TimeBase`，供以后其他模块复用。不改接收机时间，也不参与判定。
  - 重启后清空；每槽最后写入方和 `ver` 随槽持久化。

- **D8 蓝牙**：
  - 0x60 列表：返回槽号、名称、启用、点数。
  - 0x61：查询返回整条记录；设置则整槽替换（`src=kBt`），或用空记录删除（以旧协议约定为准）。
  - 0x43 接入 `FenceStore`（读当前报警/槽状态），按 `phone_protocol.md` 字段返回。
  - 0x62 仍保留占位。

- **D9 帧上限 256→1024**：
  - 修改 `Frame.hpp` / `DevProtoFrame.h` 的 `kMaxPayload`；
  - 检查所有按 `kMaxFrame` 分配的缓冲（蓝牙 SPP 收发、demux、回包池），逐个列出新 DRAM 用量；
  - 同步更新 `docs/protocol/phone_protocol.md` 和 `docs/frozen.sha256`（冻结文件变更需在提交说明写明“2026-11-25 用户批准”）；
  - 如果蓝牙模式 min heap 余量低于 40 KB，停下报告，不要擅自缩小其他缓冲。

- **D10 控制台**：
  - `fence list`
  - `fence get <slot>`
  - `fence add <slot> <name> <type> <lat,lon>...`：测试用，`src=kConsole`
  - `fence del <slot>`
  - `fence enable <slot> 0|1`
  - `fence log`
  - `fence status`：当前所在围栏、各槽内外、`AlarmSource` 状态
  - `fence test <lat> <lon>`：只计算、不报警，用于 HIL 在无 RTK 时验证判定。

- **D10a 报警档案**：
  - `FenceStore` 实现 `getProfile()` / `setProfile(src, table, optional ifRev)`：`profile_rev` 持久化在 `meta`，记入改动记录（`op=profile`），冲突规则同 D3。
  - 本卡只接控制台 `fence profile [get|set <type> <led> <beep> <motor>]`。网页（F3）和服务器（F4）直接调用同一接口。App 的蓝牙消息号只在 `phone_protocol.md` 中写“预留”，不实现。
- **D11 能力**：
  - 蓝牙/0x40 的能力位按 `phone_protocol.md` 置位。
  - 为 F3/F4 预留：`FenceModule` 提供只读快照接口（`list()`、`get(slot, page)`、`log()`、`status()`、`profile()`），写入统一经 D2 `submit()`（`FenceOp.kind` 含 `profile`），本卡不接 WS/MQTT。

## 4. 不做

- 不改 `AlarmSource` 冻结头。
- 不改 NVS 分区表。
- 不加网页内容。
- 不改 MQTT。
- 不做 0x62。
- 不做坐标系转换（只用 WGS84 经纬度）。

## 5. 验收

### 主机检查（`tools/main_host_check`，普通 + ASan 全过）

- **FenceStore**：
  - put/patch/del/ver/set_ver；
  - `ifVer` 冲突返回且不改数据；
  - 10 槽满；
  - 41 点拒绝；
  - NaN 拒绝；
  - CRC 损坏的槽在加载后为空；
  - “写槽后、写 meta 前掉电”恢复后 `set_ver` 单调不回退；
  - 改动记录环形覆盖；
  - `profile` 读写与 `ifRev` 冲突；
  - `TimeBase` 来源优先级（GNSS > server > host > uptime，高优先级覆盖低优先级、低优先级不覆盖高优先级）与重启失效。
- **FenceGeo**：
  - 凸、凹、自交多边形；
  - 点在边上或顶点上的行为确定；
  - 跨 180° 经线返回 `kUnsupported` 或给出正确结果，二选一并写明；
  - 小围栏（边长 5 m）在 RTK 精度下的判定正确；
  - 迟滞判定。
- **蓝牙**：0x60/0x61 编解码与旧格式样例逐字节一致（样例取自 `phone_protocol.md` 或旧固件抓包），1024 B 帧的收发。
- **回归**：`docs/frozen.sha256` 校验更新；全部现有主机检查通过。

### 固件

- 固件构建通过；在报告中记录 Flash 增量与剩余比例（目标 Flash 增量 ≤ 20 KB）。

### HIL（Architect 执行）

- 控制台：
  - 建 3 个围栏，重启后仍在；
  - `fence test` 内/外正确；
  - 用实际定位在小围栏边界走入/走出，记录报警延迟 ≤ 1 s 与指示器行为；
  - 无定位时 0x40 为 NoFix。
- 手机 App：经蓝牙列出、读取、写入、删除，与控制台一致，`fence log` 显示 `src=bt`。
- 资源：蓝牙模式 heap free/min、各任务栈 HWM（新增调用路径所在任务余量 ≥ 512 B），对照 N3b 的数值。
- 掉电：写入过程中断电（写槽和写 meta 之间），重启后数据一致。

### 报告

- `docs/reports/WP-FENCE-F1.md`

## 6. 交付后

- **合并**：仅在 HIL 通过后合并 main（记忆规则）。
- **后续任务卡**：
  - F2：MQTT 在 Wi-Fi 模式运行 + 网页 MQTT 状态；
  - F3：WV2-FENCE，先做网页精简（terser + zopfli，约 −4.7 KB），再做网页围栏页、档案编辑、`time.sync` 和 WS 扩展；需 ws-protocol 签字；
  - F4：N3c，MQTT `fence.*`、`alarm.profile.get/set` 与协议草案定稿。

## 7. 实施前核验后的裁决（2026-12-02，Architect）

依据 `docs/reports/WP-FENCE-F1.md` 的 BLOCKED 结论：

- **R1 蓝牙线格式以旧固件为准**：`P2_V3.1_IDF/main/user_src/user_bt_message.c` 和 `P2本地电子围栏专用协议指令-20260707.docx` 是现有 App 实际使用的格式，作为唯一依据。
  - **0x60**：区块数 + 每区 16 B 名称（旧格式）。槽号、启用、点数不放进 0x60，D8 的相应内容作废。
  - **0x61 查询**：用 16 B 名称寻址，应答逐字节复现旧固件：字节 21 为 `vertex_count − 1`，载荷包含闭合点，即 `24 + 16 × vertex_count` B。
  - **0x61 设置**：导入或整槽替换。按名称匹配已有槽，没有则占用空槽，满了回失败。闭合点去重后存储。
  - **0x62**：只实现 `Set_Code=5`（按名称删除），其余 Set_Code 保留占位。
  - **0x43 / 0x40**：围栏能力位不在本卡做，0x43 保持原状。D8 中 0x43 的部分和 D11 作废。
  - 从旧固件源码推出字节样例，写进主机测试和 `docs/protocol/phone_protocol.md` 的新小节，至少包括 0x60 应答、0x61 查询应答（3 点）、0x61 设置、0x62 删除。
  - MQTT 协议 §4.1 和旧格式的差异由 F4 对齐，本卡只在报告中记录。内部存储格式（去重后的点）与线格式分开。
- **R2 RAM**：BT 模式 min heap ≥ 40,960 B 是硬门槛。
  - 围栏点不常驻 RAM。RAM 中每槽只存元数据和包围盒（经纬度 min/max，int32 1e-7°）以及 ver/src。判定时先用包围盒过滤，命中后才从 NVS 读出该槽的点，放进一个共享暂存缓冲（≤ 1 条记录，静态分配）。
  - 每秒最多读 10 次 NVS，记录实际耗时。
  - 坐标用 int32 1e-7°，判定时转成相对首点的米制 double，在栈上逐点计算。
  - 帧上限：`Frame.hpp`/`DevProtoFrame.h` 的 `kMaxPayload` 改为 1024，按 D9 处理，冻结文件写明批准。只有 Nav 会话的解析器和应答缓冲按 1024 分配；ALARM 会话和其他固定数组如果能用模板或参数保持 256，就保持 256。按 `kMaxPayload` 定长的栈数组逐个检查，改为按需大小，或移到静态缓冲。
  - 报告列出每项实际链接增量（`idf.py size` 前后对比 `.bss`/`.data`）。静态估算的 BT 最低堆必须 ≥ 40,960 B 加 1 KB 余量；做不到时停下报告，不要自行缩小其他模块。
- **R3 冻结校验**：main 的 `aaab640` 已修正 FLASH1 遗留的两个冻结校验不一致，变基后应全部 OK。

## 8. 第二轮裁决（2026-12-02，Architect）

本节中的冻结文件改动都属于 2026-11-25 用户批准的“蓝牙帧上限 256→1024”及其直接后果，均已授权。实施时同步更新 `docs/frozen.sha256`，并在提交说明中写明。

- **R4 帧测试**：冻结测试 `test/host/TestProtoFrameC.c`、`test/host/TestFrame.cpp` 中“257 B 被拒”的断言改为“`kMaxPayload + 1`（1025 B）被拒”，其他断言不变。
- **R5 分层**：
  - **解析器**：`FrameParser` 改为按容量参数化（模板参数，或构造时注入外部缓冲）。`LinkService` 中 Nav 会话用 1024，ALARM 会话保持 256。修改 `LinkService.hpp`、`Frame.hpp` 等冻结链路头已获授权，但只限于实现这一分层所需的改动。
  - **应答**：普通 `Reply` 保持 `kMaxFrame` = 256 + 头的旧尺寸，不扩大。0x61 查询的长应答复用已有的 Nav 0x0A 长应答缓冲和按长度预留接口；有并发冲突时，两者串行使用同一缓冲，并写明理由。
  - **预算**：目标增量约 +768 B 加围栏元数据。实际链接增量必须在 1,628 B 总预算内；超出则停下报告。
- **R6 冲突结果**：不改冻结的 `fw::Status`。`submit()` 返回 `fw::Status::kOk` 表示命令已执行，冲突等结果放在 `FenceResult.code`（`kOk`/`kVersionConflict`/`kInvalid`/`kFull`/`kNotFound`/`kBusy`，枚举在 fence 模块内定义）。队列满时 `submit()` 直接返回现有的忙状态值。
- **R7 G7b**：基线 G7b 失败是已有问题（疑由 FLASH1 -Os 引入），由 Architect 在 main 单独处理。本卡只要求不新增白名单外符号：对比基线与实现的 G7b 输出差异，写进报告。

以上裁决之后，只有**预算超出**或**发现会破坏现有 App 的情况**才停下；其他问题自行选择最小改动方案，并在报告中写明。
