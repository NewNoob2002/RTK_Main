# 任务卡 BSS1 — `s_app` 移回 `.bss` 与回归门禁

状态：HIL 通过，待合入（2026-12-23）
分支：`fix/app-context-bss`（独立 worktree `../RTK_Main-app-bss`，基线 `main@a421ca91`）
实施：agy `gemini-4-neon-high`；验收：Claude

## 目标

`app::s_app`（30,096 B）按设计应为全零静态初值并落入 `.bss`（见 `AppContext.hpp`、`RtcmPipe.hpp`、`DebugModule.cpp` 的注释）。
V3.1.5 量产构建中它整体落在 `.dram0.data`，镜像因此多出约 30 KB。ELF 实测只有 2 个非零字节：

| `s_app` 内偏移 | 值 | 来源 |
| --- | --- | --- |
| 22388 | `0xFF` | `StorageModule::cfg_ticket_{}` → `settings::Ticket::slot = kInvalidSlot` |
| 22630 | `0x01` | `StorageModule::phone_json_ext_{core::kPhoneJsonServerExtVersion}` |

完成后：DEV 与 PRODUCTION 的 `s_app` 都在 `.dram0.bss`，镜像各减少约 30 KB，对外行为与 NVS 格式不变；以后再有非零默认成员混入时门禁直接失败。

## 授权

- 上板 HIL：是，仅 `1825L0001`，经 Wi-Fi OTA（用户 2026-12-23 授权）；允许临时改写并恢复 JSON 服务器配置
- 外部账户与测试服务器：否
- `git push`、开 PR：是；合入：HIL 与 CI 通过后（用户 2026-12-23 授权）
- 冻结文件、组件依赖表、预算阈值、版本号、第三方依赖：均未授权。注意 `components/settings/include/settings/Types.hpp` 是冻结文件，不得修改
- 跨工程修改（ExternalSpeak、server）：否

## 范围与设计

按顺序完成，每个子任务单独提交。

### T1 `s_app` 归零（`main/modules/storage/`）

1. `cfg_ticket_`：成员初值改为 `{.seq = 0U, .slot = 0U}`，与 `BtLinkModule.hpp` 的 `height_ticket_` 等一致。`seq == 0` 本身即无效凭据，语义不变。运行期的 `cfg_ticket_ = {}` 不必改。
2. `phone_json_ext_`：成员改为全零初值，“版本号恒为 `kPhoneJsonServerExtVersion`”由读取侧保证：
   - `phoneJsonServerExt()` 返回副本，首字节为 0（从未设置）时补成当前版本号；
   - `pollPhoneBlobs()` 组装 `HttpRecord` 时必须使用 `phoneJsonServerExt()`，不能直接用成员。**否则只写过 v0 基础配置的设备会存入版本号为 0 的记录，下次启动被 `validHttpExt()` 拒绝，用户配置丢失。**
   - 核对 `setPhoneBlob()` 的“内容相同则不写”判断：首次设置默认扩展值时不得改变最终落盘内容。
3. 在两个成员旁用一行中文注释说明为什么初值必须为零。
4. 不处理 `s_ntrip`、`s_bearer`、`s_mqtt_group`：它们的非零值来自类型默认值，收益约 3 KB，不值得改成裸存储。

### T2 回归门禁（`tools/ci/`）

扩展现有 `check_size_budget.py`（G3d），不新增门禁编号，不改 `run_gates.sh`：

1. 从构建目录的 `rtk_main.elf` 读取符号表，检查 `app::s_app`（`_ZN3app5s_appE`）位于 `.dram0.bss`；符号缺失也判失败，不能静默通过。
2. 失败信息要能直接定位：输出所在段、大小，以及前若干个非零字节的偏移和值。
3. ELF 解析用 ESP-IDF Python 环境自带的 `pyelftools`，在函数内延迟导入，保证无 IDF 的主机环境仍能导入本模块跑单测。判定逻辑写成不依赖 ELF 的纯函数。
4. 先确认 G3d 覆盖的 DEV 与 PRODUCTION 两个构建都走到新检查。

### T3 测试

1. `tools/main_host_check/MainHostCheck.cpp`：
   - 未设置过扩展时 `phoneJsonServerExt()` 返回版本 1、其余为 0；
   - 只调用 `setPhoneJsonServer()`（v0 路径）后落盘，再从 NVS 重新加载成功，且记录首字节为版本 1；
   - 已有扩展配置的往返不变。
2. `tools/ci/test_budget_gates.py`：在 `.bss` 通过、在 `.data` 失败、符号缺失失败。

## 验收

- 用修复前的代码运行新门禁应 FAIL，修复后 PASS；两次输出都写进报告。
- 门禁：在 worktree 内执行 `RTK_main/tools/ci/run_gates.sh --base origin/main --prefix bss` 全量，0 failed。首次需先 `npm ci`（`main/web/app` 与 `server/fence-test`，按锁文件安装）。
- 报告给出 DEV / PRODUCTION 修复前后的 `rtk_main.bin` 字节数、DRAM `.data`/`.bss` 用量，基线与修复后用同样的 sdkconfig 方式构建。静态 DRAM 总量应基本不变。
- HIL（用户 2026-12-23 授权）：OTA 启动冒烟，以及 `0x32` JSON 服务器配置的保存与重启回读。

## 文档影响

- `RTK_main/docs/reports/BSS1-app-context-bss.md`：实施报告（模板见 `docs/dev/templates.md`）。
- `README.md` 门禁说明处补一句 G3d 同时检查 `s_app` 落段。
- `storage` 映射：NVS 格式与行为不变，T1 提交加 trailer `Doc-Impact: none [storage] — 仅改静态初值，NVS 格式与行为不变`。
