# 任务卡 FC1 — 首次配置模式与 `hw_rev`（ADR-0032 第 4 项）
状态：待执行（2026-12-24 起草）
分支：`feat/first-config`（独立 worktree）

## 目标
`esp32-4m` / `esp32-8m` 设备没有有效 PN 时，开机自动打开配置热点。用户连上热点，在网页工厂页写入 PN、SN 和 `hw_rev`，重启后按所写型号正常工作，全程不需要上位机。

## 授权
- 上板 / 串口 HIL：否，执行前由用户授权（计划用 8 MB 测试板）
- 外部账户与测试服务器：不涉及
- 跨工程：不涉及 ExternalSpeak、server/fence-test 与 DeviceTool
- 冻结文件、组件依赖表、预算阈值、版本号：未授权

## 范围与设计
- 设计依据：ADR-0032 §2、§6；网页与热点沿用 ADR-0017，设置项沿用 ADR-0018。
- 触发：PN 缺失、格式损坏或主型号未登记时强制 `RadioMode::kWifiConfig`；连续启动失败沿用现有恢复模式。`p2-4m` 行为不变。
- 现有基础：`selectBootRadio()`（`main/app/BootFlow.cpp`）在恢复模式下已强制 Wi-Fi 配置；`selectProfile()`（`main/board/BoardStartup.cpp`）在 PN 无效时已不启用外设；工厂页已能写 `factory.pn` 与 `factory.sn`。
- 新增 `factory.hw_rev`：与 PN 同区双副本存储，缺省为该产品的默认版本；`freset` 保留，`factory erase` 清除。
- 网页：首次配置时登录后直接进入工厂页，显示触发原因；写入仍需工厂解锁；写入并回读成功后提示重启。
- 不驱动任何板级引脚；热点名称使用 MAC 后 6 位。
- 不做：引脚覆盖（第 7 项）、产线写号命令（按需另立）。

## 验收
- 门禁：`run_gates.sh` 全量。
- 主机测试：触发条件判定（各 PN 状态 × 产品族）、`hw_rev` 编解码与双副本恢复、`freset` / `factory erase` 的保留与清除。
- HIL（8 MB 测试板）：
  1. 空片烧录后自动出现热点，能登录网页。
  2. 网页写入 PN、SN、`hw_rev` 并重启，按测试板型号启动，三项回读一致。
  3. 写入未登记的主型号，重启后回到首次配置模式，可再次改写。
  4. 写入过程中断电，重启后仍可进入配置或保持旧值。
- P2 回归：无 PN 的 P2 仍按 GPIO35 正常启动，不进入首次配置模式。

## 文档影响
ADR-0032（进度）、ADR-0017、ADR-0018、`docs/web/ws-protocol.md`、README；其余按 `docs/dev/doc-map.md` 核对。
