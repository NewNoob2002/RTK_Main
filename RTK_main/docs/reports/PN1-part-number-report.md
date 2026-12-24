# PN1 实施报告 — PN 解析与统一组件状态

分支：`feat/part-number`；基线：`main@f1d00d87`；ADR-0032 实施拆分第 2 项

实施：A 由 agy Helium medium，B 由 agy Neon high，C 由 agy Helium medium；接口、读取入口、审查、整合与验收由 Claude 完成。

## 改动

- `main/board/PartNumber.*` 解析 13 位 PN；`main/board/HardwareReport.*` 与板型、实物比对并给出四种组件状态。
- `main/app/HardwareStatus.*` 从现有快照现算结论，供控制台、手机与网页共用。
- 控制台：`status sys` 增加 `pn`、`hw` 两行；结论变化时记录一次日志。
- 手机：`0x08` 查询应答第 32 字节由恒 0 改为结论位，长度与其余字节不变。
- 网页：`status.hw` 分组与系统页“硬件信息”卡片。单帧超过 1024 B 时该组延后一拍发送。
- **不按 PN 停用任何组件**；PN 为空或错误时启动流程不变。

## 验证

| 项 | 结果 | 证据 |
| --- | --- | --- |
| 解析与判定变异测试 | PASS | 79 处变异，71 处被测试发现，8 处编译失败，无遗漏 |
| 全量门禁 `--base origin/main --prefix pn` | PASS，71 项 0 失败，另 G5b clang-tidy PASS | `builds/pn-logs/`；首轮 G7d 两项超限（`encodeStatusFrame` 1312 B、`sampleStatus` 528 B），调整栈帧归属后通过，未改白名单 |
| CI | PASS | PR #37，合入 `c5baf189` |
| HIL（`1825L0001`，P2 V1.41，2026-12-24，镜像 `0c53490`，经 Wi-Fi OTA） | PASS | 见下表 |

HIL 逐项经手机 `0x08` 写入并回读；字节 33–47 始终为 0，蓝牙、4G、屏幕不受影响：

| PN | 结论字节 | 含义 |
| --- | --- | --- |
| `1322180300132` | 128 | 相符 |
| `1322160300130` | 168 | GNSS、显示不符 |
| `PN-BAD` | 130 | 格式错误 |
| 空 | 129 | 未写入 |
| `1322180331032`（原值，已恢复） | 208 | 4G 不符，且含不支持的选配 |

恢复原 PN 后重启进入 Wi-Fi，网页 `status.hw` 与手机结论一致。控制台 `status sys` 随后在含本改动的 `1733695` 镜像上核对，PN 与结论一致。

## 白名单与预算变更

无。

## 文档影响

- `docs/protocol/phone_protocol.md`（冻结）：用户 2026-12-24 授权，只补 `0x08` 条目，并更新 `docs/frozen.sha256` 对应一行。
- `docs/web/ws-protocol.md` §11、ADR-0022 §2.7、ADR-0032 §5、`README.md`。

## 未完成与风险

- 手机 App 须更新后才能显示结论位；旧 App 忽略该字节。
- 4G 关闭期间无法核对模块是否存在，可能晚于启动才得出不符结论。
