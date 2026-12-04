# N7 只读代码审查（DeepSeek）

- 审查对象：仓库 `/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-n7`，分支 `hil/n7`
- 审查范围：`git diff bf09e6c..HEAD`（5 个提交 `86a13a2..d4303f8`，33 个文件，+649/−141）
- 依据：任务卡 `RTK_main/docs/tasks/N7-ntrip-mount-limit.md`、实现报告 `RTK_main/docs/reports/N7-ntrip-mount-limit.md`、规则 `RTK_main/AGENTS.md`
- 方式：只读。未改源码、未提交、未构建烧录。除阅读 diff 外，做了 4 项实测校验：`sha256sum` 对照 `docs/frozen.sha256`、`comm` 求「改动文件 ∩ 冻结清单」交集、`zcat main/web/ui/index.html.gz` 核对提交产物是否含新代码、逐处阅读并发/锁/缓冲生命周期路径。

## 0. 结论

**Request changes**（仅文档与流程项；核心代码未发现可复现的功能缺陷）。

下列判断均建立在「同一 `kLink` 单任务串行」这一实测事实上：`main/module_list.inc:26,35` 把 `BtLinkModule` 与 `WebModule` 的 executor 都设为 `kLink`，`main/modules/web/WebModule.cpp` 文件头亦注明「仅 `kLink` 执行器任务调用」。因此任务卡最担心的「双 SPP 通道 + 0x11 延迟应答 + Nav GSV 长应答互相覆盖同一缓冲」在当前结构下**不成立**（详见 §2.1）。

| # | 严重度 | 位置 | 问题 |
| --- | --- | --- | --- |
| F1 | Medium | `main/modules/web/WebModule.cpp:826` | Web 拉表在 `kLink` 栈上新放 513 B 快照（+256 B 视图数组），报告栈账目只记 −244 B，且与任务要求 4 的方向相反 |
| F2 | Medium（流程） | `docs/frozen.sha256` | 实现方直接改写了冻结清单哈希，违反 `AGENTS.md:83` |
| F3 | Medium（报告） | `docs/reports/N7-ntrip-mount-limit.md` §2、§6 | 「无代码侧遗留问题」与栈要求 `NOT_RUN` 矛盾；栈增量记录不完整 |
| F4 | Low | `main/modules/bt_link/BtLinkModule.cpp:465-472` | 0x11 路径在 `portMUX` 临界区内做 513 B 拷贝 **+** ~540 B 帧编码（Web 路径已是锁外编码，两条路径不一致） |
| F5 | Low | `components/link_core/private_include/NavGsvReply.hpp:16-36` | 共用工作区的安全性依赖未固化的隐式不变量（无注释、无断言），且头文件对 `main/modules/bt_link`、`tools/*` 开放 |
| F6 | Low | `components/link_core/services/PhoneCompatService.cpp:507-521` | `!nav.reserve` 构型下 0x11 会静默永久挂起（无编译期断言保护），失败模式是无应答而非错误码 |
| F7 | Nit | `components/link_core/services/PhoneCompatService.cpp:61,479,514,551` | `kMountpointReplyLen`（=4）名不副实，旧语义（整条 244 B）已消失 |
| F8 | Nit | `test/cellular/TestNtripClient.cpp`、`main/web/app/tests/unit/protocol.test.ts` | 三处测试缺口（不可见字符静默丢弃/全空槽 base64/`tableMounts` 与 `mounts()` 的差值语义） |

## 1. 逐条发现

### F1 Medium — Web 拉表的 513 B 快照落在 `kLink` 栈上，报告未记账

- 位置：`main/modules/web/WebModule.cpp:826`（`cellular::NtripMounts mounts{};`，又 `:828` 传入 `readTable`）；`main/modules/web/WebLogic.cpp:778`（`std::array<std::string_view, cellular::kNtripMountCount> names{}`）。
- 具体失败场景：`kLink` 栈 3584 B（`main/AppContext.hpp:88`；WiFi 配置模式 5120 B，`:89`），任务卡第 8 行给出 N3d HIL 实测「`kLink` 栈余量最低约 784 B」。改动前该路径是 `ctx().data.ntripMounts.read()`（`fw::Slot<NtripTableResult>`，栈上约 264 B 临时量）；改动后变成 513 B 定宽快照 + 256 B `string_view` 数组，**净增约 +505 B**，且 `web::JsonWriter`（`components/web_proto/include/web_proto/Writer.hpp:203`，内部 1 KB 暂存）与帧编码仍在同一调用链上。虽然该路径只在 WiFi 配置模式（5 KB 栈）可达，风险低于 0x11 路径，但任务要求 4 明确写着「0x11 应答缓冲移出 `kLink` 栈……不能直接放大」，此处是在同一任务栈上反向放大，而报告 §2 只写了「0x11 路径栈占用下降约 244 B」（该 −244 B 成立：`PhoneCompatService.cpp` 只留 `wire`/`payload` 两个 span）。
- 修复建议（任选一）：
  1. 把快照放进 `WebModule::Runtime`（`BootArena` 一次性 513 B 常驻），`pollTableRequest` 只传指针 —— `kLink` 栈零成本，代价是常驻 +513 B（而本任务刚在别处省下 −256 B，账仍为净负）；
  2. 在报告 §2 补记 `+505 B`，并把 web 拉表路径纳入 HIL-4 的栈观测点（当前 HIL-4 只写「0x11 拉表后」）；
  3. 若坚持栈上快照，最省的做法是让 `buildMountsAckFrame` 直接在锁内编码（省掉 513 B 拷贝），但这与 F4 的「编码出锁」方向冲突，不建议。

### F2 Medium（流程）— `docs/frozen.sha256` 被实现方改写

- 位置：`RTK_main/docs/frozen.sha256`（本 diff 改动 2 条：`components/link_core/include/core/services/GnssService.hpp`、`docs/protocol/phone_protocol.md`）。
- 规则原文（`RTK_main/AGENTS.md:83`）：「`docs/frozen.sha256` 只由 Architect（Claude）重算；实现方与审计方（包括允许修改文档的审计任务卡）一律不改，冻结文件有变化时在报告中列出，由 Architect 验收后重算。」
- 实测：两条哈希值本身**正确**（`sha256sum` 输出 `61d86a3d…deba` / `1901511c…a22d`，与清单一致）；`comm` 求真子集后确认「改动文件 ∩ 冻结清单」恰为这两项，无遗漏未更新项（`NtripTypes.hpp`/`NtripClient.hpp`/`NavGsvReply.hpp` 不在冻结清单内）。
- 失败场景：不是运行期故障，而是绕过冻结审批流程。冻结机制的价值在于「受控输入的变化必须由 Architect 确认」；实现方自行重算后，`G1-frozen` 永远是绿的，审批点消失。
- 修复建议：回退这两行，保留报告 §4 的「冻结文件变更清单」（已列明两文件与改动性质），由 Architect 验收后重算；或由 Architect 明确记录本次例外（ADR 或任务卡批注）后再改。

### F3 Medium（报告）— 栈结论与 `NOT_RUN` 自相矛盾

- 位置：`docs/reports/N7-ntrip-mount-limit.md` §2 末条、§5 HIL-4、§6。
- 具体问题：§6 写「无代码侧遗留问题；仅待单独派发执行上述 4 项 HIL 验证」，但任务要求 4（`docs/tasks/N7-ntrip-mount-limit.md:30`「栈：0x11 拉表后 `sys tasks` 中 link 栈余量不低于 main 对照」）正是 §5 的 `NOT_RUN` 项；同时 §2 的栈增量只记 −244 B，漏记 F1 的 +505 B，读者会得到「栈只会变小」的错误印象。
- 修复建议：§6 改为「代码侧未发现功能缺陷；栈要求随 HIL-4 待测」，§2 补记 web 路径 +505 B 并把该路径加入 HIL-4 观测。

### F4 Low — 0x11 路径在自旋锁临界区内做编码，与 Web 路径不一致

- 位置：`main/modules/bt_link/BtLinkModule.cpp:465-472`（`readTable` 的回调里直接 `encodeNtripMounts`，即 32×16 逐字节填充 + 4 字节头，运行在 `main/modules/net/NetModule.hpp:330-341` 的 `fw::LockGuard` 临界区内）；对照 `main/modules/web/WebModule.cpp:826-833`（锁内只拷贝，锁外编码）。
- 失败场景：`data.mux` 是 `portMUX_TYPE` 自旋锁（`main/data/AppData.hpp:237`），临界区内关闭本核中断。锁内工作量从「513 B memcpy」扩大到「513 B memcpy + 540 B 逐字节编码 + CRC」，在 80 MHz 下量级上仍是 µs 级（**未实测**），不构成死锁或阻塞（无 `vTaskDelay`/malloc/日志），但超出 `rtos::spinLockOps` 注释里「临界区只允许有界 memcpy」的常规尺度，拉长 BT/网络中断延迟，且同仓两条路径风格不一致。
- 修复建议：`pollNtripMounts` 改为「锁内拷到本地 `cellular::NtripMounts`，锁外 `encodeNtripMounts`」，与 Web 路径对齐（代价：0x11 路径多 513 B 栈——但该函数本来就直接编码进 `nav.buffer`，可选择「锁内拷到 `nav.buffer` 旁的小结构 + 锁外编码到 `nav.buffer`」或接受 F1 的权衡）。若不做，请在 `NetModule::readTable` 的注释里明确「回调允许有界编码，最长 540 B」。

### F5 Low — 共用工作区的安全前提没有固化

- 位置：`components/link_core/private_include/NavGsvReply.hpp:14-36`（`kNavMountpointsId`、`struct NavGsvReply`、`navGsvReply()`）；使用方 `components/link_core/LinkService.cpp:88-122,225-282`、`components/link_core/services/PhoneCompatService.cpp:451-470,493-521`、`main/modules/bt_link/BtLinkModule.cpp:1237-1257`。
- 现状（已核实为安全）：三条不变量同时成立 ——
  1. 所有对 `nav.buffer` 的写入只发生在 `kLink` 的 `dispatchPending`（同步，`:247-250`）与 `pollDeferred`（同步，`pollDeferred` 的 `entry.hook.poll()` 调用）；
  2. `sendReply`（`LinkService.cpp:198-215`）经 `transport_.commitReply()` 把帧**深拷贝**进每会话 SPP TX 环（`components/spp_server/SppServerTxRing.c:214-272`，`spp_server_tx_commit_spans`，并校验 `len > token->capacity → INVALID_ARG`），返回后 `nav.length` 立刻清零，`pollDeferred` 还会在末尾再清一次 —— 因此「应答在发送完成前缓冲被改写」不成立；
  3. `0x61` 围栏的延迟回调只写 `reply`（`FenceModule.hpp:160` 的 `workspace_` 由 owner 任务独占 drain），`0x0A` GSV 与 `0x11` 虽共用 `nav.buffer`，但两者都只在同一次同步调用内借用，不自留跨轮询引用。
- 失败场景（未来向）：`NavGsvReply.hpp` 位于 `private_include` 却被 `main/modules/bt_link/BtLinkModule.cpp:7` 与 `tools/main_host_check/FenceCheck.cpp:10` 直接 include，说明它已是事实上的公共头；注释只写了「仅 kLink 访问」，没有断言。若将来有人把 `pollDeferred` 挪到独立任务、或在 `kWeb` 任务里直接调用 `pollMountpoints`，两个通道会静默串帧——而且串的是「已经 commit 出去」的帧（错误内容发给对端，不是本地崩溃），排查成本高。
- 修复建议：在 `NavGsvReply.hpp` 注释里固化上述三条不变量，并加两个廉价断言：设置 `active` 时断言「同一时刻只有一个 active 使用者」，以及在 `pollDeferred`/`dispatchPending` 里 `assert(xTaskGetCurrentTaskHandle() == linkTaskHandle)`（`RTK_ESP_PLATFORM` 下）。

### F6 Low — `!nav.reserve` 构型下 0x11 静默挂起，无编译期保护

- 位置：`components/link_core/services/PhoneCompatService.cpp:507-521`（`wire = nav.active ? nav.buffer : std::span{reply.buf}`，随后 `pollNtripMounts(ops.ctx, payload)`，`len == 0 → return false`）；容量事实：`reply.buf` 为 `proto::kShortFrame = 280 B`（`components/link_core/include/core/Reply.hpp`，`kShortFrame = 20+256+4`），`mountpointPayload` 给的 payload 为 256 B，而 `encodeNtripMounts` 需要 `4 + 16×count`。
- 具体失败场景：当 `navGsvReply().reserve == nullptr` 时（`LinkService.cpp:230` 的 `navLong` 也为 false），`active` 恒为 false，wire 只有 280 B；源表条目 ≥ 16 时 `encodeNtripMounts` 返回 0 → `pollMountpoints` 恒 `false` → 延迟条目永不完成，`table_waiters_` 永不归零（`BtLinkModule.cpp:487`），此后新 0x11 请求都并到同一张已完成的 ticket 上继续等，客户端**收不到任何应答**（连 4 字节空表都没有），也没有错误码。ESP32 上 `BtLinkModule.cpp:1237-1257` 无条件装配 `nav.reserve`，故仅 host/裁剪构型可达 —— 但这正是「静默无应答」这类最难查的形态。
- 修复建议：加编译期/构造期断言，例如在 `PhoneCompatService` 或 `BtLinkModule` 的装配处 `static_assert(cellular::kNtripMountCount * cellular::kNtripMountBytes + 4 <= proto::kMaxPayload)` 之外再断言「0x11 必须装配 nav 工作区」（运行时 `assert(navGsvReply().reserve != nullptr)`），或让 `pollMountpoints` 在 `len` 恒为 0 且容量不足时回 4 字节空表兜底。

### F7 Nit — `kMountpointReplyLen` 名不副实

- 位置：`components/link_core/services/PhoneCompatService.cpp:61`（定义）、`:479`（`fill_n(payload.begin(), kMountpointReplyLen, 0U)`）、`:514`/`:551`（`ops.pollNtripMounts == nullptr ? kMountpointReplyLen`）。
- 问题：改动前它表示「整条 244 B 应答」，现在只表示「payload 头部 4 B（0x01 + 项数）」。「ReplyLen」会让人以为整条应答就是 4 字节，而真实长度由 `buildFrame`（24 B 帧头帧尾）+ 4 B 头部 + `16 × count` 决定。
- 修复建议：改名 `kMountpointHeaderBytes`（或 `kMountpointMinResponseBytes`），同步更新三处注释。

### F8 Nit — 测试缺口

1. **不可见字符静默丢弃**：`components/cellular/src/NtripClient.cpp:278` 的 `visible(line)` 条件不成立时不入表、**也不计入** `tableSkippedLong_`，于是 `tableMounts`（= STR 总条数）与 `mounts().size()` 的差值既可能是「超 32」也可能是「含不可见字符」，用户与 HIL 无法区分。`test/cellular/TestNtripClient.cpp` 未覆盖该分支，`NtripClient.hpp:211-217` 的注释也未说明。建议补一条测试（例如 `STR;AB CD;...`）与一句注释。
2. **全空槽 base64**：`main/web/app/tests/unit/protocol.test.ts` 覆盖了 `btoa("Office" + 10×'\0')` 与非法输入，但没覆盖「32×16 个 0x00 全空槽」（`packedMounts` 应返回 `[]`）。设备侧 `WebLogic.cpp:797` 对 count=0 走 JSON 路径，所以这是防御性用例，成本很低。
3. **`readTable` 过期序号**：`tools/main_host_check/MainHostCheck.cpp` 只测了 `ticket+2` 返回 `kLink`；`ticket` 在「表进行中二次 `requestTable()`」时应返回同一序号的语义（`NetModule.hpp:298-301` 的 `fetch_or(1)`）没有直接测试 —— 而这正是 Web 与 BT 同时拉表时的依赖点。

## 2. 对任务卡六个核查点的逐项结论

### 2.1 复用 `navGsvReply().buffer` 的并发与生命周期 —— 当前安全，属隐式不变量

- 0x11 延迟应答（`pollDeferred`）与 Nav GSV(0x0A)/卫星页长应答**不会并发覆盖同一缓冲**：二者都只在 `kLink` 单任务里同步借用（`LinkService.cpp:85-122`、`:225-282`），不存在同 tick 内两个写入者。
- 两条 SPP 通道并发：`deferred_` 是逐个条目顺序处理的，每条「预留长帧 credit → `nav.active=true` → 组帧写 `nav.length` → `nav.active=false` → `commitReply`（深拷贝）→ `nav.length=0`」串行完成，第二条看到的缓冲已释放。
- 「发送完成前被改写」不成立：`commitReply` 是深拷贝进 TX 环（`SppServerTxRing.c:214-272`），不是零拷贝引用。
- 容量：`max(len) = 20 + 4 + 32×16 + 4 = 540 B ≤ proto::kMaxFrame = 1048 B`；`main/modules/bt_link/BtLinkModule.cpp:240-241` 现有 `static_assert((4 + 32×16) <= proto::kMaxPayload)` 覆盖 payload 侧，帧侧由 `reserveNavGsv` 预留 `proto::kMaxFrame` 保证（`credit.capacity` 随 `ReplyCredit` 传递，故 516 B 的 commit 不会被 `INVALID_ARG` 拒绝）。
- 唯一遗留：不变量未固化 → F5。另有一处低效（非缺陷）：0x11 每次预留整帧 1048 B 而实发 ≤540 B，与既有 0x0A 一致，但更容易在 TX 环用满时触发 `kNoSpace` 重试。

### 2.2 所有读挂载点名的地方是否按非 0 结尾安全处理 —— 是，无 `strlen`/`%s` 越界

全仓检索 `kNtripMountCount`/`mounts()`/`mounts.names` 的读取点只有四处，全部显式带长度：

- 0x11 编码：`components/cellular/src/NtripTypes.cpp:263-279` 按 16 B 定宽 `memcpy` 语义拷贝，不做 C 字符串假设；
- Web：`main/modules/web/WebLogic.cpp:58-65` `boundedView()` 遇 `'\0'` 或边界即止，`:781` 再叠一层 `validNtripText(name, entry.size())`；
- 控制台：`main/modules/net/NetCmds.cpp:330-331` 只打印两个计数（`PRIu32`），**不打印名字**；
- OLED：无挂载点名读取点（全仓无命中）。
- 另：满 16 字符名参与建连也被覆盖（`test/cellular/TestNtripClient.cpp` 用 16 字符名生成 `GET /ABCDEFGHIJKLMNOP HTTP/1.1`），`makeNtripRequest`（`NtripClient.cpp:150-190`）以 `string_view` 拼接，无 `'\0'` 依赖。

### 2.3 源表解析边界 —— 全部正确

`components/cellular/src/NtripClient.cpp:258-283`：

- 恰好 16 字符：`line.size() > 16` 为假 → 存 16 B（`fill('\0')` 后被完整覆盖，无结尾 0）；17 字符 → 判过长跳过并计数，不写半截名；
- `;` 边界：`line.substr(0, line.find(';'))`，`find` 返回 `npos` 时取整行（超长名因此也能被判过长）；
- overflow 行：行缓冲 `std::array<char,32U> line_`（`NtripClient.hpp:231`），`lineOverflow_` 只影响 `ENDSOURCETABLE` 识别；因 `"STR;" + 16 = 20 < 32`，可见前缀必然 ≥ 实际名前 28 字节，故「前缀被截断但名字 ≤16」的矛盾状态不可达 —— 80 字符名测试验证了这一点；
- `count` 达 32 后继续计数：`tableMountCount_` 无条件递增（`:273`），只有入表被 `mounts_.count < 32` 拦住；`mounts_.count` 在表头结束时清零（`:244`、`:297`），`tableMountCount_`/`tableSkippedLong_` 在 `connect()`（`:168-169`）清零。因每次拉表都走 `stopNtrip()` + 新 `connect()`（`main/modules/net/NetModule.cpp:1026-1035`、`:1005-1017`），**不存在「同一连接内重试导致跳过计数重复累加」**（这一条我原以为是缺陷，实测被 `connect()` 清零排除）。
- `tableMountCount_` 语义 = 源表非空 `STR` 总条数（含过长、含超出 32 容量者），与报告 §1.1 一致；`mounts()` 返回 `first(count)`（`NtripClient.hpp:173-176`）。

### 2.4 `NetModule::readTable` 的内联与锁 —— 正确，但临界区偏重

- `main/modules/net/NetModule.hpp:320-341` 内联实现：`ticket==0 || rt_==nullptr → kLink`；锁内校验 `tableResultTicket == ticket` 后才回调拷贝，序号不符返回 `kLink`；`copy` 不返回值、不得阻塞（注释已写）。
- `fw::LockOps` 以 `const&` 形式接收调用点的临时量（`rtos::spinLockOps(data.mux)`），临时量生命周期覆盖整个调用表达式 → 安全；但引用参数 + 临时量是易错写法（若有人把 `lock` 存下来即悬垂），建议改成按值传 `fw::LockOps`（结构体只有 3 个指针）。
- 513 B 拷贝落在**调用者**栈上：Web 路径 513 B（F1）；BT 0x11 路径没有 513 B 局部（直接编码进 `nav.buffer`，回调上下文只有 24 B 的 `Payload`），因此「拷贝落在小栈任务上」只在 Web 路径成立。
- 临界区内容见 F4。

### 2.5 Web：为什么需要 base64，纯 JS 实现是否正确 —— 需要，且实现正确

- 为什么需要：`mounts` 走 JSON 数组时上限是 `kMaxJsonBytes = 1024`（`components/web_proto/include/web_proto/Writer.hpp:15`）。32 个普通 16 字符名只有约 621 B，但每个 `"` 或 `\` 要转义成 2 字节，最坏 `32×(16×2+2)+45 ≈ 1133 B` → 溢出后整帧 `len == 0`，前端只能显示错误。回退成 512 B 原始字节的标准 Base64 恒为 `4×ceil(512/3) = 684 B`，头尾合计约 730 B，稳定落在 1024 B 内。触发条件与报告 §1.4 一致（实测最坏值支持该判断）。
- 为什么纯 JS：`main/web/app/scripts/lint.mjs:41,57-58` 对 `src/core/**` 禁止 DOM 全局（`atob` 声明在 `lib.dom.d.ts`）——所以不能直接 `atob`。
- 正确性（`main/web/app/src/core/protocol.ts:288-325`）：
  - `text.length % 4 !== 0` → 拒绝；`(cPad && !dPad)` 拒绝；`((cPad || dPad) && i + 4 !== text.length)` 拒绝（填充只允许在末尾）；
  - 非法字符经 `BASE64.indexOf(...) < 0` 拒绝；`(a<<18)|(b<<12)|(c<<6)|d` 最大 `63<<18 ≈ 1.65e7`，无 32 位溢出；
  - 长度上界 `4*Math.ceil(512/3) = 684`；解码后 `bytes.length > 512 || %16 !== 0` 拒绝；
  - 按 16 B 切片后 `split("\0", 1)[0]` 正确表达「满 16 字符无结尾 0」，再用 `/^[!-~]+$/` 过滤空槽/非法字符 —— 与设备端 `validNtripText` 的可见字符集合（0x21..0x7E）等价（JS 字符编码 <0x80 时 `\u00XX == \xXX`，`decodeBase64` 只产出 0..255 的码元）。
  - 与旧行为兼容：`...(mounts && { mounts })` 使「缺失即省略」保持原样，空数组仍合法（`[]` 是真值）。
- Web 列表 32 项显示：`p4b-pages.test.ts` 用 32 个 16 字符名断言 `options.filter(o => mounts.includes(o))` 与输入顺序一致；提交产物一致性实测 —— `zcat main/web/ui/index.html.gz` 中同时含 `mounts_b64`、`Math.ceil(512/3)`、`mounts,32)`，说明 68,165 B 的 `index.html.gz` 不是陈旧产物。

### 2.6 测试缺口与 `frozen.sha256` 的两项改动 —— 见 F8、F2

`frozen.sha256` 的两项改动**范围正确**：只涉及 `GnssService.hpp`（第 25 行注释 `256 B → 1024 B`，与 `phone_protocol.md`/ADR 的 1024 B 一致）与 `phone_protocol.md`（0x11 上限 32 项 / 516 B / 16 字符 / 过长跳过）；哈希实测与文件一致；「改动文件 ∩ 冻结清单」交集恰为这两项，没有第三项漏更新。问题只在**谁改**（F2）。

## 3. 未验证 / 无法在只读审查中确认的项

- 栈余量（任务要求 4）：需要 `sys tasks` 实机读数；本报告的 +505 B / −244 B 均为静态推算。
- 堆水位（HIL-3）、真实 caster 的 32 挂载点与 16 字符名（HIL-1/HIL-2）：`NOT_RUN`。
- 报告 §3 的门禁结果（10 变体零告警、180 用例、ASan/UBSan）为转述实现方结果，本次审查未重跑（按任务要求不构建）。
- `clang-tidy` 全仓存量 `FAIL`：报告已声明「改动行 0 新增」，未复核。

## 4. 建议的合并前动作

1. 回退 `docs/frozen.sha256` 两行，交由 Architect 重算（F2）。
2. 修订报告 §2 的栈账目（+505 B）与 §6 结论，栈要求与 HIL-4 绑定（F1、F3）。
3. 二选一：把 `BtLinkModule` 的 0x11 编码移出临界区（F4），或在 `NetModule::readTable` 注释里明确允许锁内 540 B 编码。
4. 低成本补强：`NavGsvReply.hpp` 的三条不变量注释 + 断言（F5）、`kMountpointReplyLen` 改名（F7）、三条测试缺口（F8）。

FINISHED
