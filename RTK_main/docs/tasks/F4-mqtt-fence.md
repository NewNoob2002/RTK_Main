# F4 — 设备端 MQTT 电子围栏协议 v1.0（含 1,500 B 流式下行与完整报警档案）

状态：**已批准待实施**（2026-12-03，Architect 起草）。分支 `feat/f4-mqtt-fence`，worktree `../RTK_Main-f4`。
上游：
- [mqtt_fence_protocol.md](../protocol/mqtt_fence_protocol.md) v1.0（已冻结 S0，含 `docs/protocol/mqtt/schema/*.json` 与 `docs/protocol/mqtt/vectors/*.json`）
- [WP-FENCE-SRV.md](WP-FENCE-SRV.md)
- [ADR-0026](../adr/ADR-0026-fence-store-multi-writer.md)、[ADR-0021](../adr/ADR-0021-cellular-4g-ntrip-mqtt.md)
- [JSON1 实施报告](../reports/JSON1-zero-alloc-json.md)（已合入 `a1b9133`）
- [AGENTS.md](../../AGENTS.md)、[CODING-STYLE.md](../CODING-STYLE.md)

下游：S2 真机 ↔ VPS 测试服务器联调 HIL；F3b 网页围栏页与报警档案编辑（共用本卡升级后的 `FenceStore` 档案模型）。

---

## 1. 目标

在设备固件上完整落地 S0 v1.0 MQTT 围栏与报警档案协议：
1. **1,500 B 下行接收**：在 `cellular::AtEngine` 增加零额外缓冲的流式长行分片回调，使 `MqttClient` 能流式解码 `AT+QMTRECV` 的 HEX 载荷（绕开 `AtEngine::kLineBytes = 512` 限制），支持 `max_down_bytes = 1500`（`max_up_bytes = 1024`）。
2. **`FenceStore` / `FenceModule` v1 升级**：
   - 完整 S0 §4.4 报警档案模型（每类型 `mode` / `sound` / `blink_ms` / `motor` + NVS `meta` layout v2 无缝迁移自 v1）及 `IndicatorEngine` 联动；
   - 名称唯一性校验（`33 DUPLICATE_NAME`）、版本上限保护（`34 REVISION_EXHAUSTED`）、加载时多尾随闭合点规范化迁移；
   - 掉电原子的整套批量替换事务持久化（支持 `fence.sync.begin`/`put(txn)`/`commit`/`abort`，断电恢复只能呈现整套旧或整套新）；
   - 向 `kNet` 暴露有界事件通知（`fence.changed`、`fence.alarm`，含离线上线合并通知）与 `TimeBase::setServerEpoch()` 接入。
3. **MQTT 协议与客户端 v1.0**：
   - 完整实现 S0 §5 全部 12 个操作：`dev.caps`（v1 含 `fw`/`proto`/`ops`/`limits`）、`dev.status`（含 `set_ver`/`profile_rev`）、`fence.list`、`fence.get`（含 §6.1 分页）、`fence.put`（直接写 + 事务暂存）、`fence.patch`、`fence.del`、`fence.sync.begin`/`commit`/`abort`、`alarm.profile.get`/`set`；
   - 完整实现 S0 §3 幂等缓存（最近 8 个终态 ID，含在途去重）、结果码（0–10、32–35）、冲突附带版本、`ts` 服务器校时（S0 §8）；
   - 完整实现 S0 §7 事件（`fence.changed`、`fence.alarm`、`dev.boot`、`net`）与兼容遥测补充 `fence_set_ver`、`profile_rev`（保留既有 N3b 旧版 `warning` 下行行为不变）。
4. **主机与向量全覆盖**：用冻结的 `docs/protocol/mqtt/vectors/*.json` 全部正反例驱动主机测试（普通 + ASan/UBSan），并过全部构建与静态门禁。

---

## 2. 授权与边界

- **显式授权修改的冻结头文件（仅限最小必要扩展）**：
  - `components/cellular/include/cellular/AtEngine.hpp`：仅允许为 `AtCommand` 增加流式长行回调字段（如 `AtLineChunkFn onLineChunk`）及必要的内部状态字段，**不得破坏任何既有 API、签名、常量（`kLineBytes = 512` 保持不变）或现有主机测试**。
  - **不得修改** `docs/frozen.sha256`、`AGENTS.md`、`docs/protocol/**`、`test/host/**`、`reference/**`、`components/web_proto/include/**`、`components/link_core/include/**` 等其他冻结文件（`AtEngine.hpp` 的冻结哈希由 Architect 验收合并时重算，实施方在报告中明确列出其变更与原因）。
- **不得修改前端/WebUI 文件**（`main/web/**`、`tools/web_mock/**` 由并行分支 F3a 负责）。
- **零堆分配、无异常、无 RTTI**：全部改动须通过 `g7b_check`（0 新增堆符号、0 新增异常/RTTI 符号）、`clang-format --dry-run --Werror`、`doc_check`（每个新增/修改函数具中文 Doxygen 注释）。
- **严格禁止**：`idf.py flash`、`monitor`、访问串口、联网下载、`git commit/push`。

---

## 3. 硬性资源预算（BT 模式红线）

基线（JSON1 HIL `43138bc`）：
- BT 空载堆：`free=49,004 B`、`min=45,328 B`（硬门槛 `≥ 40,960 B`，当前余量 **4,368 B**）。
- `kNet` 栈：3,072 B（HIL 实测 HWM `704 B`，门槛 `≥ 512 B`）。
- `kLink` 栈：BT 3,584 B（HWM 816–2,352 B）/ Wi-Fi 4,096 B（HWM `1,312 B`）。
- OTA 槽：`0x1e0000`，当前 `rtk_main.bin` 1,642,592 B（余 16% / ~323 KB）。

**本卡 RAM 硬约束**：
1. **静态 DRAM + `NetBlock`（`NetModule::Runtime`）+ `FenceModule` 合计净增量目标 ≤ 2,800 B，硬上限 ≤ 3,200 B**（确保 BT 空载 `min heap` 维持在 ≥ 42 KB，留足余量）。
2. **`AtEngine::kLineBytes` 保持 512 B 不扩大**；通过流式分片回调逐块把 `+QMTRECV` HEX 直接解码进 `MqttClient::rx_`（1,500 B，相对基线 200 B 净增 1,300 B）。
3. **8 槽幂等应答缓存按 S0 v1.0.1 §3 实现（零 Flash 耗损，禁止 `8 × 1024 B` 暴力数组）**：
   - 采用 8 槽紧凑结构化终态缓存（覆盖全部写操作、错误/冲突与小读 `dev.caps`/`dev.status`/`fence.list`/`alarm.profile.get`，总占 ≤ 1,024 B）**加上** 1 份独立的大载荷 `fence.get` 最近应答缓冲（原始页 654 B + 元数据 ≤ 700 B，或整帧 ≤ 1,024 B，覆盖 `max_inflight=1` 的同 ID 在途重试）；
   - 替换掉基线既有 `8 × 136 B = 1,088 B` 缓存数组后，缓存绝对占用 ≤ 2,100 B（相对基线净增量 ≤ +1,012 B）；
   - 对 8 项窗口内已被更新的 `fence.get` 淘汰载荷缓冲的更早 `fence.get` ID：若槽 `ver` 未变则按 NVS 重建同页应答，若槽已变更则按当前状态重新求值（如 `if_ver` 不符回 `9`）。
4. **栈帧约束**：所有大缓冲（JSON token、base64 解码暂存、664 B 围栏记录、`fence.sync` 事务状态）禁止放 `kNet`/`kLink` 栈上；`Requests::kTokenCapacity` 评估后按需设 32–48 槽（`fence.put` 走 base64，仅需 ~10 token，确认所有 S0 请求向量不超过容量）。
5. **批量事务暂存零额外大 RAM**：`fence.sync` 暂存的最多 10 条 664 B 记录直接落 cfg NVS（`spiffs` 分区 128 KB），RAM 中只存事务元数据（`txn`、`ifSetVer`、`expectedCount`、`deadlineMs`、10 槽状态位图与 `ifVer`/名称摘要，≤ 300 B）。

---

## 4. 技术设计要求

### 4.1 `AtEngine` 流式长行支持（`components/cellular`）

- 当在途命令（如 `AT+QMTRECV=2,<slot>`）设置流式长行回调（如 `onLineChunk(void *ctx, std::string_view chunk, bool endOfLine)`）且当前行已匹配 `matchPrefix`（`+QMTRECV:`）时：
  - 行缓冲将满或遇到 CR/LF 时调用 `onLineChunk`，不再因为超过 `kLineBytes` 而置 `overflow_` 丢弃整行；
  - 未设置 `onLineChunk` 或不匹配 `matchPrefix` 的行保持 100% 原有行为（超 512 B 仍记 `stats_.overflow` 并丢弃）；
  - 正常收到 `OK`/`ERROR` 终结行按原流程结束命令。
- 补 `test/cellular` 单测覆盖 512 / 1,024 / 1,500 B（对应 1,024 / 2,048 / 3,000 HEX 字符）跨多次 `feed()` 分块投递、超长（> 1,500 B）拒收计数、奇数字节/非法 HEX 字符错误处理、断行后恢复正常 `OK` 终结。

### 4.2 `FenceStore` & `FenceModule` v1 升级（`main/modules/fence/`）

1. **完整报警档案（S0 §4.4）**：
   - 定义 `AlarmProfileEntry { uint8_t mode; uint8_t sound; uint16_t blinkMs; uint8_t motor; }`（其中 `blinkMs = 0xFFFF` 表示 JSON `null`，`0` 常亮，`100..2000` 闪烁周期 ms；默认 `mode=1, sound=0, blinkMs=null, motor=1`）。
   - `Profile` 含 `std::array<AlarmProfileEntry, kTypes> entries` 与 `uint32_t rev`；支持 `kLimitsSounds`（默认 `1`，`sound=0` 对应默认节奏；若 `IndicatorEngine` 支持额外节奏可清晰声明 `sounds`，且 `0 <= sound < sounds`）。
   - NVS `meta` 升级为 `kLayout = 2`，加载时兼容读取旧 `kLayout = 1` 并无损迁移（原 `outputs` 位映射为 `mode`/`motor`：`led+beep→1, beep→2, led→3, none→0`，`sound=0, blinkMs=null`）。
   - 保持 `fence profile` 控制台命令兼容并支持查看/设置新字段；`FenceModule` 驱动 `IndicatorEngine` 时按 S0 §4.4 应用 `mode`/`blink_ms`/`motor` 与围栏记录开关的交集（LED 常亮或 `blink_ms` 周期折半，奇数周期多 1 ms 给熄灭段）。
2. **S0 校验与错误码对齐**：
   - `FenceStore` / `FenceResult` 区分：`kOk`、`kVersionConflict`（9）、`kInvalid`（1）、`kOutOfRange`（3）、`kCrcMismatch`（4）、`kBusy`（5）、`kIo`（6）、`kNotFound`（32）、`kDuplicateName`（33）、`kRevisionExhausted`（34）、`kTxnInvalid`（8）、`kTxnCountMismatch`（35）。
   - `put`/`patch` 执行全套 UTF-8 原始字节名称唯一性校验（冲突回 `33`）；`ver`/`set_ver`/`profile_rev` 达 `UINT32_MAX` 拒绝递增并回 `34`。
   - 启动 `load()` 时若发现旧 Nav 导入残留多于 1 个尾随重复首点，循环去重并推进版本与 CRC 后持久化（S0 §4.1）。
   - 删除后空槽保留 `ver`（tombstone，S0 §4.3）且重启不丢。
3. **掉电原子的整套批量事务持久化（S0 §6.4）**：
   - 推荐双槽组方案（cfg NVS `a0..a9` 与 `b0..b9`，`meta` 记录当前激活组 `bank` `0/1`）：
     - `begin(txn, ifSetVer, count)`：检查无并发有效事务（否则 `5 BUSY`）、`ifSetVer` 匹配（否则 `9` + `{set_ver}`）、`count <= kSlots`（否则 `3`）；保存基线 `setVer` 及各槽 `ver`，设 60 s 无进展超时；
     - `put(txn, slot, ifVer, rec, crc)`：校验事务有效/未过期、槽未在同事务重复（否则 `1`）、不超 `count`（否则 `35`）、`ifVer` 同时匹配基线与当前槽版本（否则 `9`）、记录格式/CRC/范围；写入**非激活组**对应槽键；有效暂存重置 60 s 计时；
     - `commit(txn)`：在 `kLink` 存储所有者内重验当前 `setVer == baseSetVer`、各槽 `ver` 未被本地改动、唯一槽数 `== count`（不足回 `35` 且保留暂存供 TTL 内补齐）、名称唯一性（否则 `33`）、版本不溢出（否则 `34`）；为每个**实际变化槽**（所有暂存槽 + 原占用但未暂存的待清槽）计算新 `ver = old + 1`、`newSetVer = setVer + changedCount`，将未暂存的空槽清理干净，**最后单次原子写 `meta`（切换 `bank` + 新 `setVer` + 各槽新 `ver`）**；
     - 掉电恢复：`meta` 写入前断电 → 仍指向旧 `bank`，整套旧数据完好；`meta` 写入后断电 → 指向新 `bank`，整套新数据完好；
     - `abort(txn)` / 60 s 无进展 / MQTT 断线：释放暂存并清理非激活组残留。
   - **重要**：兼容旧 `s0..s9` 键！首次升级加载时，若 `meta` 为 `kLayout = 1`，从 `s0..s9` 迁移至当前 `bank`（或 `bank=0` 仍复用 `s0..s9`、`bank=1` 用 `t0..t9`，零迁移成本！由实现方择优并在报告写明）。
4. **事件与校时接口**：
   - `FenceModule` 在槽变更（`put`/`patch`/`del`/`sync.commit`）及有效定位触发边界进出变化时，投递有界事件到 `kNet`（`fence.changed`、`fence.alarm`），并支持同次开机内离线期间合并保留最后一次 `fence.changed` 在重连后发送（S0 §6.3/§7）。
   - `FenceModule` 暴露线程安全入口供 `kNet` 在收到合法 MQTT `ts` 时调用 `TimeBase::setServerEpoch(epochMs, nowMs)`（S0 §8）。

### 4.3 MQTT v1.0 协议与客户端（`main/modules/net/`）

- 使用 JSON1 提供的 `web::parseJson`、`web::JsonDoc`、`web::scanTopLevelId` 与 `web::JsonWriter`，不得手写新 JSON 词法器。
- 严格遵循 `docs/protocol/mqtt_fence_protocol.md` v1.0：
  - `dev.caps` 返回完整 `{fw, proto:[1], ops:[...12 ops with ver:1], limits:{max_down_bytes:1500, max_up_bytes:1024, slots:10, max_points:40, types:16, sounds:<N>, max_inflight:1}}`。
  - `dev.status` 返回 `{net:"online", fix, set_ver, alarm, profile_rev}`。
  - `fence.list` 升序返回全部 10 槽 `{slot, ver, crc?}`（已用槽带 `crc`，空槽省略 `crc`）。
  - `fence.get` 按 §6.1 公式 `3 * floor((max_up_bytes - 152) / 4)` 切片独立 base64 编码分页，校验 `page`/`if_ver`。
  - `fence.put`/`patch`/`del`/`sync.*`/`alarm.profile.get`/`set`：跨任务经 `FenceModule`（`kLink`）异步/同步桥接执行，**严禁在 `kNet` 阻塞超过有界超时或破坏 `kLink` 实时性**；注意 `kNet` 与 `kLink` 交互不能死锁（`kLink` 绝不阻塞等 `kNet`）。
  - `p2/<SN>/evt` 按 §7 发送 `dev.boot`（含 `fw`/`set_ver`/`profile_rev`）、`net`（`since_ms`）、`fence.changed`、`fence.alarm`（均带 `v:1, evt:...` 及成对 `ts`/`ts_src`）。
  - 兼容遥测 `v1/devices/me/telemetry` 补充 `fence_set_ver` 与 `profile_rev` 字段；旧版 `v1/devices/<SN>` `warning` 下行（N3b）保持 100% 兼容。
  - Base64 编解码严格按 §4.1（标准字母表、`=` 补位、填充位非零拒绝、禁空白）。
  - 超长下行（> `max_down_bytes`）若提取到唯一可信 `id` 回 `10 PAYLOAD_TOO_LARGE`，否则丢弃记 `rx_dropped`。
  - 同步更新 `BootAllocCheck` 与 `main_host_check` 里的既有断言（如 `NetBlock` 预算）。

---

## 5. 验收标准

1. **新增主机测试（普通 + ASan/UBSan 全过）**：
   - `test/cellular`：`AtEngine` 流式长行（512/1024/1500 B + 超限 + 非法 HEX + 正常行无回归）+ `TestMqtt` 覆盖全部 12 操作、S0 冻结测试向量（`docs/protocol/mqtt/vectors/{operations,messages,records}.json` 正反例）、分页、base64 严格校验、8 槽幂等缓存、事务超时/断线/冲突、事件与 `ts` 校时。
   - `tools/main_host_check`：`FenceCheck` 覆盖 `Profile` v2 持久化与 v1 迁移、名称查重（33）、版本溢出（34）、tombstone、双组批量提交掉电恢复（写 `meta` 前/后断电）、多闭合点迁移、`TimeBase::setServerEpoch` 与 `BootAllocCheck` 预算检查。
   - 若本机 Node 环境可用，建议另跑主机侧对 `docs/protocol/mqtt/schema/*.json` 的应答/事件 Schema 校验并在报告记录。
2. **全部既有主机测试套件无回归**（`test/web_proto`、`test/cellular`、`tools/main_host_check` 等普通 + ASan/UBSan）。
3. **固件与静态门禁全过**：
   - `idf.py -B builds/f4 build`（0 warning）与 `CONFIG_RTK_TRACE_ENABLE=n` 变体；
   - `idf.py -B builds/f4 size`（报告列出相对基线 `43138bc` 的 Flash/IRAM/DRAM 及 `NetBlock`/`FenceModule` 精确字节增量，须满足 §3 预算）；
   - `python3 -I tools/g7b_check/g7b_check.py --build builds/f4`（PASS）；
   - `clang-format --style=file --dry-run --Werror`（全部改动 C/C++ 文件）；
   - `python3 -I tools/doc_check/doc_check.py --base <分支基线>`（0 不合格）；
   - `sha256sum -c docs/frozen.sha256`（仅允许 `components/cellular/include/cellular/AtEngine.hpp` 出现预期变更，其余全部 OK）。
4. **交付报告**：撰写 `RTK_main/docs/reports/F4-mqtt-fence.md`（改动清单、RAM/Flash/栈帧评估、批量事务掉电模型说明、每项命令结果 `PASS/FAIL/NOT_RUN`、`AtEngine.hpp` 冻结变更说明、待 HIL 复测项）。不执行 `git commit/push`。
