# N8 — Nav LTE 页首查预热与缩短首等

基线为 `8901269`（分支 `hil/n8`）。本报告覆盖任务卡 `docs/tasks/N8-nav-lte-prewarm.md` 的「方案」「要求」「测试」全部实现与验证项；HIL 场景单独派发，全部标记 `NOT_RUN`。

## 1. 改动摘要与文件清单

### 1.1 会话首帧预热（`main/modules/bt_link/`）

- `main/modules/bt_link/BtLinkModule.hpp`、`main/modules/bt_link/BtLinkSessions.cpp`
  - `BtLinkModule::SessionEntry` 新增 `bool navPrewarmed = false`（落于既有 `bool demuxReady` 与 `uint32_t seenResyncs` 之间的对齐填充字节，零静态 DRAM 增量），在 `sessionRecord()` 与 `sessionForget()` 均复位为 `false`。
  - 新增私有方法 `BtLinkModule::maybePrewarmNavLte(core::SessionHandle handle, std::span<const uint8_t> wire) noexcept`，于 `BtLinkModule::SessionSink::onFrame` 收到已通过分流与 CRC32 校验的产品帧（`kProductIndex`）时调用，且位于 `#if RTK_GNSS_ENABLED` 之外，独立于 GNSS 编译开关。
  - 仅在 `link_manager_.role(handle) == core::Role::kPhone`、`core::appKindFromSender(wire[proto::kOfsSender]) == core::AppKind::kNav` 且 `!entry->navPrewarmed` 时置位 `entry->navPrewarmed = true`，随后复用与 `BtLinkModule::onReadGsm` 相同的门控条件 `cfg.available && !cfg.enable && cfg.navProbeAllowed && context_->net.present()`，在 `kLink` 内非阻塞调用 `context_->net.requestNavProbe()`（原子置位 `NetMailbox::navProbe_`，不新增上电路径，受既有 `kNavStandbyMs = 5 min`、`kNavProbeQuietMs = 5000 ms`、断电冷却、DEV `net power off` 与低电策略约束）。
  - 4G 开启（`cfg.enable == true`）、主动关闭 4G（`navProbeAllowed == false`）、非蜂窝板或模块未在位时均为空操作；同会话第二帧起直接由 `entry->navPrewarmed` 拦截；Survey 会话（`sender != 0x00`）、报警器会话（`Role::kAlarm`）及待定会话（`Role::kPending`）不触发；会话断开重连按新会话再触发一次（受 `kNavProbeQuietMs` 与冷却合并）。

### 1.2 缩短 0x09 首查等待上限（`components/link_core/`）

- `components/link_core/services/PhoneCompatService.cpp`
  - `kGsmProbeWaitMs` 由 `5000U` 缩短为 `2400U`（ms），短于 Nav 约 2.57 s 的重发间隔，便于 Nav 接收首查应答；2400 ms 前完成待机采样则立即带值应答，到时仍未采样则沿用现有行为回当前快照。0x09 线上格式与 Survey 行为保持不变。

### 1.3 主机测试

- `test/services/TestPhoneCompat.cpp`
  - 新增 `testGsmProbeWaitWindow`：覆盖 Survey 0x09 不触发 `kProbe` / 延迟等待；Nav 0x09 首次未采样释放等待期 credit、在 2399 ms 前采样完成立即带值应答且密码清零；跨 32 位时钟回绕等待期间重发查询回快照、2399 ms 仍等待、满 2400 ms 切换 `kSnapshot` 回快照并清 `gsmProbeWaiting`。
- `tools/main_host_check/MainHostCheck.cpp`、`tools/main_host_check/CMakeLists.txt`
  - 新增回归场景 `nav_lte_prewarm`（覆盖 `main_concurrent` 与 `main_preempt` 两种策略构建）：覆盖 `!net.present()`、Survey sender（`0x02`）、报警器会话（`Role::kAlarm`）、待定会话（`Role::kPending`）、`cfg.enable=true`、`navProbeAllowed=false`、`!cfg.available` 均不触发；Nav 首帧非 0x09 命令（`0x02`）触发一次预热并进入 `kStandby` 采样、同会话第二帧（`0x01`）不再触发、随后 0x09 立即带值返回；5 min 待机到期断电后静默窗内重连被 `kNavProbeQuietMs` 合并、跨静默窗与冷却期后新会话再次上电；0x09 在 2399 ms 仍等待、满 2400 ms 超时回快照，以及 2400 ms 前完成采样立即带值应答。

### 1.4 文档与冻结清单

- `docs/protocol/phone_protocol.md`：更新「N2f / N8 Nav 蜂窝待机与会话预热（0x09）」说明（首帧预热条件与单次语义、2400 ms 首查等待上限、已知 6 s 内首屏剩余情况）；未改动历史报告 `docs/reports/N2f-lte-nav-standby.md`。
- `docs/adr/ADR-0021-cellular-ec600u.md`：在 §2.5 补充 N2f / N8 Nav 待机与会话预热设计条款。
- `docs/frozen.sha256`：按任务卡要求重算 `docs/protocol/phone_protocol.md` 哈希（见 §5）。未改动任何 Web 文件。

## 2. 触发点选择理由

在任务卡给出的三个候选位置中，选择 **`BtLinkModule` 回调（`BtLinkModule::SessionSink::onFrame` → `BtLinkModule::maybePrewarmNavLte`）**，理由如下：

1. **零冻结代码头改动**：`components/link_core/include/core/LinkService.hpp` 属于冻结契约，若在 `LinkService` 维护每会话一次的预热标志，需改动 `LinkService::Slot` 或经私有全局侧信道耦合蜂窝逻辑；而 `BtLinkModule::SessionEntry` 位于非冻结的 `main/modules/bt_link/BtLinkModule.hpp`，本身按会话生命周期创建/销毁。
2. **覆盖全部命令（含非 0x09 首帧）**：Nav 连接后首帧通常为 `0x01`/`0x02`/`0x03`（由 `DeviceService` 路由），`PhoneCompatService` 根本收不到这些命令，因此不能放在 `PhoneCompatService`。`SessionSink::onFrame` 是生产固件中全部蓝牙产品帧经过分流与 CRC32 校验后的唯一入口，且与既有 `onPhoneProductFrame`（检测 Nav 首帧关闭默认 NMEA 推送）保持一致模式。
3. **角色判定安全且边界清晰**：`LinkManager::onFrame` 仅对 `msgId==0x41 && sender==0x03`（报警器 HELLO）或 `Role::kPending` 发生角色切换/断开；对已处于 `Role::kPhone` 且 `appKindFromSender(sender) == AppKind::kNav`（`sender == 0x00`）的帧，角色恒保持 `Role::kPhone`。在 `BtLinkModule` 侧直接读取 `context_->data.netConfig` 并调用 `context_->net.requestNavProbe()`，可保持纯组件 `link_core` 对蜂窝/Net 模块零依赖。

## 3. 已知剩余情况

- 若用户在蓝牙连上后约 6 s 内即打开 Nav LTE 页，由于 EC600U 冷启动到首次有效 SIM/CSQ 采样约需 5.6–7.6 s，此时 0x09 首查在 2400 ms 截止时尚未完成采样，仍会按最新快照应答并导致首屏错显示一次（不在本卡解决；已同步写入 `docs/protocol/phone_protocol.md` 与 `ADR-0021-cellular-ec600u.md`）。

## 4. 验证命令与结果

| 检查项 | 命令 | 结果 | 说明 |
| --- | --- | --- | --- |
| G1 冻结校验 | `sha256sum -c --quiet docs/frozen.sha256`（含于 `run_gates.sh`） | `PASS` | 仅含任务卡要求的 `docs/protocol/phone_protocol.md` 哈希更新 |
| G2 主机测试（常规，15 套） | `bash RTK_main/tools/ci/run_gates.sh --base 8901269 --prefix n8-host --skip-tidy` | `PASS` | `test/services` 7/7 通过（含 `testGsmProbeWaitWindow`）；`main_host_check` 248/248 通过（含 `main_concurrent_nav_lte_prewarm`、`main_preempt_nav_lte_prewarm`） |
| G2b 主机测试（ASan/UBSan，15 套） | 同上（`-fsanitize=address,undefined -fno-sanitize=vptr`） | `PASS` | 全部 15 套消毒器构建与测试通过 |
| G3 / G3b ESP-IDF 零告警构建（10 变体） | 同上（ESP-IDF v6.1，`IDF_PATH=~/esp/esp-idf`，默认/trace-off/wifi-off/ota-off/production/console-none/none-wifi/sdkconfig-fresh/`rtk_pure-esp32`/`esp32c3`） | `PASS` | 全部 0 warning；`rtk_main.bin` = 1,677,392 B（15% free） |
| G5 代码格式 | `clang-format --style=file --dry-run --Werror`（含于 `run_gates.sh`） | `PASS` | 0 违例 |
| G6 函数注释门禁 | `python3 -I tools/doc_check/doc_check.py --base 8901269`（含于 `run_gates.sh`） | `PASS` | 新增与改动函数全部合格 |
| G7b 运行期堆白名单 | `python3 -I tools/g7b_check/g7b_check.py --build builds/n8-host-idf`（含于 `run_gates.sh`） | `PASS` | 无新增堆分配 |
| G7c NONE 档无 CLI 依赖 | `python3 -I tools/ci/check_no_cli_deps.py --build builds/n8-host-none-wifi`（含于 `run_gates.sh`） | `PASS` | — |
| 汇总 | `run_gates.sh --base 8901269 --prefix n8-host --skip-tidy` | `PASS` | **45 passed, 0 failed** |
| Web 测试与 `check:dist` | — | `NOT_RUN` | 本次未改动任何 Web 代码或产物 |
| G5b clang-tidy | — | `NOT_RUN` | 任务指令指定 `--skip-tidy` |

## 5. 冻结文件变更清单（待 Architect 复核）

代码冻结头零改动。按任务卡与指令要求，仅更新以下 1 个冻结文档并在 `docs/frozen.sha256` 重算哈希：

| 文件 | 变更理由 | 旧 SHA-256 | 新 SHA-256 |
| --- | --- | --- | --- |
| `docs/protocol/phone_protocol.md` | 任务卡要求同步 0x09 会话首帧预热、2400 ms 首等上限与 6 s 内已知剩余情况 | `6ad3442e6e94cf040e34a3737ff44bf73ebf4035063396a6ab977c850ef2badb` | `ed6c4bb8eab080562914953ece185d1c61e804df9690cee5ce26773e2eb3a1a3` |

## 6. App Bin 与内存变化（对照 `main 8901269`）

均使用 ESP-IDF v6.1（Xtensa GCC 15.2）和同一默认 `sdkconfig` 构建，`builds/n8-baseline`（`8901269`）与 `builds/n8-host-idf`（N8）经 `idf.py size` 实测对照（单位：字节 B）：

| 指标 | 基线 (`8901269`) | N8 (`builds/n8-host-idf`) | 增量 |
| --- | ---: | ---: | ---: |
| `rtk_main.bin` | 1,677,168 (`0x199770`) | 1,677,392 (`0x199850`) | +224 |
| Total image size | 1,677,048 | 1,677,268 | +220 |
| Flash Code (`.text`) | 1,189,136 | 1,189,356 | +220 |
| Flash Data (`.rodata` 等) | 317,440 (`.rodata` 317,168) | 317,440 (`.rodata` 317,168) | 0 |
| IRAM | 115,399 (88.04%, 余 15,673) | 115,399 (88.04%, 余 15,673) | 0 |
| **静态 DRAM 合计** | **100,329** (80.53%, 余 24,251) | **100,329** (80.53%, 余 24,251) | **0** |
| — DRAM `.data` | 55,033 | 55,033 | 0 |
| — DRAM `.bss` | 45,296 | 45,296 | 0 |
| RTC SLOW | 68 | 68 | 0 |

说明：`SessionEntry::navPrewarmed` 利用原有结构体对齐填充位，静态 DRAM、IRAM 与运行期堆分配均为 `+0 B`；Flash 仅增加 `+220 B` 代码（`.bin` 16 B 对齐后 `+224 B`）。

## 7. 未验证项（HIL 场景，单独派发）

| 序号 | 场景（台架 `/dev/ttyACM0` SN `1826M0056` + 手机 adb `AN6B025327000816`） | 状态 |
| --- | --- | --- |
| HIL-1 | 出厂状态（`freset yes` 或 `net.enable=0` 且 `navProbeAllowed=true`）：Nav 连接后等 ≥ 10 s 再进 LTE 页 → 首屏 SIM READY、信号非 0；串口日志确认连接时已上电待机 | `NOT_RUN` |
| HIL-2 | 连接后立即（≤ 3 s）进 LTE 页：记录首屏结果与 0x09 应答时刻（预期 2.4 s 内回快照或带值；记录 Nav 是否收下） | `NOT_RUN` |
| HIL-3 | Survey App 或 `sender != 0` 连接：不上电 | `NOT_RUN` |
| HIL-4 | 4G 主动关闭（`navProbeAllowed=false`）：Nav 连接不上电 | `NOT_RUN` |
| HIL-5 | 待机 5 min 后自动断电；再次连接重新预热 | `NOT_RUN` |
| HIL-6 | 堆/栈：BT 空闲与 PHONE 会话低水位与 `main` 对照，测试结束恢复台架状态 | `NOT_RUN` |

FINISHED
