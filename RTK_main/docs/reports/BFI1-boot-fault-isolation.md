# BFI1 实施报告 — 启动故障隔离与 PN 网页编辑
分支：`feat/boot-fault-isolation`；基线：`feat/part-number`（PR #37）；已合入 `main` `1777cd7d`（PR #38）

## 改动
- **启动**：此前 17 个启动步骤任一失败都进入 console-only，蓝牙与 Wi-Fi 均不可用。现在 GNSS、4G、控制台、电源保持等步骤，以及屏幕、指示器等模块失败时只记录并跳过。
- **射频回落**：蓝牙或 Wi-Fi 起不来时，自动重启进入另一种射频，只切换一次。
- **等待上限**：证书加载由无限等待改为 3 s；可跳过组件到达屏障由 5 s 改为 500 ms。
- **上报**：启动日志、`status sys` 的 `boot_fault` 行、网页 `status.hw.faults`；4G 启动失败时组件状态为 `fault`。
- **OTA 确认**：单个组件失败不再触发新镜像回滚。
- **PN**：新增设置键 `factory.pn` 与控制台 `factory pn`，写入同步落盘。工厂页可整串或逐位编辑，每位附说明与代码含义，可还原为写入前的值。

## 验证
| 项 | 结果 | 证据 |
| --- | --- | --- |
| 全量门禁 `--base origin/main --prefix bfi` | PASS，71 项 0 失败，另 G5b clang-tidy 0 条 | `builds/bfi-logs/` |
| 工厂页 Playwright（不在门禁内） | PASS，17/17 | `p4a-maintenance.spec.ts` |
| 视觉截图用例 | NOT_RUN | 新 worktree 无基线图 |
| CI | PASS | PR #38 |

### HIL（`1825L0001`，P2 V1.41，2026-12-24，经 Wi-Fi OTA）

| 场景 | 结果 |
| --- | --- |
| 正常镜像：网页写 PN | PASS。未解锁回 `locked`，8 位数字回 `bad_value`，写入、清除、还原立即生效 |
| 注入 GNSS 启动失败（`RTK_BOOT_FAULT_STEP=io`） | PASS。蓝牙可连，4G 与屏幕正常，Wi-Fi 可进，`faults` 为 `["gnss"]`，镜像正常确认，OTA 可刷回 |
| 蓝牙初始化失败（未提交的临时镜像，仅软件重启时触发） | PASS。退出 Wi-Fi 后蓝牙失败，设备自动重启回 Wi-Fi，OTA 可刷回 |

PN 写入路径在上述测试后有一次等价重构，已用最终镜像 `1733695` 复测写入、还原与退出重启，PASS。控制台另行核对（`1733695`）：`sys boot` 17 步全部 ok，共 1358 ms；`status sys` 显示 PN 不符；未解锁时 `factory pn` 被拒。测试后设备运行该镜像，PN 恢复为 `1322180331032`。

## 白名单与预算变更
无。

## 文档影响
ADR-0011 §7.2、ADR-0015、ADR-0018、ADR-0019 §2.5、ADR-0022、ADR-0032、`docs/web/ws-protocol.md` §4 与 §11、`README.md`。

## 未完成与风险
- 新固件若只弄坏某个组件，不会自动回滚，须看故障上报后手动回滚。
- 板型未识别时不做电源保持，电池供电松开按键即断电，须接 USB 才能 OTA。
- NOT_RUN：Wi-Fi 失败回落蓝牙、两种射频都失败、PRODUCTION 档上板。
- `web_mock.py --selftest` 在 `main` 上已失败（`/ota/info` 断言），与本次改动无关。
