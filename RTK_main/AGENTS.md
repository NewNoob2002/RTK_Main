# RTK_main 工程规则（精简版）

> 编码格式、命名、依赖边界、禁用特性、多态范围与层次、任务创建、输出通道、PSRAM、文档引用、全局对象 `constinit`、构建目录、第三方依赖登记、严格告警、文档注释、堆白名单均由工具（`tools/ci/arch_lint.py` A1–A25 等）强制执行，不再在本文重复。
> 唯一门禁入口：`tools/ci/run_gates.sh`（全量含 ESP-IDF）；`--skip-idf` 只是主机快速检查，汇总中列出的 `NOT_RUN` 门禁（含 G5b/G7b）在报告里必须照写为 `NOT_RUN`，不得据此声称门禁全过。

## 1. 硬件事实与边界

- 目标：ESP32 经典款（Xtensa LX6 双核，rev ≥ 1.0，4 MB Flash），固件不启用 PSRAM（板上是否焊有 PSRAM 为 `UNKNOWN`）；SDK 为 ESP-IDF v6.1.1（`$IDF_PATH`，C++ 默认无异常/无 RTTI）。
- 引脚与板型以 `main/board/BoardProfile.cpp` 与 `main/Kconfig.projbuild` 为准；查不到的硬件事实写 `UNKNOWN`，不得猜测寄存器、引脚或 API；依赖它的那部分标 `BLOCKED` 报告，其余照常完成。
- 多产品同一固件：开机识别产品型号，产品差异走 `BoardProfile` 特性位；新功能须按特性位门控，不得假设只有一种产品。
- 只读参考目录：`../../E1-5.4`、`reference/`。`../ExternalSpeak` 是联调的扩展产品（外接音箱）固件，按授权可改，见 §3。

## 2. 自动化无法捕捉的判断性规则

- **冻结契约**：冻结范围以 `docs/frozen.sha256` 清单逐条为准（并非所有公共头都冻结），清单内文件未经明确授权不得修改。任务要求与冻结冲突时，只把涉及冻结文件的那部分标 `BLOCKED` 并报告证据，其余不依赖它的部分照常完成。
- **实时与堆边界**：ISR、蓝牙回调、链路任务每轮路径、发送任务沿调用链严禁堆分配；如非实时路径确需堆，须先登记 `tools/g7b_check/heap_allowlist.txt` 并用 `new (std::nothrow)` 显式处理失败（异常已关闭）。
- **NVS 兼容**：已出厂设备的 NVS 数据必须能被新固件读取。改名或删除已有 NVS 键（含命名空间）必须同时在 `main/modules/storage/LegacyMigration.cpp` 写迁移并补主机测试；新增键不受限。（注：当前交付前处于 ADR-0029 §4.1 布局 v1 归零窗口，`a69ef25` 已移除测试期 v1→v2 迁移；交付冻结后再按递增版本号迁移。）
- **类设计与并发**：
  - 长期存在的模块/服务/驱动对象：构造不失败、不触碰硬件/RTOS/日志，硬件初始化放 `[[nodiscard]] init()`（全局对象由 A18 `constinit` 强制常量初始化）。RAII 作用域守卫（锁、临界区）除外。
  - SMP 临界区用 `portMUX_TYPE` + `taskENTER_CRITICAL`（临界区内不调 FreeRTOS API、不阻塞）；任务栈单位为**字节**；蓝牙回调不阻塞、不解析、不打印数据内容。
- **调试通道语义**：实时每轮路径与回调只用 `fw::trace()`；组件/模块日志用 `FW_LOG*`/`FW_CLOG*`（同错误只在边界记一次）；控制台命令走 `cli::dispatch` + `cli::fail`。

## 3. 授权与报告

- **未经任务卡或用户明确授权一律禁止**：`idf.py flash`、`monitor`、`erase-flash`、连接串口设备（HIL）；给固件引入新的第三方库（`components/third_party/` 或 `idf_component.yml`）；`git commit`/`push`；修改 `../ExternalSpeak`（联调任务须在任务卡写明授权范围，两侧链路协议改动同步更新 `docs/protocol/`）。
- **任何情况下都禁止**：任何 `efuse` 命令；修改 `../../E1-5.4`、`reference/`；通过关告警、删测试或改冻结文件绕过门禁。
- 可自由联网查阅 ESP-IDF 官方文档、Espressif 示例与社区库作参考（引用写明来源与版本）；需要新依赖时先报告候选库的许可证、版本、体积与维护状况，经授权后才可引入。主机工具按现有环境约定安装。
- 领域架构决策见 `docs/adr/`（同主题新 ADR 优先），线路协议见 `docs/protocol/` 与 `docs/web/`。
- 报告逐项标明 `PASS / FAIL / NOT_RUN / BLOCKED`。
