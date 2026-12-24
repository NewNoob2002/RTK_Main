# 任务卡 PF1 — 组件编译开关与产品族（ADR-0032 实施拆分第 3 项）
状态：进行中（2026-12-24）
整合分支：`feat/product-families`

| 子任务 | 执行 | 工作区 |
| --- | --- | --- |
| T1 编译开关 | agy Neon high | 独立 worktree |
| T2 产品族 | agy Neon medium | 独立 worktree，与 T1 并行 |
| T3 CI 与文档 | agy Helium medium | 整合 worktree，先合并 T1、T2 |
| T4 评审、HIL 与合入 | Codex sol medium | 整合 worktree |

## 目标
4G、屏幕、围栏可单独不编入；建立 `p2-4m`、`esp32-4m`、`esp32-8m` 三个产品族并进入 CI。**P2 固件行为不变。**

## 授权（用户 2026-12-24）
- 冻结文件：只允许改 `RTK_main/AGENTS.md` 中“4 MB、不启用 PSRAM”的表述，改为按产品族规定，以及 `RTK_main/CMakeLists.txt` 中 `project()` 按产品族取名（用户 2026-12-24 补充授权，版本号不变），并更新 `docs/frozen.sha256` 对应两行；其他冻结文件不得改
- 预算：可为两个新产品族新增阈值；P2 现有阈值与所有白名单不得改
- HIL：`/dev/ttyACM0` 的 P2 `1825L0001` 只经 Wi-Fi OTA 刷写，不改 PN；`/dev/ttyUSB0`（CH340，MAC `28:56:2f:83:d7:44`，8 MB 测试板）可擦除与烧录
- T4：推送、开 PR，门禁与 CI 全过后合入 `main`
- 禁止：第三方依赖、版本号、组件依赖表、`efuse` 命令、`sdkconfig.defaults`（冻结）

## 已定接口（基线提交已落地，不得改名）
- Kconfig：`RTK_PRODUCT_FAMILY`（`RTK_FAMILY_P2_4M` / `RTK_FAMILY_ESP32_4M` / `RTK_FAMILY_ESP32_8M`）、`RTK_CELLULAR_ENABLE`、`RTK_OLED_ENABLE`、`RTK_FENCE_ENABLE`
- C++：`RTK_CELLULAR_ENABLED`、`RTK_OLED_ENABLED`、`RTK_FENCE_ENABLED`（`main/AppConfig.hpp`）
- 产品族配置：`configs/family-esp32-4m.defaults`、`configs/family-esp32-8m.defaults`；P2 仍是无叠加文件的默认构建

## T1 编译开关
1. 关闭后对应模块源文件不进入构建（`main/CMakeLists.txt` 按目录过滤，沿用 debug、gnss 的写法），`module_list.inc`、`AppContext`、`Executors`、`BootBuffers`、`BootFlow`、控制台命令表同步。不链接代码、不占 BootArena 与 `.bss`。
2. 8 种开关组合都能编译。围栏依赖 4G 上报、网页依赖围栏等交叉引用用最少的 `#if` 处理：优先在模块边界提供空实现或在调用点整段裁剪，不把 `#if` 撒进业务逻辑。
3. 未编入的组件在 `board::HardwareReport` 中为 `kNotBuilt`；PN 标明已装时置 `kUnsupported`。`evaluate()` 仍为纯函数，编译开关以参数传入，主机测试覆盖编入与未编入。
4. 对外行为：手机报文回失败 `02 02` 或查询回“不支持”的既有格式，网页 `caps` 不发布相应键，不得让旧 App 或网页等待超时。
5. 三个开关全开时，P2 固件的 `rtk_main.bin` 大小与 `.bss` 变化须接近 0，在报告里给出数字。
6. 不改 `configs/`、`partitions*`、`main/board/products/`、`BoardStartup.cpp`、`CMakeLists.txt`（工程根）、`tools/ci/`，这些归 T2、T3。

## T2 产品族
1. `configs/family-esp32-4m.defaults`：4 MB、无 PSRAM，关闭 4G 与 OLED；`configs/family-esp32-8m.defaults`：8 MB、`partitions_8mb.csv`（ADR-0032 §7 原表）、启用 PSRAM 且未检测到时继续启动（`CONFIG_SPIRAM_IGNORE_NOTFOUND`）。
2. PSRAM 已知问题：`CONFIG_SPIRAM=y` 时 `fw::kAtomicUsable` 静态断言失败，来自旧版 ESP32 的 PSRAM cache 规避。优先在 `esp32-8m` 把最低芯片版本设为 v3.0 以上以关闭规避选项；不得放宽断言。应用不得默认从 PSRAM 分配：BootArena、任务栈、DMA 与 ISR 数据留在内部 RAM。
3. 工程名按族为 `rtk_main`、`rtk_main_4m`、`rtk_main_8m`（ADR-0032 §1），各族 OTA 互相拒收。输出的 `.bin`/`.elf`/`.map` 随之改名，P2 仍为 `rtk_main.*`。
4. 识别：P2 族保持 GPIO35。两个新族不读 GPIO35，按 PN 主型号选 `Profile`；PN 须在 `identify` 之前可读，启动顺序变化要核对 ADR-0011 §7.2 的故障隔离。PN 为空、无效或主型号未登记时按无外设板型运行，不驱动任何板级引脚，蓝牙与 Wi-Fi OTA 可用。
5. 登记测试板 `Profile`（主型号 `00`，无任何外设，只在 DEV 档接受）。`esp32-4m` 暂无产品，S20 属第 5 项，不要提前加。各族只编入自己的 `Profile`，编译期资源检查使用该族的封装与 PSRAM 限制。
6. PSRAM 是否存在在 `status sys` 可见（已有 `psram` 行，核对取值）。
7. 按授权修订 `AGENTS.md` 与冻结哈希。
8. 不改 `main/modules/net|oled|fence`、`Executors.cpp`、`BootBuffers.cpp`、`module_list.inc`，这些归 T1。改 `main/CMakeLists.txt` 与 `BootFlow.cpp` 时改动尽量小。

## T3 CI 与文档
1. 合并 T1、T2 分支并解决冲突，两个新族与 P2 都能编译。
2. `run_gates.sh`：新增两个产品族的构建、体积预算、Kconfig 约束与栈预算，另加三个开关单独关闭的构建（可与现有变体合并，总时长增加不超过约 4 分钟）；检查脚本按参数取工程名。主机测试覆盖开关关闭的 `HardwareReport` 与各族 `Profile` 注册表。
3. CI 上传新族固件产物；`doc-map`、`README.md`、`AGENTS.md` 之外的 ADR-0032、ADR-0011、ADR-0015、ADR-0022、ADR-0019 按实际实现同步。
4. 写实施报告 `docs/reports/PF1-product-families.md`。

## T4 评审、HIL 与合入
独立评审 `git diff origin/main...HEAD`，修复确认的问题，跑全量门禁，完成下列 HIL，写报告，推送、开 PR，CI 全过后合入，再按流程做文档同步 PR。

| HIL | 通过条件 |
| --- | --- |
| 8 MB 板空片烧录 | 启动完成，蓝牙可发现，`status sys` 显示 PSRAM 可用、板型为无外设 |
| 写入测试 PN `0000000000000` | 重启后选中测试板 `Profile`，全部组件为未安装 |
| 双槽 OTA | 连续两次网页 OTA 成功且槽位交替，镜像被确认；`rtk_main.bin` 被拒收 |
| PN 改为标明有 4G、OLED | 报故障或不符，启动不受影响，蓝牙与 OTA 可用 |
| P2 `1825L0001` 回归 | OTA 后蓝牙、4G、OLED、GNSS、Wi-Fi 正常，`rtk_main_8m.bin` 被拒收，PN 与测试前相同 |

## 公共要求
- 先读仓库根与 `RTK_main/` 的 `AGENTS.md`。注释与文档用中文并说明原因；公共与内部函数写 Doxygen。提交说明用英文 `type(scope): summary`，**不加任何 AI 署名行**。
- 禁止用 `NOLINT`、白名单、放宽断言或删测试绕过检查；做不到就在回报里说明。
- 每完成一小步就提交。T1、T2 只跑相关检查：相关主机测试、涉及配置的 IDF 构建、`arch_lint.py`、`doc_check.py`、`clang-format`、改动文件的 clang-tidy、`check_stack_budget.py`；不跑全量门禁。耗时命令彼此独立时并行执行，但同时最多 2 个 IDF 构建。
- IDF 环境：`. ~/esp/esp-idf/export.sh`。构建目录放 `builds/<t1|t2|pf>-*`。
