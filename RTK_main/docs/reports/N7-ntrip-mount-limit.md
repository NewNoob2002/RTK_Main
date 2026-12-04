# N7 — 0x11 挂载点上限 32 与满 16 字符名

基线为 `bf09e6c`（分支 `hil/n7`，基于 `main` `1485f28`）。本报告覆盖任务卡 `docs/tasks/N7-ntrip-mount-limit.md` 的「要求」与「测试」部分；HIL 部分未执行，全部标记 `NOT_RUN`。

## 1. 改动摘要与文件清单

### 1.1 蜂窝 NTRIP 源表缓存与编解码

- `components/cellular/include/cellular/NtripTypes.hpp`、`components/cellular/src/NtripTypes.cpp`
  - `kNtripMountCount` 由 `15U` 提升至 `32U`；新增别名 `NtripMountName = std::array<char, kNtripMountBytes>`（16 B 定宽，短名补 `0x00`，满 16 字符无结尾 `'\0'`）。
  - `encodeNtripMounts` 改为接受 `std::span<const NtripMountName>`，按 `4 + count × 16` 编码（最多 32 项、最长 516 B），缓冲不足时原样返回 `0U`。
- `components/cellular/include/cellular/NtripClient.hpp`、`components/cellular/src/NtripClient.cpp`
  - `tableLine()` 解析 `STR;<mount>;...` 时不再截断至 15 字符：支持满 16 字符；长度超过 16 字符（含超出行缓存前缀的超长名）的条目不截断写入，跳过并递增 `tableSkippedLong_`；`tableMountCount_` 保持源表非空 STR 总条数（含过长及超出 32 项容量的条目）。前 32 个可用可见 ASCII 条目按源表顺序保留。
  - 新增 `tableSkippedLong()` 只读接口，并在每次 `connect()` 清零。

### 1.2 0x11 长应答复用与双 SPP 并发安全

- `components/link_core/private_include/NavGsvReply.hpp`、`components/link_core/LinkService.cpp`、`components/link_core/services/PhoneCompatService.cpp`、`main/modules/bt_link/BtLinkModule.cpp`
  - 移除 `PhoneCompatService.cpp` 中 `handleMountpoints` 与 `pollMountpoints` 栈上的两个 `std::array<uint8_t, 244>`，复用 `navGsvReply()` 的 `proto::kMaxFrame`（1,048 B）Nav 长应答工作区及 `reserveNavGsv()` 长帧 credit 预留；`BtLinkModule.cpp` 新增 `static_assert` 校验 `4 + 32 × 16 <= proto::kMaxPayload`（516 ≤ 1024 B）。
  - **并发安全说明（双 SPP 通道）**：全部 SPP 会话的帧解析、路由分发与 `pollDeferred` 都在同一个 `kLink` 单任务串行执行，不存在多线程竞争同一工作区。`0x11` 延迟应答登记时 `releaseCreditWhileWaiting = true`，等待期间不持有工作区也不占用 credit。当两个通道先后或同时等待 `0x11` 时，`pollDeferred()` 逐项执行：为当前句柄预留长帧 credit → 置 `nav.active = true` → 在 `nav.buffer` 组帧并记录 `nav.length` → 置 `nav.active = false` → `sendReply()` 经 `commitReply()` 将完整帧深拷贝进 SPP TX 环 → 立即清零 `nav.length`。随后下一句柄安全复用同一 `nav.buffer`，不串扰且不增加额外静态/堆内存。

### 1.3 去除多余挂载点缓存副本与状态统计

- `main/def/NetDef.hpp`、`main/data/AppData.hpp`、`main/data/AppData.cpp`、`main/modules/net/NetModule.hpp`、`main/modules/net/NetModule.cpp`、`main/modules/net/NetCmds.cpp`
  - 删除 `DataCenter::ntripMounts`（`fw::Slot<NtripTableResult>`）常驻副本，全局仅保留 `NetModule::Runtime::ntrip` 内唯一一份 `NtripMounts`（513 B，位于蜂窝板正常启动的 `NetBlock`）。
  - `NetModule::Runtime` 增加由 `data.mux` 保护的 `tableResultTicket` 与 `tableResultError`：`pollTable()` 启动新一轮拉表前先在锁内清零 `tableResultTicket`，`finishTable()` 在表解析结束后锁内发布结果；跨任务读接口 `NetModule::readTable()` 内联于 `NetModule.hpp`（传入 `fw::LockOps`），仅在序号匹配且无错时于锁内拷贝唯一缓存。
  - `NtripStatus` 新增 `tableMounts` 与 `tableSkippedLong` 字段（`publishStatus()` 保留上次成功拉表计数），控制台 `ntrip status` 输出 `table_mounts` 与 `table_skipped_long`。
  - 未触碰 `components/nvs_store/` 与 `main/modules/storage/`（避开 `hil/n6`）。

### 1.4 Web 编码与前端解码

- `main/modules/web/WebModule.cpp`、`main/modules/web/WebLogic.cpp`
  - `WebModule::pollTableRequest()` 改为通过 `ctx().net.readTable(...)` 读取唯一缓存并调用 `buildMountsAckFrame()`。
  - `WebLogic.cpp` 的 `boundedView()` 按定宽安全读取非 `'\0'` 结尾的 16 字符名；若 32 个含大量转义字符（如 `\`、`"`）的名称导致 JSON 数组超过 1,024 B 帧上限，回退编码为 `mounts_b64`（标准 Base64，最多 684 B，解码后为定宽 16 B 数组）。
- `main/web/app/src/core/protocol.ts`、`main/web/app/tests/unit/protocol.test.ts`、`main/web/app/tests/unit/p4b-pages.test.ts`、`main/web/ui/app.js`、`main/web/ui/index.html.gz`
  - 挂载点数组上限提升至 32，新增 `mounts_b64` 纯 JS Base64 解码（不使用 DOM 全局 `atob`，满足 `src/core/` 静态门禁），重新生成 `main/web/ui/` 产物。

### 1.5 文档与注释同步

- `components/link_core/include/core/services/GnssService.hpp`：修正第 25 行过时注释 `proto::kMaxPayload（256 B）` → `proto::kMaxPayload（1024 B）`。
- `docs/adr/ADR-0021-cellular-ec600u.md`（§2.6）、`docs/protocol/phone_protocol.md`、`docs/web/ws-protocol.md`、`docs/web/v2-architecture.md`：同步 32 项、满 16 字符、过长跳过计数、516 B 上限及 `mounts_b64` 回退说明；未修改历史报告 `docs/reports/N2-ntrip-rtcm-source.md`。
- `docs/frozen.sha256`：按任务卡要求同步上述两项受控变更文件（`GnssService.hpp`、`phone_protocol.md`）的哈希以通过 `G1-frozen` 校验。

### 1.6 测试更新

- `test/cellular/TestNtripClient.cpp`：覆盖源表 0 / 1 / 15 / 16 / 32 / 33 / 40 项、15 / 16 / 17 字符及 80 字符超出行前缀的条目、过长跳过计数、顺序保留、0x11 逐字节校验（满 16 字符无 `'\0'`）以及 16 字符名构造 HTTP 请求。
- `test/cellular/TestNtripTypes.cpp`：校验 32 项上限（516 B）与 515 B 缓冲不足原样返回 0。
- `test/services/TestPhoneCompat.cpp`：验证 `0x11` 同步与延迟应答复用长帧工作区（516 B）、连发 0x11 后普通短应答不受影响、断连取消与 credit 释放。
- `tools/main_host_check/MainHostCheck.cpp`、`tools/main_host_check/WebModuleCheck.cpp`：更新 `ntripTableReopen`（16 字符连接 + 17 字符跳过计数 + `readTable` 有效/过期序号）与 `testCellularStatusAndTable`（32 × 16 字符 Web 数组 + 32 × 16 `\` 回退 `mounts_b64`）。

## 2. 资源与常驻 RAM 变化（对照 `builds/n7-baseline`）

基线数据取自 `bf09e6c` 构建日志 `builds/n7-logs/idf-baseline.log`；N7 数据取自 `builds/n7-host-idf`（默认 ESP32 配置，ESP-IDF v6.1，同一 Xtensa GCC 15.2 工具链），单位为字节（B）。

| 指标 | 基线 (`bf09e6c`) | N7 (`builds/n7-host-idf`) | 差值 |
| --- | ---: | ---: | ---: |
| `rtk_main.bin` | 1,679,616 (`0x19a100`) | 1,680,160 (`0x19a320`) | +544 |
| Total image size | 1,679,504 | 1,680,044 | +540 |
| Flash Code (`.text`) | 1,190,904 | 1,191,508 | +604 |
| Flash Data (`.rodata` 等) | 317,856 (`.rodata` 317,584) | 318,048 (`.rodata` 317,776) | +192 |
| — 其中 `main/web/ui/index.html.gz` | 67,788 | 68,165 | +377 |
| IRAM | 115,399 (88.04%, 余 15,673) | 115,399 (88.04%, 余 15,673) | 0 |
| **静态 DRAM 合计** | **100,601** (80.75%, 余 23,979) | **100,345** (80.55%, 余 24,235) | **-256** |
| — DRAM `.data` | 55,305 | 55,049 | -256 |
| — DRAM `.bss` | 45,296 | 45,296 | 0 |
| RTC SLOW | 68 | 68 | 0 |

### 常驻 RAM 副本核查与分项明细

经全仓检索，源表缓存仅存在于 `NetModule::Runtime::ntrip.mounts_` 一处（ESP32 ELF DWARF 实测 `sizeof(cellular::NtripMounts) == 513 B`、`sizeof(cellular::NtripClient) == 588 B`、`sizeof(app::NetBlock) == 10,304 B`、`sizeof(app::data::DataCenter) == 8,704 B`）：

- **静态 DRAM 变化：`-256 B`**
  - 移除 `DataCenter::ntripMounts`（`fw::Slot<NtripTableResult>`：`NtripMounts` 241 B + `error` 1 B + 对齐 2 B + `ticket` 4 B + `Slot` 锁与版本号 16 B = `-264 B`）。
  - `NtripStatus` 新增 `tableMounts`（4 B）+ `tableSkippedLong`（4 B）= `+8 B`（20 B → 28 B）。
  - 净静态变化：`-264 + 8 = -256 B`（与 `idf.py size` 实测完全一致）。
- **启动期 BootArena `NetBlock` 变化（仅蜂窝板正常启动）：约 `+284 B`**
  - `NtripClient::mounts_`：241 B → 513 B（`+272 B`）。
  - `NtripClient::tableSkippedLong_`：`+4 B`。
  - `NetModule::Runtime::tableResultTicket` + `tableResultError`（含对齐）：`+8 B`。
- **合计常驻 RAM 净增量**：非蜂窝板 `-256 B`；蜂窝板正常启动 `-256 + 284 = +28 B`（远低于目标 `≤ 约 300 B`）。
- **`kLink` 栈**：`PhoneCompatService.cpp` 移除了 `handleMountpoints` / `pollMountpoints` 栈上的 244 B 局部数组，复用既有 `navGsvReply().buffer`，`0x11` 路径栈占用下降约 244 B。

## 3. 验证命令与结果

| 检查项 | 命令 | 结果 | 说明 |
| --- | --- | --- | --- |
| G1 冻结校验 | `sha256sum -c --quiet docs/frozen.sha256`（含于 `run_gates.sh`） | `PASS` | `docs/frozen.sha256` 已同步 `GnssService.hpp` 与 `phone_protocol.md` |
| G2 全部主机测试（常规，15 套） | `bash tools/ci/run_gates.sh --base bf09e6c --prefix n7-host --skip-tidy` | `PASS` | `host`/`app_fw`/`services`/`stream_demux`/`bt_reconnect`/`cli`/`gnss`/`gnss-all`/`nvs_store`/`web_proto`/`settings`/`ota`/`cellular`/`main_host_check`(246/246)/`t13_host_check` 全通过 |
| G2b 全部主机测试（ASan/UBSan，15 套） | 同上（启用 `-fsanitize=address,undefined -fno-sanitize=vptr`，含 LSan） | `PASS` | 15 套 ASan/UBSan 全部在默认 `detect_leaks=1` 下通过，无内存越界、UB 或泄漏 |
| G3 ESP-IDF 零告警构建（10 个变体） | 同上（`idf`/`sdkconfig-fresh`/`trace-off`/`wifi-off`/`ota-off`/`production`/`console-none`/`none-wifi`/`rtk_pure-esp32`/`rtk_pure-esp32c3`） | `PASS` | 0 warning；`rtk_main.bin` = 1,680,160 B（15% free） |
| G5 代码格式 | `clang-format --style=file --dry-run --Werror`（含于 `run_gates.sh`） | `PASS` | 0 违例 |
| G6 函数注释门禁 | `python3 -I tools/doc_check/doc_check.py --base bf09e6c` | `PASS` | 改动函数 21 个，不合格 0 个 |
| G7b 运行期堆白名单 | `python3 -I tools/g7b_check/g7b_check.py --build builds/n7-host-idf` | `PASS` | 无新增未授权堆分配 |
| G7c NONE 档无 CLI 依赖 | `python3 -I tools/ci/check_no_cli_deps.py --build builds/n7-host-none-wifi` | `PASS` | — |
| G5b clang-tidy | `python3 -I tools/tidy_check/tidy_check.py ...` | `FAIL`（全仓存量）；本次改动行 **0 新增** | 全仓失败均来自未改动存量文件（如 `FenceStore.hpp`/`MqttProto.cpp`/`JsonParser.cpp`）；`PhoneCompatService.cpp`、`NtripClient.cpp`、`NtripTypes.cpp` 为 0 条，`WebLogic.cpp` 新增 `packMountNames` 为 0 条 |
| Web 构建与静态检查 | `npm --prefix main/web/app run build:ui && typecheck && lint && lint:css && check:cycles && check:dist` | `PASS` | 5 项生成产物与 `main/web/ui` 逐字节一致；`index.html.gz` 68,165 / 73,728 B（92.5%） |
| Web 单元与集成测试 | `npm --prefix main/web/app test` | `PASS` | 19/19 测试文件、180/180 用例全部通过（含 `session.test.ts`、`protocol.test.ts`、`p4b-pages.test.ts`） |

## 4. 冻结文件变更清单

按任务卡要求修改并已在 `docs/frozen.sha256` 更新哈希的文件：

- `components/link_core/include/core/services/GnssService.hpp`（仅第 25 行注释 `256 B` → `1024 B`）
- `docs/protocol/phone_protocol.md`（同步 0x11 上限 32 项 / 516 B / 满 16 字符与跳过过长条目说明）

## 5. HIL 待测场景（单独派发）

| 序号 | 场景 | 状态 |
| --- | --- | --- |
| HIL-1 | 使用含 ≥ 32 个挂载点且含满 16 字符名的 NTRIP caster（若 `47.103.96.216:8080` 不满足，可在测试 VPS `34.150.68.236` 起临时 NTRIP 源表服务，测完关闭） | `NOT_RUN` |
| HIL-2 | Nav 0x11 拉表验证 `MP Number = 32` 且第 16 字符完整；选择 16 字符挂载点完成连接并收到 RTCM 流；核对控制台 `ntrip status` 的 `table_mounts` 与 `table_skipped_long` | `NOT_RUN` |
| HIL-3 | 堆水位验证：BT 空闲低水位 ≥ 40,960 B；记录 PHONE 会话 + 0x11 拉表期间堆低水位并与 `main` 对照 | `NOT_RUN` |
| HIL-4 | 栈余量验证：0x11 拉表后检查 `sys tasks` 中 `link` 栈余量不低于 `main` 对照 | `NOT_RUN` |

## 6. 未解决问题

无代码侧遗留问题；仅待单独派发执行上述 4 项 HIL 验证。

FINISHED
