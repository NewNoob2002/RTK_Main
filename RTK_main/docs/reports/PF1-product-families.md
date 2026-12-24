# PF1 实施报告 — 组件编译开关与产品族
分支 `feat/product-families`。独立评审基线 `main@07b64a46`。

## 改动

### T1 编译开关
- 新增 `RTK_CELLULAR_ENABLE`、`RTK_OLED_ENABLE`、`RTK_FENCE_ENABLE` 三个 Kconfig 开关（默认全开）。
- 关闭后对应模块源文件（`modules/net/`、`modules/oled/`、`modules/fence/` 及胶水文件）不参与编译链接，不占 BootArena 与 `app::s_app` 静态槽位。
- `board::HardwareReport` 支持未编入组件报告 `kNotBuilt`，PN 标明已装而未编入时置 `kUnsupported`。
- 对外协议（手机报文、网页 `caps`）按开关状态裁剪，不让旧 App 或网页等待超时。

### T2 产品族
- 新增 `configs/family-esp32-4m.defaults`（4 MB、无 PSRAM、关闭 4G 与 OLED）与 `configs/family-esp32-8m.defaults`（8 MB、`partitions_8mb.csv`、`CONFIG_ESP32_REV_MIN_3=y`、`CONFIG_SPIRAM=y`、`CONFIG_SPIRAM_IGNORE_NOTFOUND=y`、`CONFIG_SPIRAM_USE_CAPS_ALLOC=y`）。
- 新增 `partitions_8mb.csv`（ADR-0032 §7 原表）与 `cmake/product_family.cmake`，按产品族选取工程名（`rtk_main` / `rtk_main_4m` / `rtk_main_8m`）并在配置期校验与 `CONFIG_RTK_FAMILY_*` 一致。
- `p2-4m` 维持 GPIO35 识别；`esp32-4m` / `esp32-8m` 不读 GPIO35，改按 PN 主型号选取 `Profile`，空/无效/未登记时按无外设板型运行并保留蓝牙与 Wi-Fi OTA。
- 新增 DEV 档测试板 `Profile`（主型号 `00`，无外设，`main/board/products/TestBoard.hpp`）及相应主机测试。
- 按任务卡授权修订冻结文件 `RTK_main/AGENTS.md` 与 `RTK_main/CMakeLists.txt` 并更新 `docs/frozen.sha256` 对应两行。

### T3 CI、门禁与文档
- **撤回 `.clang-tidy` 白名单扩充**：将 `RTK_main/main/.clang-tidy` 完整恢复至 `origin/main`，改为由 `main/CMakeLists.txt` 与 `tools/main_host_check/CMakeLists.txt` 以编译定义提供 `RTK_CELLULAR_ENABLED` / `RTK_OLED_ENABLED` / `RTK_FENCE_ENABLED`；`main/AppConfig.hpp` 中改为未定义时 `#error`，防止被 `#if` 静默当作 `0`。
- **检查脚本参数化**：`tools/ci/check_size_budget.py`、`tools/ci/check_no_cli_deps.py`、`tools/g7b_check/g7b_check.py` 新增 `--project-name`（默认 `rtk_main`）。
- **clang 兼容选项**：在 `tools/tidy_check/tidy_check.py` 的 `GCC_ONLY_FLAGS` 中加入 `-mno-disable-hardware-atomics`（给 clang 过滤 `esp32-8m` 编译数据库中的 GCC 专用选项，非检查白名单）。
- **修复 G5b 发现**：将 `main/board/ResourceCheck.hpp` 中默认控制台 TX/RX 引脚 `1`/`3` 提取为命名常量 `kDefaultConsoleTxGpio` / `kDefaultConsoleRxGpio`。
- **Kconfig 不变量**：在 `tools/ci/check_kconfig_invariants.py` 新增 `esp32-4m` 与 `esp32-8m` 产品族约束。
- **门禁脚本与 CI**：`tools/ci/run_gates.sh` 新增 `esp32-4m` 与 `esp32-8m` 的构建、体积预算、Kconfig 约束与栈预算；将三个组件开关单独关闭合并进既有 `trace-off`（`+CELLULAR=n`）、`wifi-off`（`+OLED=n`）、`ota-off`（`+FENCE=n`）变体，不增加额外 IDF 构建数；`.github/workflows/gates.yml` 上传 `rtk_main_4m` 与 `rtk_main_8m` 固件产物。

## 实测体积（合并后重新构建，0 warning）

| 产品族 | 工程名 | Flash（已用 / 槽位） | Flash 剩余 | IRAM 剩余 | DRAM 剩余 | `.bss`（`size`） | `app::s_app`（`.dram0.bss`） |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `p2-4m` | `rtk_main` | 1,759,728 / 1,966,080 B (89.5%) | 206,352 B | 18,349 B | 17,480 B | 78,949 B | 30,472 B |
| `esp32-4m` | `rtk_main_4m` | 1,562,672 / 1,966,080 B (79.5%) | 403,408 B | 18,349 B | 27,040 B | 73,357 B | 26,608 B |
| `esp32-8m` | `rtk_main_8m` | 1,765,904 / 3,145,728 B (56.1%) | 1,379,824 B | 39,833 B | 17,232 B | 79,037 B | 30,472 B |

裁剪核验：`rtk_main_4m.elf` 中 `app::(NetModule|OledModule)::` 与 `Sh1106` 定义符号数为 `0`；相比 `p2-4m`，Flash 减少 `197,056 B`，DRAM 减少 `9,560 B`，`app::s_app` 减少 `3,864 B`。

## T1–T3 验证记录

| 项 | 结果 | 证据 |
| --- | --- | --- |
| `main_host_check`（含 `product_family_*_check` 与 `board_part_number_check`） | PASS | 305/305 通过 |
| 三族 IDF 构建（0 warning） | PASS | `builds/t3-logs/{p2,esp32-4m,esp32-8m}.build.log` |
| 三族 G3d / G3c / G7d | PASS | 合并后本机实测 |
| 全量门禁（`pgates.sh`） | PASS（IDF 31/31、G5b 221 文件 0 发现、主机 47/48 后修复） | 见下方说明；`G6i-doc_sync` 由本次提交 trailer 豁免 |
| CI | NOT_RUN | 未推送，归 T4 |
| HIL（8 MB 测试板与 P2 `1825L0001` 回归） | NOT_RUN | 未授权本任务接触串口设备，归 T4 |

`pgates.sh` 首轮总耗时 `9m15s`（主机 47 passed / 1 failed，IDF 31 passed / 0 failed，G5b 1 finding）：
- 仅 `G5b-tidy` 报 `main/board/ResourceCheck.hpp:36:25` 的 `3` 为 magic number，修复后复跑 `G5b PASS`（221 文件，0 发现），`board_resource*` 与 `product_family*` 6/6 通过。
- 仅 `G6i-doc_sync` 提示 T1 的 `#if RTK_*_ENABLED` 守卫改动涉及 `oled` / `phone-proto` / `web` / `fence` / `net` / `console`，默认 P2 行为不变，已在文档提交中附 `Doc-Impact: none [...]` trailer 并复核通过。
- 注：因 `ResourceCheck.hpp` 为纯头文件常量提取（未改值），未重跑全量 IDF 构建；`G3` 全部 31 项基于此前构建通过。

## 白名单与预算变更

- **白名单变更**：无。T1 对 `RTK_main/main/.clang-tidy` 的 `AllowedRegexp` 扩充已全部撤回，恢复为 `origin/main` 原文；`heap_allowlist.txt`、`stack_allowlist.txt` 及 `arch_lint.py` 内各类白名单均未改动。
- **P2 现有阈值**：未改动（Flash free ≥ 131,072 B，IRAM free ≥ 8,192 B，DRAM free ≥ 12,288 B）。
- **新增两族预算阈值**（依据上述实测值留出合理余量）：
  - `esp32-4m`（`rtk_main_4m`）：Flash free ≥ `262,144 B`（256 KiB，实测余量 403,408 B，余约 138 KiB）、IRAM free ≥ `12,288 B`（12 KiB，实测余量 18,349 B，余约 6 KiB）、DRAM free ≥ `20,480 B`（20 KiB，实测余量 27,040 B，余约 6.4 KiB）。
  - `esp32-8m`（`rtk_main_8m`，`partitions_8mb.csv` 3 MiB 槽位）：Flash free ≥ `1,048,576 B`（1 MiB，实测余量 1,379,824 B，余约 323 KiB）、IRAM free ≥ `24,576 B`（24 KiB，实测余量 39,833 B，余约 15 KiB，因 `rev >= 3.0` 去除旧版 PSRAM cache 规避）、DRAM free ≥ `12,288 B`（12 KiB，实测余量 17,232 B，余约 4.8 KiB）。

## 文档影响

- 已更新：`README.md`、`RTK_main/docs/dev/doc-map.md`、`RTK_main/docs/adr/ADR-0032-product-provisioning.md`、`RTK_main/docs/adr/ADR-0011-data-path-memory.md`、`RTK_main/docs/adr/ADR-0015-board-profiles.md`、`RTK_main/docs/adr/ADR-0019-web-ota.md`、`RTK_main/docs/adr/ADR-0022-legacy-partition-migration.md`。
- 已新增：`RTK_main/docs/reports/PF1-product-families.md`（本文件）。
- 已由 T2 按授权更新：`RTK_main/AGENTS.md` 与 `RTK_main/docs/frozen.sha256` 对应两行。

## T3 交接时的待验证项

- **HIL**：8 MB 测试板空片烧录、PN `0000000000000` 测试板识别、双槽 OTA 互拒验证、PN 标明有 4G/OLED 的故障隔离验证，以及 P2 `1825L0001` Wi-Fi OTA 回归均未执行（`NOT_RUN`），留给 T4。
- **CI**：本任务未推送、未开 PR，远端 GitHub Actions 结果待 T4 触发。
- **合并变体覆盖**：三个组件开关单独关闭已合并至 `trace-off` / `wifi-off` / `ota-off` 变体，避免新增 3 次独立 IDF 构建；如后续某开关与 `trace` / `wifi` / `ota` 产生交互问题，应再拆分独立变体。

## T4 独立评审

| 评审项 | 结论与处理 |
| --- | --- |
| PSRAM 与原子操作 | `esp32-8m` 的工具链仍全局设置 `-mdisable-hardware-atomics`。应用目标追加的反向选项限于该产品族、rev ≥ 3.0、显式能力分配且禁用外部 BSS、NOINIT、任务栈和 Wi-Fi/lwIP 优先使用 PSRAM 的条件。ELF map 的两个外部静态段均为 0 B。应用无 `MALLOC_CAP_SPIRAM`、`MALLOC_CAP_DEFAULT` 或仅按 `MALLOC_CAP_8BIT` 的分配路径，BootArena 指定 `MALLOC_CAP_INTERNAL`，应用任务沿静态栈或 BootArena 创建。UART ISR 缓冲由 `CONFIG_UART_ISR_IN_IRAM` 约束为内部内存，DMA 使用支持 DMA 的内部内存。IDF 的公开 C 接口不接收应用的 C++ 原子对象，FreeRTOS `portMUX_TYPE` 经同一个 `esp_cpu_compare_and_set` 路径操作。IDF 原子库按目标地址分流，内部地址调用同一硬件原子实现。依据为 ESP-IDF v6.1.1 安装源码、实际编译配置、ELF map 和 [ESP-IDF 外部 RAM 指南](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-guides/external-ram.html)。 |
| PN 与故障隔离 | 新族先初始化 NVS 并完成早期配置，再选板型。空 PN 的 `identify` 结果为 `absent`，故障位保持清除。格式错误、主型号未登记和 NVS 读取失败仍可记录原因并进入无板级外设的路径。无 GNSS UART 时跳过相关 BootArena 分配、绑定和执行器。P2 的 GPIO35、板级供电和早期配置顺序沿用原路径。量产档继续拒绝 DEV 测试板主型号。 |
| App、网页、MQTT | Nav 围栏列表保留空列表格式，详情和编辑保留 `02 02`。网页按能力省略围栏组和不可用蜂窝设置，显式不支持的请求仍有同 ID 应答。围栏关闭且保留 4G 时，修复带 `ts` 的 `dev.caps`、`dev.status`、`alarm.remote` 被转交给缺失围栏端口的路径，同步将围栏容量置零。主机新增围栏关闭测试，全开档仍通过 MQTT 冻结向量。 |
| 产品族、预算与主机测试 | 对三个实际 BIN 调用固件的 Web OTA 头校验，3 个同族通过、6 个异族拒收。用生成配置的副本注入五项产品族配置错误，G3c 均拒绝。G3d 读取对应工程的 ELF/BIN 与分区；G7d 检查三族栈。产品族主机测试覆盖注册表、DEV/PRODUCTION 门控、资源占用与步骤顺序。`HardwareReport` 主机测试覆盖构建裁剪与 `00` 测试板，BootArena 用例分别验证无板型的空 GNSS 缓冲和带 GNSS 板型的失败回滚。 |
| 文档影响 | T3 的 `Doc-Impact` 理由适用于默认 P2 和冻结线路的原有格式。新变体的能力、命令可用性和应答分支属于可观察行为，T4 已同步 ADR-0016、ADR-0020、ADR-0021、ADR-0026、ADR-0032 和网页 WS 协议。冻结的手机及 MQTT 基础协议、现有 Schema 和向量保留。 |

P2 的最终镜像为 1,759,744 B，基线固件输入相同的 `1733695` 构建为 1,759,632 B，增加 112 B，两者 `.bss` 均为 78,949 B。`esp32-4m` 与 `esp32-8m` 最终镜像分别为 1,562,768 B 与 1,766,016 B。正向 G3d 检查通过。另以两新族的实际 Flash 余量加 1 B 为临时阈值验证，G3d 在两个构建中均报超限。

三个组件开关的八种组合均覆盖。全量门禁涵盖全开、三个单关与 `esp32-4m` 的 4G/OLED 双关。另构建三种余下的 DEV 组合（全关、只开 OLED、只开 4G），并以 Wi-Fi 与 OTA 均开启的 DEV 档单独复编围栏关闭组合。只开 4G 的带时间戳 MQTT 应答由 `test_mqtt_fence_off` 覆盖。

### T4 验证结果

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 主机门禁 | PASS | `pgates.sh`，48/48；两轮发现分配计划与故障注入用例仍使用空板型。为应分配 GNSS 的测试使用真实 E1 板型，并增加空板型断言。最后普通与 ASan 主机套件均通过。 |
| ESP-IDF 门禁 | PASS | 31/31（ESP-IDF v6.1.1），含三族构建、Kconfig、体积、栈、运行期预算和 ExternalSpeak 构建。 |
| G5b clang-tidy | PASS | 221 文件，0 发现。`pgates.sh` 汇总 `host=0 idf=0 tidy=0`。 |
| HIL | PASS | 任务卡五项均通过。两台设备完成双向异族拒收，P2 PN 前后相同，8 MB 板双槽均确认。其中一次 8 MB OTA 客户端回包超时，串口与槽状态证实升级已完成，随后重试收到 HTTP 200 并完成确认。详见 [HIL-PF1](HIL-PF1.md)。 |
| GitHub CI | PASS | PR #41 在 `9de1063b` 的 2 项检查全部通过，合入 `64678f2b`。 |

最终全量门禁运行于 `324b91eb`。实机镜像来自 `7e006c9f`，两次提交之间只增加主机回滚测试板型夹具，固件构建输入相同。
