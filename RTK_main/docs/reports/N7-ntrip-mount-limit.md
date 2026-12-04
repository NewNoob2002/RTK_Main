# N7 — 0x11 挂载点上限 32 与满 16 字符名

基线为 `bf09e6c`（分支 `hil/n7`，基于 `main` `1485f28`）。本报告覆盖任务卡 `docs/tasks/N7-ntrip-mount-limit.md` 的「要求」与「测试」部分及终审修复；HIL 部分未执行，全部标记 `NOT_RUN`。

## 1. 改动摘要与文件清单

### 1.1 蜂窝 NTRIP 源表缓存与编解码

- `components/cellular/include/cellular/NtripTypes.hpp`、`components/cellular/src/NtripTypes.cpp`
  - `kNtripMountCount` 由 `15U` 提升至 `32U`；新增别名 `NtripMountName = std::array<char, kNtripMountBytes>`（16 B 定宽，短名补 `0x00`，满 16 字符无结尾 `'\0'`）。
  - `encodeNtripMounts` 改为接受 `std::span<const NtripMountName>`，按 `4 + count × 16` 编码（最多 32 项、最长 516 B），缓冲不足时原样返回 `0U`。
- `components/cellular/include/cellular/NtripClient.hpp`、`components/cellular/src/NtripClient.cpp`
  - `tableLine()` 解析 `STR;<mount>;...` 时不再截断至 15 字符：支持满 16 字符；长度超过 16 字符（含超出行缓存前缀的超长名）的条目不截断写入，跳过并递增 `tableSkippedLong_`；名称含空白或不可见字符的条目跳过并单独递增 `tableSkippedInvalid_`；`tableMountCount_` 保持源表非空 STR 总条数（含过长、含非可见字符及超出 32 项容量的条目）。前 32 个可用可见 ASCII 条目按源表顺序保留。
  - 新增 `tableSkippedLong()` 与 `tableSkippedInvalid()` 只读接口，并在每次 `connect()` 清零。

### 1.2 0x11 长应答复用、兜底与双 SPP 并发安全

- `components/link_core/private_include/NavGsvReply.hpp`、`components/link_core/LinkService.cpp`、`components/link_core/services/PhoneCompatService.cpp`、`main/modules/bt_link/BtLinkModule.cpp`
  - 移除 `PhoneCompatService.cpp` 中 `handleMountpoints` 与 `pollMountpoints` 栈上的两个 `std::array<uint8_t, 244>`，复用 `navGsvReply()` 的 `proto::kMaxFrame`（1,048 B）Nav 长应答工作区及 `reserveNavGsv()` 长帧 credit 预留；`kMountpointReplyLen` 更名为 `kMountpointHeaderBytes`（4 B）；`BtLinkModule.cpp` 新增 `static_assert` 校验 `4 + 32 × 16 <= proto::kMaxPayload`（516 ≤ 1024 B）。
  - **并发安全与不变量固化**：`NavGsvReply.hpp` 以注释固化三条不变量（① 仅 `kLink` 单任务访问，纯组件不引入 FreeRTOS 头；② 仅在单次 `dispatchPending` / `pollDeferred` 同步借出，借出前 `LinkService.cpp` 经 `assert(!nav.active)` 防嵌套；③ `sendReply()` 经 `commitReply()` 将帧深拷贝进每会话 SPP TX 环后立即清零 `length`，之后下一消息或另一 SPP 通道即可安全复用）。
  - **`!nav.reserve` 容量不足兜底**：无长帧工作区（仅 256 B 短负载缓冲）且源表编码长度超出容量时，`BtLinkModule::pollNtripMounts` 回退为 4 B 空表 `[1, 0, 0, 0]` 并释放 `table_waiters_`，`PhoneCompatService::buildMountpoints` 对超容长度亦回退 4 B 空表并结束延迟应答，杜绝永久挂起。

### 1.3 去除多余挂载点缓存副本与状态统计

- `main/def/NetDef.hpp`、`main/data/AppData.hpp`、`main/data/AppData.cpp`、`main/modules/net/NetModule.hpp`、`main/modules/net/NetModule.cpp`、`main/modules/net/NetCmds.cpp`
  - 删除 `DataCenter::ntripMounts`（`fw::Slot<NtripTableResult>`）常驻副本，蜂窝源表解析缓存全局仅保留 `NetModule::Runtime::ntrip` 内唯一一份 `NtripMounts`（513 B，位于蜂窝板正常启动的 `NetBlock`）。
  - `NetModule::Runtime` 增加由 `data.mux` 保护的 `tableResultTicket` 与 `tableResultError`：`pollTable()` 启动新一轮拉表前先在锁内清零 `tableResultTicket`，`finishTable()` 在表解析结束后锁内发布结果；跨任务读接口 `NetModule::readTable()` 内联于 `NetModule.hpp`（按值接收 `fw::LockOps`），仅在序号匹配且无错时于锁内访问唯一缓存。BT 0x11 路径在锁内直接执行至多 516 B 的定宽字节拷贝编码（微秒级、无阻塞/无分配），以换取不在 `kLink` 小栈上再放 513 B 快照副本，已在 `NetModule.hpp` 与 `BtLinkModule.cpp` 注释写明该取舍。
  - `NtripStatus` 新增 `tableMounts`、`tableSkippedLong`、`tableSkippedInvalid` 字段（`publishStatus()` 保留上次成功拉表计数），控制台 `ntrip status` 输出 `table_mounts`、`table_skipped_long`、`table_skipped_invalid`。
  - 未触碰 `components/nvs_store/` 与 `main/modules/storage/`（避开 `hil/n6`）。

### 1.4 Web 编码与前端解码

- `main/modules/web/WebModule.hpp`、`main/modules/web/WebModule.cpp`、`main/modules/web/WebLogic.cpp`
  - 将 Web 拉表快照移至 `WebModule::Runtime::scratchMounts`（仅 `kWifiConfig` 模式从 `BootArena` 一次性分配，零静态 DRAM、零蓝牙模式 RAM、零 `kLink` 栈占用）。
  - `WebLogic::buildMountsAckFrame()` 改为通过 `beginArray("mounts")` / `writeString("", name)` / `endArray()` 边校验边写入，移除栈上 `std::array<std::string_view, 32>`（256 B）；`boundedView()` 按定宽安全读取非 `'\0'` 结尾的 16 字符名；若 32 个含大量转义字符（如 `\`、`"`）的名称导致 JSON 数组超过 1,024 B 帧上限，回退编码为 `mounts_b64`（标准 Base64，最多 684 B，解码后为定宽 16 B 数组）。
- `main/web/app/src/core/protocol.ts`、`main/web/app/tests/unit/protocol.test.ts`、`main/web/app/tests/unit/p4b-pages.test.ts`、`main/web/ui/app.js`、`main/web/ui/index.html.gz`
  - 挂载点数组上限提升至 32，新增 `mounts_b64` 纯 JS Base64 解码（不使用 DOM 全局 `atob`，满足 `src/core/` 静态门禁），重新生成 `main/web/ui/` 产物。

### 1.5 文档与注释同步

- `components/link_core/include/core/services/GnssService.hpp`：修正第 25 行过时注释 `proto::kMaxPayload（256 B）` → `proto::kMaxPayload（1024 B）`。
- `docs/adr/ADR-0021-cellular-ec600u.md`（§2.6）、`docs/protocol/phone_protocol.md`、`docs/web/ws-protocol.md`、`docs/web/v2-architecture.md`：同步 32 项、满 16 字符、过长跳过计数、516 B 上限及 `mounts_b64` 回退说明；未修改历史报告 `docs/reports/N2-ntrip-rtcm-source.md`。
- `docs/frozen.sha256`：同步上述两项任务内受控变更文件（`GnssService.hpp`、`phone_protocol.md`）的哈希，**经 Architect 验收**。

### 1.6 测试更新

- `test/cellular/TestNtripClient.cpp`：覆盖源表 0 / 1 / 15 / 16 / 32 / 33 / 40 项、15 / 16 / 17 字符及 80 字符超出行前缀的条目、过长跳过计数、不可见/空白字符跳过计数（`STR;AB CD;x`、`STR;BAD\x7f;x`）与清零、顺序保留、0x11 逐字节校验（满 16 字符无 `'\0'`）以及 16 字符名构造 HTTP 请求。
- `test/cellular/TestNtripTypes.cpp`：校验 32 项上限（516 B）与 515 B 缓冲不足原样返回 0。
- `test/services/TestPhoneCompat.cpp`：验证 `0x11` 同步与延迟应答复用长帧工作区（516 B）、连发 0x11 后普通短应答不受影响、断连取消与 credit 释放，以及 `!nav.reserve` 构型下超容回退 4 B 空表并完成延迟应答。
- `tools/main_host_check/MainHostCheck.cpp`、`tools/main_host_check/WebModuleCheck.cpp`：更新 `phoneNtripTable`（验证 `!nav.reserve` 下 16 项源表回 4 B 空表且后续单条表恢复正常）、`ntripTableReopen`（16 字符连接 + 17 字符跳过 + 非法字符跳过 + 在途二次 `requestTable()` 返回同一序号 + `readTable` 有效/过期序号）与 `testCellularStatusAndTable`（32 × 16 字符 Web 数组 + 32 × 16 `\` 回退 `mounts_b64`）。
- `main/web/app/tests/unit/protocol.test.ts`：覆盖 32 项、33 项截断、`mounts_b64` 满 32 项转义回退、单条补零、32 项全空槽（`32×16` 个 `0x00`）返回 `[]` 以及非法 Base64 拒绝。

## 2. 资源、常驻 RAM 与 `kLink` 栈账目（对照 `builds/n7-baseline`）

基线数据取自 `bf09e6c` 构建日志 `builds/n7-logs/idf-baseline.log`；N7 数据取自 `builds/n7-host-idf`（默认 ESP32 配置，ESP-IDF v6.1，同一 Xtensa GCC 15.2 工具链），单位为字节（B）。

| 指标 | 基线 (`bf09e6c`) | N7 终审修复后 (`builds/n7-host-idf`) | 差值 |
| --- | ---: | ---: | ---: |
| `rtk_main.bin` | 1,679,616 (`0x19a100`) | 1,680,528 (`0x19a490`) | +912 |
| Total image size | 1,679,504 | 1,680,404 | +900 |
| Flash Code (`.text`) | 1,190,904 | 1,191,676 | +772 |
| Flash Data (`.rodata` 等) | 317,856 (`.rodata` 317,584) | 318,240 (`.rodata` 317,968) | +384 |
| — 其中 `main/web/ui/index.html.gz` | 67,788 | 68,165 | +377 |
| IRAM | 115,399 (88.04%, 余 15,673) | 115,399 (88.04%, 余 15,673) | 0 |
| **静态 DRAM 合计** | **100,601** (80.75%, 余 23,979) | **100,345** (80.55%, 余 24,235) | **-256** |
| — DRAM `.data` | 55,305 | 55,049 | -256 |
| — DRAM `.bss` | 45,296 | 45,296 | 0 |
| RTC SLOW | 68 | 68 | 0 |

### 常驻 RAM 分项账目（ESP32 ELF DWARF 实测）

`sizeof(cellular::NtripMounts) == 513 B`、`sizeof(cellular::NtripClient) == 592 B`、`sizeof(app::NetBlock) == 10,304 B`、`sizeof(app::data::DataCenter) == 8,704 B`、`sizeof(app::WebModule::Runtime) == 5,612 B`（基线 5,096 B，+516 B）：

- **静态 DRAM 变化：`-256 B`**
  - 移除 `DataCenter::ntripMounts`（`fw::Slot<NtripTableResult>`：`-264 B`）；`NtripStatus` 由 20 B 增至 32 B（`tableMounts` + `tableSkippedLong` + `tableSkippedInvalid`，受结构对齐影响在 `DataCenter` 内净占 `+8 B`）。净静态变化 `-256 B`，与 `idf.py size` 完全一致。
- **蓝牙正常模式常驻 RAM（蜂窝板分配 `NetBlock`，不分配 `WebModule::Runtime`）**：
  - `NetBlock` 增量约 `+284 B`（`NtripMounts` 241 → 513 B 即 +272 B、`tableSkippedLong_` +4 B、`tableSkippedInvalid_` +4 B、`tableResultTicket/Error` 落在对齐余量内）。
  - 静态 DRAM `-256 B` + `NetBlock` 约 `+284 B` ≈ **`+28 B`**（非蜂窝板为 **`-256 B`**），满足任务卡 ≤ 约 300 B 目标。
- **Wi-Fi 配网模式常驻 RAM（额外从 `BootArena` 分配 `WebModule::Runtime`、不启动蓝牙协议栈）**：
  - `WebModule::Runtime::scratchMounts` 新增 **`+516 B`**（513 B + 3 B 对齐），Wi-Fi 模式合计较基线约 `+544 B`，仅在配网模式下存在，已通过 `boot_alloc_check` 全部变体校验。

### `kLink` 栈账目（静态局部对象变化，实机高水位待 HIL-4 实测）

| 路径 | 基线 (`bf09e6c`) 局部栈占用 | 首轮 N7 | 终审修复后 | 较基线差值 |
| --- | ---: | ---: | ---: | ---: |
| BT `0x11`（`handleMountpoints` / `pollMountpoints` + `BtLinkModule::pollNtripMounts`） | 244 B（`std::array<uint8_t, 244>`） | 0 B（复用 `navGsvReply().buffer`，锁内直接编码） | 0 B | **-244 B** |
| Web 拉表（`WebModule::pollTableRequest` + `WebLogic::buildMountsAckFrame`，不含既有 `JsonWriter`） | 368 B（`NtripTableResult` 248 B + `std::array<string_view, 15>` 120 B） | 769 B（`NtripMounts` 513 B + `std::array<string_view, 32>` 256 B） | 0 B（快照迁至 `WebModule::Runtime::scratchMounts`，`JsonWriter` 边遍历边写） | **-368 B**（较首轮 N7 **-769 B**） |

## 3. 验证命令与结果

| 检查项 | 命令 | 结果 | 说明 |
| --- | --- | --- | --- |
| G1 冻结校验 | `sha256sum -c --quiet docs/frozen.sha256`（含于 `run_gates.sh`） | `PASS` | 仅含经 Architect 验收的两项哈希更新；终审修复未改动任何冻结文件 |
| G2 全部主机测试（常规，15 套） | `bash tools/ci/run_gates.sh --base bf09e6c --prefix n7-host --skip-tidy` | `PASS` | `host`/`app_fw`/`services`/`stream_demux`/`bt_reconnect`/`cli`/`gnss`/`gnss-all`/`nvs_store`/`web_proto`/`settings`/`ota`/`cellular`/`main_host_check`(246/246)/`t13_host_check` 全通过 |
| G2b 全部主机测试（ASan/UBSan，15 套） | 同上（`-fsanitize=address,undefined -fno-sanitize=vptr`，含默认 LSan） | `PASS` | 15 套 ASan/UBSan 在默认 `detect_leaks=1` 下全部通过 |
| G3 ESP-IDF 零告警构建（10 个变体） | 同上（默认 `idf`、`sdkconfig-fresh`、`trace-off`、`wifi-off`、`ota-off`、`production`、`console-none`、`none-wifi`、`rtk_pure-esp32`/`esp32c3`） | `PASS` | 0 warning；`rtk_main.bin` = 1,680,528 B（15% free） |
| G5 代码格式 | `clang-format --style=file --dry-run --Werror`（含于 `run_gates.sh`） | `PASS` | 0 违例 |
| G6 函数注释门禁 | `python3 -I tools/doc_check/doc_check.py --base bf09e6c` | `PASS` | 改动函数全部合格（0 不合格） |
| G7b 运行期堆白名单 | `python3 -I tools/g7b_check/g7b_check.py --build builds/n7-host-idf` | `PASS` | 无新增未授权堆分配 |
| G7c NONE 档无 CLI 依赖 | `python3 -I tools/ci/check_no_cli_deps.py --build builds/n7-host-none-wifi` | `PASS` | — |
| Web 静态检查与构建校验 | `npm --prefix main/web/app run typecheck && lint && lint:css && check:cycles && check:dist` | `PASS` | 5 项生成产物与 `main/web/ui` 逐字节一致；`index.html.gz` 68,165 / 73,728 B（92.5%） |
| Web 单元与集成测试 | `npm --prefix main/web/app test` | `PASS` | 19/19 测试文件、180/180 用例全部通过（含 `session.test.ts`、`protocol.test.ts`、`p4b-pages.test.ts`） |

## 4. 冻结文件变更清单（经 Architect 验收）

下列两项按任务卡要求修改并已在 `docs/frozen.sha256` 更新哈希，**经 Architect 核对并验收接受**；终审修复未再修改任何冻结文件：

- `components/link_core/include/core/services/GnssService.hpp`（仅第 25 行注释 `256 B` → `1024 B`）
- `docs/protocol/phone_protocol.md`（同步 0x11 上限 32 项 / 516 B / 满 16 字符与跳过过长条目说明）

## 5. HIL 待测场景（单独派发）

| 序号 | 场景 | 状态 |
| --- | --- | --- |
| HIL-1 | 使用含 ≥ 32 个挂载点且含满 16 字符名的 NTRIP caster（若 `47.103.96.216:8080` 不满足，可在测试 VPS `34.150.68.236` 起临时 NTRIP 源表服务，测完关闭） | `NOT_RUN` |
| HIL-2 | Nav 0x11 拉表验证 `MP Number = 32` 且第 16 字符完整；选择 16 字符挂载点完成连接并收到 RTCM 流；核对控制台 `ntrip status` 的 `table_mounts`、`table_skipped_long`、`table_skipped_invalid` | `NOT_RUN` |
| HIL-3 | 堆水位验证：BT 空闲低水位 ≥ 40,960 B；记录 PHONE 会话 + 0x11 拉表期间堆低水位并与 `main` 对照 | `NOT_RUN` |
| HIL-4 | 栈余量验证：0x11 拉表后（蓝牙模式）及 Web 拉表后（Wi-Fi 配网模式）检查 `sys tasks` 中 `link` 栈余量不低于 `main` 对照 | `NOT_RUN` |

## 6. 未解决问题

代码侧未发现功能缺陷；栈要求（含 0x11 与 Web 拉表路径的 `kLink` 实机余量）随 HIL-4 待测，其余 HIL-1~3 待单独派发验证。

## 7. 终审修复

DeepSeek 只读初审（`docs/reports/N7-deepseek-review.md`）结论为 **Request changes**（指出 3 项 Medium、3 项 Low、2 项 Nit；确认核心代码无功能缺陷）。经 Architect 核实后按下列逐条处置完成修复：

| 初审项 | 严重度 | Architect 处置与落地结果 |
| --- | --- | --- |
| F1 | Medium | **已修复**：将 Web 拉表 513 B `NtripMounts` 快照移至 `WebModule::Runtime::scratchMounts`（`BootArena`），`WebLogic::buildMountsAckFrame` 改为直接 `beginArray`/`writeString`/`endArray` 边校验边写，去除 256 B `std::array<string_view, 32>` 局部数组；§2 已更新 `kLink` 栈与常驻 RAM 新账目。 |
| F2 | Medium | **经 Architect 验收接受**：Architect 已核对 `docs/frozen.sha256` 两行哈希正确且仅限任务内改动，不回退，于 §1.5 与 §4 注明“经 Architect 验收”。 |
| F3 | Medium | **已修复**：§6 改为“栈要求随 HIL-4 待测”，§2 补齐 BT 与 Web 两条路径的栈账目，HIL-4 增加 Web 拉表观测点。 |
| F4 | Low | **保留设计并补注释**：BT 0x11 路径维持在自旋锁内直接拷贝编码（至多 516 B、微秒级），以换取不在 `kLink` 小栈上再放 513 B 快照副本；已在 `NetModule.hpp`（并将 `fw::LockOps` 改为按值传递）与 `BtLinkModule.cpp` 注释写明此取舍。 |
| F5 | Low | **已修复**：在 `NavGsvReply.hpp` 注释固化三条不变量（仅 `kLink` 访问、同步借出不嵌套、`sendReply` 深拷贝后清零 `length`），并在 `LinkService.cpp` 借出前添加 `assert(!nav.active)`（`link_core` 为纯组件不引入 FreeRTOS 头，线程归属由注释与单任务架构约束）。 |
| F6 | Low | **已修复**：`PhoneCompatService::buildMountpoints` 与 `BtLinkModule::pollNtripMounts` 在 `!nav.reserve` 容量不足时统一回退 4 B 空表 `[1, 0, 0, 0]` 并完成延迟应答；在 `TestPhoneCompat.cpp` 与 `MainHostCheck.cpp` 补充主机测试验证不挂起且后续请求正常。 |
| F7 | Nit | **已修复**：`kMountpointReplyLen` 更名为 `kMountpointHeaderBytes` 并同步注释。 |
| F8 | Nit | **已修复**：① `NtripClient` 新增 `tableSkippedInvalid_` 单独统计含空白/不可见字符的跳过条目，控制台 `ntrip status` 新增 `table_skipped_invalid`，`TestNtripClient.cpp` 与 `MainHostCheck.cpp` 补齐测试；② `protocol.test.ts` 新增 32 项全空槽 Base64 用例；③ `MainHostCheck.cpp` 新增表请求在途二次调用 `requestTable()` 返回同一序号的断言。 |

FINISHED
