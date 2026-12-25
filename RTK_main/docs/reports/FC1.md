# FC1 实施报告
分支 / 提交：`feat/first-config` `68dd6c4f`；基线：`docs/adr0032-refresh@95206297`（PR #45）

## 改动
- 板级识别：取消 GPIO35 读取与 `matchById`。`p2-4m` 编译期默认 P2，以便在读 NVS 之前做电源保持，启动后核对 PN；其他产品族仍按 PN 选型。
- 首次配置：`decideProvision()` 按产品族、PN 状态与是否有 SN 判定。需要配置时强制开热点，且不因空闲关闭。P2 已有 SN 或存储读取出错时照常启动并告警，避免客户设备失去蓝牙。
- `factory.hw_rev`：与 PN 同区双副本存储，最长 12 字符，空值使用板型默认版本。控制台为 `factory hw <version|clear>`；OLED、手机协议与 `status sys` 优先使用已写入的值。
- 移除 E1 DevKit 板型与 `RTK_BOARD` 选项，因为已没有 E1 板。主机测试改用测试专用的无选配板型。
- 恢复模式下允许改写 PN 与 `hw_rev`，否则写错的 PN 无法更正。
- 网页：首次配置时登录后进入工厂页，显示原因；PN 回读成功后提示重启；新增硬件版本卡片。

## 验证
| 项 | 结果 | 证据 |
| --- | --- | --- |
| 主机门禁（`--skip-idf`） | PASS，48/48 | `builds/gates-host.log` |
| IDF 门禁（`--only-idf`） | PASS，31/31 | `builds/gates-idf.log` |
| G5b clang-tidy | PASS，221 个文件 0 条 | `builds/gates-tidy.log` |
| CI | 见 PR | — |
| HIL | 8 MB 板与 P2 v1.41 通过（P2 电池按键开机由用户人工确认）；写入中真正断电 `NOT_RUN` | `docs/reports/HIL-FC1.md` |

## 白名单与预算变更
无。

## 文档影响
已更新 ADR-0011、0015、0017、0018、0020、0022、0032、`docs/web/ws-protocol.md`、README 与任务卡。`phone_protocol.md` 为冻结文件且帧格式不变，未改，提交说明已写 `Doc-Impact` 豁免。

## 未完成与风险
- 写入身份数据时真正断电、P2 无 PN 的两条启动路径、`esp32-4m` 实机与手机浏览器均为 `NOT_RUN`，见 `docs/reports/HIL-FC1.md`。
- 手机协议 0x01 的硬件版本字段仍为 8 字节，更长的 `hw_rev` 在该帧中会被截断。
