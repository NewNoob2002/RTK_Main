# WP-FENCE F1b 代码审查报告（Neon）

**Verdict:** Approve with comments（0 Critical, 0 High, 0 Medium, 4 Low）

- **审查范围**：`feat/wp-fence` 提交 `1b1b89f`（相对基线 `fcde9d7`），共 11 个文件，+661 / -88 行。
- **对照基线**：任务书 [WP-FENCE-F1b.md](../tasks/WP-FENCE-F1b.md)、实现报告 [WP-FENCE-F1b.md](WP-FENCE-F1b.md)、项目规则 [AGENTS.md](../../AGENTS.md)、冻结协议 [phone_protocol.md](../protocol/phone_protocol.md)。
- **工程 Profile / 规范**：`esp-idf`（ESP32 Xtensa LX6，ESP-IDF v6.1），C++ 等级 T2；无代码改动，只读审查。

---

## 按严重度排序的发现

未发现 Critical、High 或 Medium 级阻塞缺陷；以下 4 项均为 Low 级健壮性与测试覆盖缺口。

### Low

1. **0x62 码 2（加点）未校验非空名称与当前草稿名一致**（`RTK_main/main/modules/fence/FenceModule.cpp:285-288`，Plausible，待 Nav App 2.0.0 抓包确认）
   - **依据**：状态机输入校验完整性（`FenceModule.cpp:285-290`）。
   - **失败场景**：手机先发码 1 开始草稿 `"A"` 并打 2 点，随后蓝牙断连（按设计草稿 `"A"` 保留在 RAM）。重连后 10 槽已满，若对端对新名称 `"Z"` 发码 1 收到失败（`02 02`）但未中止本地打点状态，或跨会话残留 UI 直接发送携带名称 `"Z"` 的码 2，由于 `code == NavSetCode::kPoint` 在 `navName(frame.payload, name)` 之前直接调用 `appendNavPoint()` 返回，设备会把 `"Z"` 的定位点静默追加进 `"A"` 的草稿并返回 `01 01`（若之后对 `"A"` 发码 3 则混入错点，若对 `"Z"` 发码 3 才在结束阶段失败）。
   - **修复建议**：先通过实机抓包确认 Nav App 2.0.0 码 2 帧字节 `0..15` 是否填充围栏名；若总是填名称，校验 `navName(frame.payload, name) && name == navDraft_.name`；若需兼容全零空名称，可在 `frame.payload[0] != 0U` 时要求名称合法且等于 `navDraft_.name`。

2. **主机测试未覆盖 `0x62` 码 4 保留非零 `fenceType` 及 `warn_type=0` 边界**（`RTK_main/tools/main_host_check/FenceCheck.cpp:872-922`，Confirmed）
   - **依据**：`TEST` 回归覆盖要求（对应 `FenceStore.cpp:356-371` 与 `FenceWire.cpp:62-66`）。
   - **失败场景**：`navWriteCheck()` 对经 `0x61` 导入的槽 `"A"` 执行码 4 修改（其 `record[22]` 原本即为 `0`），且第 917–918 行仅断言 `record.subspan(16U, 5)`（未检查 `record[22]`）。若后续重构在 `FenceStore::apply` 的 `Op::kPatch` 路径误将 `legacy=true` 传给 `inspect()` 或清零字节 22，控制台/MQTT 预先设置的非零档案类型会在手机码 4 修改后被静默抹除且所有主机测试继续通过。同时第 896–900 行仅用 `3U` 测试字段越界，未覆盖 `warn_type=0` 这一最常见的未初始化值。
   - **修复建议**：在 `navWriteCheck()` 或 `storeCheck()` 中先提交一条 `record[22] = 3` 的记录，经 `0x62` 码 4 按名修改后断言 `record[22] == 3` 及名称未变；并在越界循环中补充 `invalid[18] = 0U`。

3. **主机测试未覆盖 0x61 满长重叠导入、码 5 短载荷及草稿中途断连/重置路径**（`RTK_main/tools/main_host_check/FenceCheck.cpp:872-1003`，Confirmed）
   - **依据**：任务书第 2/5 项及新增分支覆盖（`FenceModule.cpp:290-300,364-376`、`FenceWire.cpp:54-58`）。
   - **失败场景**：
     - `workspace_` 与 `scratch()` 重叠搬移仅在码 3 手工草稿（40 点，664 B，`encodeNavDraft` 路径）验证，未覆盖 `0x61` 度分导入 41 点（含显式闭合点，680 B，经 `navImport` + `normalizeNavCoordinates` + `inspect` 去重 + `memmove` 的完整路径）。
     - `FenceWire.cpp:54-58` 专门为码 5 保留了 18 B 短载荷兼容分支，但测试只测了 48 B 码 5，未覆盖 18 B 合法短载荷与 17 B 截断载荷。
     - 草稿生命周期只测了码 3 挂起后断连重试，未覆盖打点中途断连续打（`码1 → 码2 → onClose → onOpen → 码2 → 码3`）、二次码 1 重置已有草稿，以及失败码 1（槽满或字段非法）保留已有草稿。
   - **修复建议**：在 `navWriteCheck()` 中补充上述 4 组短断言用例。

4. **度分转换纯函数测试缺负半轴越界、极点/反子午线精确边界与长度错配用例**（`RTK_main/tools/main_host_check/FenceCheck.cpp:272-302`，Confirmed）
   - **依据**：`FenceWire.cpp:88-121` 边界条件验证。
   - **失败场景**：`degreesMinutesCheck()` 仅测试了正值越界（`60.0`、`3160.0`、`9000.1`、`+inf`、`NaN`）与正经度边界 `18000.0`，未覆盖负值越界（`-9000.1`、`-18000.1`、`-3160.0`、`-inf`）、经度超界 `18000.1`、极点/反子午线边界（`9000.0`、`-9000.0`、`-18000.0`）及 `record.size() < kHeadBytes` / `record.size() != kHeadBytes + record[21] * kPointBytes` 拒绝路径。若符号处理或上限比较回归，现有用例不会拦截。
   - **修复建议**：在 `degreesMinutesCheck()` 补充负半轴、极点/反子午线精确值及长度错配记录断言。

---

## 重点领域逐项核查结论

| 核查项 | 核查位置 | 结论 |
| --- | --- | --- |
| **0x62 码 1–5 状态机与断连/重连** | `FenceWire.cpp:49-74`、`FenceModule.cpp:273-359,377-394,418-435`、`LinkService.cpp:38-55,171-186,272-287` | **通过（见 Low #1）**。码 0 及 ≥6 拒绝；码 1–4 严格要求 48 B，码 5 兼容 ≥18 B；码 1/4 校验 `enable/LED/Beep/Motor ∈ {0,1}` 与 `warn ∈ {1,2}`；输出位掩码 `p19 \| (p21<<1) \| (p20<<2)` 与 `FenceStore.cpp:70-71,349-351`、`IndicatorDef.hpp:37` 一致。断连时 `LinkService::onClose` / `apply` 调用 `cancelDeferred` 释放 `navWritePayload_` 与 `navWriteId_`，不会产生悬空解析器指针，且草稿留在 RAM 供重连后继续或按名重试。 |
| **草稿生命周期** | `FenceModule.hpp:70-77,130`、`FenceModule.cpp:290-336,418-426` | **通过**。草稿仅 `kLink` 访问，340 B 定点 `int32` 无堆分配。失败码 1（字段/名称非法或满槽新名）不破坏已有草稿；码 2 在无草稿、满 40 点、无有效定位或 `age > 2000 ms` 或 `RTK_GNSS_ENABLED=0` 时失败，同末点去重回成功；码 3 要求 ≥3 点且名称匹配，成功后清 `name[0]` 与 `count`，失败（含首尾重合去重后 <3 点、NVS IO、槽满、断连取消）均保留草稿以便重试。 |
| **度分转换边界** | `FenceWire.cpp:76-121`、`FenceGeo.cpp:77-102`、`FenceModule.cpp:364-376` | **通过（见 Low #4）**。仅对 Nav `0x61 SET`（`Src::kBt`）执行，拷入 `workspace_` 后原地归一。先全量检查 `std::isfinite` 及 `\|lat\|>90` / `\|lon\|>180`，任一触发则整条按 `floor(\|v\|/100) + (\|v\|-100d)/60` 转换并 `std::copysign` 保留符号。已用 Python 穷举验证 IEEE-754 binary64 在全部整数度 `k∈[1,180]` 的 `nextafter(100k,0)` 及 `nextafter(100k+60,0)` 边界，均不会出现负分或换算后越出 `±90`/`±180`。全部位于十进制度范围内的度分输入按十进制度原样解释，与任务书及报告声明一致。 |
| **`FenceStore::apply` `memmove` 重叠与 CRC** | `FenceModule.hpp:82-85,108`、`FenceModule.cpp:364-416`、`FenceStore.cpp:297-316,392-399` | **通过**。`workspace_` 1,048 B，`scratch()` 为尾部 676 B（偏移 `372..1048`），`apply` 目标 `record` 为 `scratch[12..676)`（偏移 `384..1048`，664 B）。源记录位于 `workspace_[0..len)`（码 3 最多 664 B，`0x61` 41 点显式闭合最多 680 B）。`apply` 先完整调用 `inspect(op.record, ...)` 校验并裁剪闭合点（保证 `length <= 664`），再以 `std::memmove` 搬移至偏移 `384`，随后覆写规范化名称与头字节 `21..23`，最后在互不重叠的 `scratch[0..12)` 写入头与 `proto::crc32(record)`。`op.record` 在 `memmove` 后不再被读取，CRC 覆盖最终持久化字节。 |
| **写队列与延迟应答** | `FenceModule.cpp:148-266,338-435`、`LinkService.cpp:57-113,272-287,335-348` | **通过**。`deferNavWrite` 仅登记载荷视图并由 `LinkService::paused` 暂停该会话接收（流水线续帧安全滞留于 RX 缓冲）。待 `pollDeferred` 触发 `finishNavWrite` 后，经 `SettingAdmission` → `access()`（4 槽固定队列）→ `WriteGuard` 串行化，轮到队首时才调用 `prepareNavWrite` 占用 `workspace_` 并按最新 `store_` 寻址，避免队列前置 CLI/MQTT 写破坏 `workspace_` 或槽位映射。`navOperation_` 跨回调清零不留悬空 `span`；普通 `Reply` 尺寸未扩大。说明：多任务真实排队态无法在单线程 `FenceCheck.cpp` 复现，依赖静态分析确认。 |
| **栈与堆占用** | `builds/F1b-logs/idf-size.log`、`g7b*.log`、`builds/F1b/.../*.cpp.su` | **通过**。静态 DRAM 增量 `+368 B`（`.data` `56,233 → 56,601`，`.bss` 不变），满足 ≤400 B 约束，静态估算蓝牙低水位 41,476 B（≥40,960 B 门槛，实测待 HIL）。`g7b_check` 输出与基线逐字节一致，无新增堆/异常/RTTI 符号。Xtensa 静态栈复核与报告一致：`pollDeferred → FenceStore::apply` 由 720 B 降至 688 B（`-32 B`），`FenceStore::get` 将 `decodeSlot` 移出 NVS 读调用链节省 128 B 栈深；同步加点链 `Executor::run → ... → nav(80) → appendNavPoint(192) → ZeroInitSlot::read(48)` 静态累计约 1,136 B，低于现有 NVS 读/写峰值（`kLink` 栈 3,584 B）。 |
| **项目规范与冻结门禁** | `AGENTS.md`、`docs/frozen.sha256`、`docs/reports/WP-FENCE-F1b.md` | **通过**。冻结文件 0 改动（协议补充按任务书写入报告）；格式与 20 个改动函数 Doxygen 均通过；所有窄化/枚举/`void*` 转换均有安全理由注释；无 `ESP_LOG*`/`printf`/堆分配；`nognss` 与 `trace-off` 固件构建日志均为零告警成功。 |

---

## 审查期间独立执行的验证与未验证项

| 验证项 | 结果 | 说明 |
| --- | --- | --- |
| `sha256sum -c docs/frozen.sha256` | **PASS** | 全部冻结文件校验通过（含 `docs/protocol/phone_protocol.md`） |
| `clang-format --style=file --dry-run --Werror <10 个改动 C/C++ 文件>` | **PASS** | 0 格式违规 |
| `python3 -I tools/doc_check/doc_check.py --base fcde9d7` | **PASS** | 改动函数 20 个，不合格 0 个 |
| `ctest --test-dir builds/F1b-gates-main_host_check --output-on-failure` | **PASS** | 240/240 通过 |
| `ASAN_OPTIONS=detect_leaks=0 ctest --test-dir builds/F1b-gates-main_host_check-asan --output-on-failure` | **PASS** | 240/240 通过（沙箱 ptrace 限制下关闭 LSan，保留 ASan/UBSan） |
| `diff -u builds/F1b-logs/g7b-baseline.log builds/F1b-logs/g7b.log` | **PASS** | 无差异，无新增堆/异常/RTTI 符号（基线遗留 11 条与 F1 一致） |
| Python 边界脚本（度分 IEEE-754 `nextafter` 舍入边界） | **PASS** | `k∈[1,180]` 全部边界无负分或超限 |
| `builds/F1b` / `F1b-nognss` / `F1b-trace-off` 产物、`.su` 与 `idf-size` 日志复核 | **PASS** | 报告中全部 Flash/DRAM/栈数据与构建产物一致（本次未重跑 `idf.py build`） |
| Nav App 2.0.0 真机联调（特别关注码 1 / 删除前置码 4 的 `warn_type` 与码 2 名称字段）、蓝牙模式最低堆、kLink 实际栈 HWM | **NOT_RUN** | 只读代码审查，未连接硬件；需在 HIL 实测中重点核对码 1/2/4 原始帧字节、最低堆 ≥40,960 B 与 `kLink` 栈余量 |
