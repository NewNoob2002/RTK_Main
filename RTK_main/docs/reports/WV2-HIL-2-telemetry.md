# WV2-HIL-2 回归与卫星/定位遥测真机验证

日期 2026-12-01。分支 `feat/webui-v2`。设备 P2-1826M0056（整机，/dev/ttyUSB0，Wi-Fi OTA）。
台架天线在室内，全程无定位、无可见卫星；有卫星/有定位时的显示仅在 mock 下验证。

## 1 主机回归（真机前）

| 项目 | 结果 |
|---|---|
| 14 个主机检查目录（普通 + ASan/UBSan） | 全部 PASS（`tools/main_host_check` 236/236） |
| 网页门禁（typecheck/lint/cycles/contrast/fm/dist/unit/E2E 112） | PASS，gzip 63,115 / 65,536 B |
| mock selftest、`docs/frozen.sha256`、G7b | PASS |

## 2 发现并修复：遥测实际只有 0.5 Hz

- 首次 OTA 后抓包：`sats`/`pos` 各约 0.5 Hz（间隔约 2040 ms）。
- 原因：`main/modules/web/WebModule.hpp` TX 邮箱 `kTxMailboxCap=4`、预留控制槽 `kTxReservedCtrlSlots=2`；遥测与 `status` 同一节拍入队时，`status` 尚未排空，单客户端只剩 1 个非控制槽，`sats`/`pos` 只能轮流发送。
- 修复：遥测节拍相对 `status` 错开半周期（`kTelemetryOffsetMs = kStatusPeriodMs / 2`），`Runtime::telemetryDue` 每个状态周期至多尝试一次，槽位不足时跳过、不补发；`start()` 清除该标记。
- 主机检查 `testTelemetrySubscriptions` 增加错开节拍；单槽轮换场景改为在遥测节拍前用未排空的 ACK 占槽。普通与 ASan 236/236 PASS。
- 固件 `builds/WV2-REG/rtk_main.bin` 1,740,128 B，应用分区剩余 11%。

## 3 真机结果（修复后固件，OTA 至 app1，启动后自确认 valid）

| 项目 | 结果 |
|---|---|
| `hello.caps.tele` | `["sats","pos"]` |
| 订阅 15 s | `status` 15、`sats` 15、`pos` 15；`sats`/`pos` 间隔 min/中位/max = 908/1022/1043 ms |
| `tele.off` 后 6 s | 仅 `status`，无遥测帧 |
| 无定位时帧 | `{"t":"sats","age_ms":270,"n":0,"d":""}`；`pos` 为 `fix:"none"`，hdop/pdop/vdop 9999，utc 有值 |
| 页面巡检（桌面 13 页 + 手机 7 页，含 Satellites/Position） | 控制台错误 0、失败请求 0；首页加载到 Connected 127/130 ms |
| `task.link` 栈剩余（订阅中） | 656 B（栈 3,584 B） |
| 堆 | free 82,960 B、min 67,284 B、largest 81,920 B，internal_budget PASS |
| 结束状态 | `radio bt`，设备回到蓝牙模式 |

截图在 `builds/web-artifacts/hil2/`（gitignored；页头含设备 IP，未含凭据）。

## 4 遗留

- 无定位时 Position 页 HDOP/PDOP/VDOP 显示 99.99：这是接收机 GGA/GSA 的“无解”值，固件按原值转发。是否在网页把 ≥99.99 显示为 Unavailable 待定。
- 有卫星/有定位的真机显示未验证（需室外天线）。
- OTA 命令行上传必须带 `Content-Type: application/octet-stream`，否则设备返回 `bad_image`（设备行为正确，记录给测试脚本）。
- `docs/web/ws-protocol.md` §8 待 Architect 签字后才能合入 main。
