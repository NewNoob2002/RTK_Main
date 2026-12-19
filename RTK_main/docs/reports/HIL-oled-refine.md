# OLED P2 精修 HIL 报告（NET 页、交互统一、状态栏改版）

分支 `feat/oled-ui-refine`，基线 `main@3e1d1f5`。提交：`ce7966b`（子页精修、NET 页改版、交互统一），以及本报告所在的状态栏改版提交。ADR 见 `docs/adr/ADR-0020-oled-display.md` §5.2–§5.4。

## 1. 改动范围

| 项 | 内容 |
| --- | --- |
| NET 四页 | 套用统一子页列表：行首 7×8 图标；标签去冗余（`STATE`/`HOST`/`ID`/`RX`/`TX` 等）；摘要页 4G 行用迷你信号格替代 `CSQ23`，行尾统一 `›` |
| 交互统一 | 页头焦点双击返回上一级；NET 详情返回摘要时恢复原选中行；只读行双击快捷返回上一级；`activateNetRow` 特例并入 `handleSubListClick` + `leaveSubPage` |
| 页头焦点 | 获焦时反色显示原页名（如 `< PWR`），不再改写为 `< BACK` |
| COMM / SAT | COMM 模式行改为 `Switch  WiFi/BT ›`；卫星页改用统一 `< SAT` 页头，SYS/CN0 子标签与分页点移入内容区 |
| 表盘 | 修复右上精度值右缘截断（`kDialRightEdgeX` 126）；6 项 Dock 选中标签不再压住 `21/29 A1s` |
| 状态栏 | 删除 UTC 时间（ViewModel 的 `utc*` 字段与采集代码一并删除）；新增差分指示（实心菱形 + `N`/`P` 来源字母，无差分空心菱形）、BT/Wi-Fi 已连设备数（0 不画、>9 显示 9）、4G 板型 MQTT 云图标（在线实心、已启用未在线含等待 PDP 的 `IDLE` 空心、未启用 `OFF` 隐藏）；4G 收发箭头移到 `4G` 标签右侧 |
| 仿真器 | scene 11 补齐 4G/NTRIP/MQTT/差分示例数据；交互模式 `0` 键映射 scene 11；新增 `oled_sim_net` 黄金帧用例（门禁 `G2-oled_sim-present` 期望 6 个用例） |

## 2. 门禁

| 命令 | 结果 |
| --- | --- |
| `ctest --test-dir builds/oled-sim` | PASS 6/6 |
| `tools/ci/run_gates.sh --skip-idf` | PASS 46/46 |
| `source ~/esp/esp-idf/export.sh && tools/ci/run_gates.sh`（ESP-IDF v6.1.1） | PASS 70/70（含 G3-idf、G3d-size-budget、G5b-tidy、G6b-arch_lint、G7b、G7d）；最终 `rtk_main.bin` 1,761,616 B，最小应用槽余量 10% |

## 3. HIL

台架：P2 v1.41 整机 SN `1825L0001`（4G 模块 + SIM），控制台 `/dev/ttyACM0`（1a86 USB 串口，2 Mbaud），`idf.py -b 4000000 flash`，各镜像哈希校验通过。测试服 NTRIP/MQTT 为香港测试 VPS。

### 3.1 子页精修 / NET 页（`ce7966b`）

2026-12-19 在 app0 `git=ce7966b elf=d8664bb1` 上（`ota` 的 `running` 已核对）：

| 项 | 结果 |
| --- | --- |
| 启动 | PASS：复位原因 `power-on`，未进入安全默认，31 s `boot stable` |
| OLED 初始化 | PASS：SH1106 首次即成功，`i2c_errors 0` |
| `oled bench 10` | PASS：30.0 fps，帧间隔最大 34 ms，渲染最大 3.2 ms，CPU 6.8% |
| 4G / NTRIP | PASS：SIM ready、注册 home、CSQ 24、PDP up；NTRIP `streaming` |
| 上机目测（用户） | PASS：NET 摘要与 4G/NTRIP/MQTT 详情、页头反色页名、COMM `Switch` 行、`< SAT` 页头、表盘精度值与 Dock 标签 |

### 3.2 状态栏改版

2026-12-19 在 app0 `git=ce7966b-dirty elf=abb0cb61`（即状态栏提交的构建）上：

| 项 | 结果 |
| --- | --- |
| 启动 | PASS：`power-on`，无"启动未完成"，31 s `boot stable` |
| `oled bench 10` | PASS：30.0 fps，帧间隔最大 35 ms，渲染最大 3.4 ms，CPU 7.2%，`i2c_errors 0` |
| 4G / NTRIP / MQTT | PASS：CSQ 22、PDP up；NTRIP `streaming`；MQTT `online` |
| 上机目测（用户） | PASS：差分菱形与来源字母、BT 连接数、4G 标签与右侧收发箭头、MQTT 实心云、去掉 UTC 后的整体排布 |

目测通过后又删除了已不显示的 `utc*` 视图字段（只删写入，无渲染变化，黄金帧逐字节一致）。最终构建 `elf=f6452e67` 复验：`power-on` 启动、31 s `boot stable`；`oled bench 10` 30.0 fps，帧间隔最大 34 ms，渲染最大 3.1 ms，CPU 6.9%，`i2c_errors 0`；4G ready（CSQ 21）、NTRIP `streaming`、MQTT `online`。PASS。

## 4. 更正：`ce7966b` 提交说明中的 HIL 记录无效

`ce7966b` 提交说明写的"oled bench 30 fps、用户上机检查 PASS"不成立：当时设备实际运行的是另一 OTA 槽里的旧固件 `75ee0fe-dirty`（elf `99293f3e`），不是 `ce7966b`。以本报告 §3 的复测结果为准。

原因：这块 1a86 适配器每次打开串口都会经 DTR/RTS 复位整机。HIL 期间约 7 次连接都没撑到 30 s 的启动稳定点（`CONFIG_RTK_BOOT_STABLE_S`），启动保护（`main/app/BootGuard.hpp`）把这些都计为启动失败：

- 连续 3 次：进入 `kSafeDefaults`，不加载用户配置，NTRIP/MQTT 显示空配置，OLED 出现默认设置标识。
- 连续 5 次：`kSwitchSlot`，切到另一 OTA 槽的旧固件。

复测前已重新刷写，重置 otadata、回到 app0。

**台架注意事项**：用该适配器做 HIL 时，每次启动只开一次串口，连接保持 ≥36 s（看到 `boot stable, failure count cleared`）；测试前先用 `ota` 核对 `running` 的槽与 elf，再采信结果。

## 5. 遗留

- SN `1825L0001` 的 coredump 分区里仍有一份旧固件的 `task=main` 转储（11,584 B），本次刷机前就存在，未擦除，待需要时用 `sys coredump dump` 导出分析。
- 卫星页 CN0 子页数值与柱条未逐列对齐（视觉小问题，未改）。
