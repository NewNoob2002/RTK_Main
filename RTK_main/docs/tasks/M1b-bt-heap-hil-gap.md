# M1b — 蓝牙模式内存：实测与 M1 预计的 12 KB 差距排查并继续压缩

- 工作树：/home/gtc/Desktop/workspace/ESP32_PROJ/RTK_Main-m1b，分支 `feat/m1b-heap`，基线 = `feat/n2-ntrip` 当前 HEAD（已含 M1 合并 b9c562e）。
- 门禁：`tools/ci/run_gates.sh --base 60b2218 --prefix m1b`。冻结文件只追加；不改 frozen.sha256、ADR、PROGRESS。
- 报告：docs/reports/M1b-bt-heap-hil-gap.md，最后单独一行输出完成标记 M1b 加连字符加 FINISHED。
- **不要上板、不要 OTA、不要占用 /dev/ttyUSB0**（调度方负责 HIL）；需要的实测数据写成"请调度方执行的控制台命令清单"放在报告里。

## 背景（HIL 2026-11-28，P2 v1.41 整机，DEV 配置，蓝牙模式，4G 拨号 + NTRIP streaming + Nav 连接卫星页 1 分钟）
| | M1 前 | M1 后实测 | M1 报告预计 |
|---|---|---|---|
| free | 18.5 KB | 27.2 KB | ~39 KB |
| min | 14.7 KB | 23.9 KB | ~36 KB |
| largest | 15.0 KB | 27.0 KB | ≥32 KB |
目标 internal_budget：min ≥ 40,960 B 且 largest ≥ 32,768 B（adr0017）。当前 min 低于 M1 新增的 24 KB 告警线。
M1 报告：docs/reports/M1-bt-mode-heap-reduction.md（运行期数字为推算）。

## 要做
1. 对照 M1 报告的推算口径，找出 ~12 KB 差距来源：推算是否漏了 4G/PPP(lwIP)/NTRIP 运行期、Nav SPP 会话、N2e 新增 1 KB 帧、BT 协议栈峰值、esp_timer/console 等。
   列出需调度方在整机执行的测量命令（如 `sys heap`、任务栈 HWM、各模块分配统计；若现有 CLI 不够，可新增只读诊断命令）。
2. 给出新一轮裁剪候选清单：每项预期收益（B）、风险、是否影响功能；优先低风险项实施。
3. 实施并通过门禁；报告分"静态实测"与"运行期推算"两栏，不要把推算写成实测。

## 验收
- 门禁全绿（G1 除冻结追加）。
- 报告含：差距归因表、HIL 测量命令清单、已实施项及静态收益、剩余到 40 KB 的差距评估。
