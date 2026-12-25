# RTK_main 工程规则

> 机械可查的规则（编码格式、命名、依赖边界、禁用特性、多态范围、任务创建、输出通道、PSRAM、文档引用、`constinit`、构建目录、第三方依赖登记、严格告警、文档注释、堆与栈预算、文档同步）由 `tools/ci/arch_lint.py`（规则清单见其文件头）、`tools/doc_check/`、`tools/ci/doc_sync.py` 等强制执行，本文不重复。
> 唯一门禁入口：`tools/ci/run_gates.sh`（全量含 ESP-IDF）。`--skip-idf` 只是主机快速检查：汇总里列出的 `NOT_RUN` 项（G3、G5b、G7b–G7d 等，以脚本输出为准）在报告里必须照写为 `NOT_RUN`，不得据此声称门禁全过。
> 仓库级规则（worktree 并发、分支命名、提交格式、凭证）见仓库根 `../AGENTS.md`。

## 1. 硬件事实与边界

- 目标：ESP32 经典款（Xtensa LX6 双核），Flash、最低芯片版本与 PSRAM 按产品族规定（ADR-0032 §1：`p2-4m` 为 4 MB Flash、rev ≥ 1.0、不启用 PSRAM；`esp32-4m` 为 4 MB Flash、不启用 PSRAM；`esp32-8m` 为 8 MB Flash、rev ≥ 3.0、可选 PSRAM 且仅显式按能力分配）；SDK 为 ESP-IDF v6.1.1（`$IDF_PATH`，C++ 默认无异常/无 RTTI）。
- 引脚与板型以 `main/board/products/`（注册与选取见 `main/board/BoardProfile.cpp`）与 `main/Kconfig.projbuild` 为准，原理图在 `docs/hardware/`；查不到的硬件事实写 `UNKNOWN`，不得猜测寄存器、引脚或 API；依赖它的那部分标 `BLOCKED` 报告，其余照常完成。
- 多产品同一固件：开机识别产品型号，产品差异走 `BoardProfile` 特性位；新功能须按特性位门控，不得假设只有一种产品。
- 只读参考目录：`../../E1-5.4`、`reference/`。`../ExternalSpeak` 是联调的扩展产品（外接音箱）固件，按授权可改，见 §3。

## 2. 自动化无法捕捉的判断性规则

- **冻结契约**：冻结范围以 `docs/frozen.sha256` 清单逐条为准（并非所有公共头都冻结），清单内文件未经明确授权不得修改；获授权修改后同步更新清单中该文件的哈希，并在提交说明写明授权来源。任务要求与冻结冲突时，只把涉及冻结文件的那部分标 `BLOCKED` 并报告证据，其余不依赖它的部分照常完成。
- **实时与堆边界**：ISR、蓝牙回调、链路任务每轮路径、发送任务沿调用链严禁堆分配；如非实时路径确需堆，须先登记 `tools/g7b_check/heap_allowlist.txt` 并用 `new (std::nothrow)` 显式处理失败（异常已关闭）。
- **NVS 兼容**：已出厂设备的 NVS 数据必须能被新固件读取。改名或删除已有 NVS 键（含命名空间）必须同时在 `main/modules/storage/LegacyMigration.cpp` 写迁移并补主机测试；新增键不受限。（注：当前交付前处于 ADR-0029 §4.1 布局 v1 归零窗口，`a69ef25` 已移除测试期 v1→v2 迁移；交付冻结后再按递增版本号迁移。）
- **类设计与并发**：
  - 长期存在的模块/服务/驱动对象：构造不失败、不触碰硬件/RTOS/日志，硬件初始化放 `[[nodiscard]] init()`（全局对象由 A18 `constinit` 强制常量初始化）。RAII 作用域守卫（锁、临界区）除外。
  - SMP 临界区用 `portMUX_TYPE` + `taskENTER_CRITICAL`（临界区内不调 FreeRTOS API、不阻塞）；任务栈单位为**字节**；蓝牙回调不阻塞、不解析、不打印数据内容。
- **调试通道语义**：实时每轮路径与回调只用 `fw::trace()`；组件/模块日志用 `FW_LOG*`/`FW_CLOG*`（同错误只在边界记一次）；控制台命令走 `cli::dispatch` + `cli::fail`。

## 3. 授权与报告

- **特性分支上可自行 `git commit`**（独立 worktree，见 `../AGENTS.md`）。
- **未经任务卡或用户明确授权一律禁止**：
  - 硬件：`idf.py flash`、`monitor`、`erase-flash`，连接串口设备（HIL）。
  - 发布：`git push`、开 PR、合入 `main`；修改 `CMakeLists.txt` 中的 `RTK_FW_VERSION`。
  - 依赖与契约：引入新第三方库（`components/third_party/` 或 `idf_component.yml`）；修改 `arch_lint.py` 的 `ALLOWED_COMPONENT_DEPS`、`PURE_COMPONENTS`；放宽体积、栈、堆预算阈值。
  - 外部资源：使用 NTRIP、MQTT、ThingsBoard 等外部账户或测试服务器。
  - 跨工程：修改 `../ExternalSpeak`（联调任务须在任务卡写明授权范围，两侧链路协议改动同步更新 `docs/protocol/`）。
- **任何情况下都禁止**：任何 `efuse` 命令；修改 `../../E1-5.4`、`reference/`；通过关告警、删测试、改冻结文件或往白名单塞条目绕过门禁（白名单规则见 §6）。
- 可自由联网查阅 ESP-IDF 官方文档、Espressif 示例与社区库作参考（引用写明来源与版本）；需要新依赖时先报告候选库的许可证、版本、体积与维护状况，经授权后才可引入。主机工具按现有环境约定安装。
- 领域架构决策见 `docs/adr/`（同主题新 ADR 优先，索引见仓库根 `README.md` 文档表），线路协议见 `docs/protocol/` 与 `docs/web/`。
- 报告逐项标明 `PASS / FAIL / NOT_RUN / BLOCKED`，区分本地门禁、CI 与 HIL，按 `docs/dev/templates.md` 的报告模板写明：改动、验证、白名单与预算变更、文档影响、未完成项。门禁 FAIL 要区分新引入、既有问题与环境问题。

## 4. 架构与新代码放置

- **分层**：`components/` 里的纯组件（`arch_lint.py` 的 `PURE_COMPONENTS`）不含平台头，必须有主机测试；平台组件（`cli`、`rtos`、`spp_server`、`nvs_store`）封装 IDF。`main/` 只做装配与业务：
  - `app/`：启动步骤表 `BootStepList.inc`、执行器、控制台注册、设置后端。
  - `board/`：板级驱动与 `BoardProfile`。
  - `modules/<领域>/`：业务模块。
  - `def/`：跨模块共享类型。
  - `data/`：数据中心与环形缓冲。
  - `support/`：胶水代码。

  依赖方向以 `ALLOWED_COMPONENT_DEPS` 为准，详见 ADR-0007、ADR-0008。
- **新模块**：从 `main/modules/_template/` 复制。`ModuleKind` 只追加不重排；控制台命令须在 `ConsoleRegistration.hpp`、`ConsoleSetup.cpp` 三方对齐（A25）。
- **不另开通道**：新执行逻辑放进现有执行器（link / io / net）的轮询，不新增常驻任务（A14）；新设置项加到 `components/settings/include/settings/*Keys.hpp`，经设置服务供手机、控制台、网页、MQTT 共用（ADR-0018、ADR-0030），不另开私有配置通道。
- **可测性**：能脱离硬件的逻辑写成纯函数或纯组件并补主机测试，平台侧只留薄采样层，例如 `main/modules/ota/OtaPolicy.hpp` 与 `OtaRuntime.cpp`。
- **构建档位**：新功能须在 `run_gates.sh` 覆盖的全部档位（DEV、production、console-none、none-wifi、trace/wifi/ota-off、COMNAV）下编译通过；功能裁剪走 Kconfig，不用临时宏。

## 5. 改动 → 验证

开发中先跑最小相关项，合入前跑 `tools/ci/run_gates.sh` 全量。下表只写门禁编号与目录，命令以脚本为准。

| 改动 | 开发中至少跑 | 另需 |
| --- | --- | --- |
| 纯组件 | 对应 `test/<组件>` 的 G2 与 G2b（ASan） | 新纯组件登记主机测试（A10） |
| 共享给 ExternalSpeak 的组件（`stream_demux`、`app_fw`、`device_proto`、`bt_reconnect`） | 上一行 + G2-external_speak | G3b-external_speak |
| `main/` 模块 | G2-main_host_check、G3-idf | 受影响产品板 HIL（§7） |
| 并发、环形缓冲、跨核交接 | G2c-t13_host_check-tsan | G7d 栈预算 |
| OLED | G2-main_host_check、G2-oled_sim-present | 画面有意改变时同步黄金帧并在报告说明 |
| 网页前端 `main/web/app` | G2-webui | `npm run build:ui`，生成的 `main/web/ui` 一并提交 |
| Kconfig、`configs/`、`sdkconfig.defaults*` | G3c、G3-sdkconfig-fresh | 全部 G3 档位 |
| MQTT 协议、Schema、向量 | G6d-mqtt-spec | G2-fence-test |
| 门禁脚本与 lint | G6c、G6f、G6i 及其单测 | 同步本文与 `docs/dev/doc-map.md` |

## 6. 资源预算与白名单

- 预算由 G3d（Flash 余量）、G7b（运行期堆）、G7d（栈）强制。修改栈或缓冲尺寸要附实测高水位证据（控制台 `status sys`、`sys bufs`），不凭估算。
- 白名单是设计决定，不是修门禁的手段：
  - 改 `ALLOWED_COMPONENT_DEPS`、`PURE_COMPONENTS` 或放宽预算阈值，需授权（§3）。
  - 往 `heap_allowlist.txt`、`stack_allowlist.txt`、`VOLATILE_ALLOWLIST`、`DYNAMIC_TASK_ALLOWLIST`、`VIRTUAL_ALLOWLIST` 加条目，报告“白名单与预算变更”一节逐条写理由，评审逐条核对。
- `tools/oled_sim/golden` 黄金帧同理：只在画面有意改变时更新，并在报告中说明。

## 7. 硬件在环（HIL）

- 需授权（§3）。要在受影响的产品板上验收，E1 测试板通过不代表 P2 通过。连接前核对板子 SN。
- 打开串口会复位板子。判断启动稳定、OTA 确认完成要看日志标记，不按固定秒数；中途复位可能触发恢复或回滚。详见 `docs/dev/hil.md`。
- 结果写入 `docs/reports/HIL-<卡号>.md`；没有上板证据的项写 `NOT_RUN`。

## 8. 文档、版本与本文维护

- **文档同步是完成标准的一部分**：按 `docs/dev/doc-map.md` 在同一 PR 同步 ADR、协议、README 等设计与行为类文档（G6i 强制）；`docs/PROGRESS.md`、需求表基线与任务卡归档也在同一 PR 完成，用 PR 号引用。合入后才得到的结果随下一个 PR 补记。
- ADR、任务卡、报告格式见 `docs/dev/templates.md`。ADR 描述当前设计：行为变了就在原处修订并写修订记录。废止文档加横幅不删除。
- 注释用中文并带 doxygen 标签（G6 doc_check）。代码与配置注释不引用本文章节号（编号会变），改为指向执行规则的工具、门禁或 ADR。
- 固件版本唯一来源是 `CMakeLists.txt` 的 `RTK_FW_VERSION`，网页 OTA 靠它比较新旧，只在发布时经授权修改。
- 修改 `run_gates.sh`、`arch_lint.py` 或 CI 时同步本文与 `docs/dev/doc-map.md`。本文在冻结清单内，修改需授权并更新哈希。
