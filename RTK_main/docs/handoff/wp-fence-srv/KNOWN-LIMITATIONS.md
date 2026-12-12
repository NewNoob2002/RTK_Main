# 已知限制与后续验收

## 已验证的设备范围

- **S2 MQTT/F4** 在 P2 v1.41、ESP32 + CM680 + EC600U、VPS TLS 1.2 上实测 12 项操作。设备宣告下行 1,500 B、上行 1,024 B、10 槽、40 点、16 个 Alarm Profile 和 1 个音型（S2 实测时的固件；G9 后宣告 4 个音型），`max_inflight=1`。实测 40 点 `fence.put` 约 975 B，随后从 2 页 `fence.get` 重组 664 B，CRC 一致。实测两轮整套切组，以及冲突 `9`、重名 `33`、空槽 `32`、档案设置和变更通知。[S2 HIL §1–3](../../reports/WP-FENCE-SRV-HIL.md)
- **F3b 设备本地 Web/WS** 在同型设备实测固件 Web 页下发、浏览器校时、档案、围栏 patch/delete 及 MQTT ↔ WS 互通。40 点记录在 MQTT 为 2 页，在 WS 为 3 页（16+16+8 点）。本地 Web patch 触发 `fence.changed src="web"`，平台约 2.5 s 后对账一致。S3 平台前端走 MQTT 测试服务。基线 `b5535df` 的 WS 分段 `fence.put` 为后续设备 Web 能力，F3b HIL 未验证该新增契约。[F3b HIL §2](../../reports/F3b-HIL.md)

## EC600U 1,500 B 下行结论

旧 HEX 接收（`dataformat=2,0,1`）把 payload 扩成两倍字符，实测 471 B 可达，476 B 和约 975 B 的 40 点写入出现静默截断。F4 改为原文收包 `dataformat=2,0,0`，配 `recv/mode=2,1,1` 显式报长。固件解析 `+QMTRECV` 头后按 `<len>` 流式读，再检查尾部引号。600 B 用例包含转义引号、逗号和换行。600 至 1,500 B 九个阶梯全部 `code=0`，1,500 B 满额实测约 262 ms，复测 `rx_msgs=132`、`rx_dropped=0`。结论适用于该 P2/F4 实测组合。平台每次用 caps 检查整个 UTF-8 payload，旧固件或其他模组的上限按其自身能力处理。[S2 HIL §1–3](../../reports/WP-FENCE-SRV-HIL.md)

## 对平台行为有影响的限制

- v1 MQTT 提供 `fence.get` 分页，整条 `fence.put` 必须装进一个协商下行包。记录线格式可达 255 点，P2 上限为 40 点。P2 的局部 ENU 围栏判定不支持经度跨度超过 180° 的多边形。P2 宣告 4 个音型 `sound=0..3`（2026-12-13 更新：随 G9 外置喇叭，`kLimitsSounds` 已提至 4，见 ADR-0027；该改动在 `integ/v2-foundation`，尚未合入 `main`）。[冻结协议 §4–6](../../protocol/mqtt_fence_protocol.md)
- 设备终态缓存只保留最近 8 条且重启清空，大载荷 `fence.get` 精确重放的完整载荷数至少为 `max_inflight`。设备断线会丢暂存，平台单侧重连后也必须重新对账，按新事务处理。[冻结协议 §3、§6](../../protocol/mqtt_fence_protocol.md)
- CM680 室内冷启动曾上报 2080 年。S2 拒绝年份早于 2024 或自 2080 起的 GNSS UTC，合法时间源按 GNSS、服务器、浏览器优先。S2 已测服务器回退，F3b 已测 `ts_src="browser"`。事件可能无 UTC，由平台记录接收时间。[S2 HIL §1–2](../../reports/WP-FENCE-SRV-HIL.md) · [F3b HIL §2](../../reports/F3b-HIL.md)
- F3b 的 Wi-Fi `kLink` 栈高水位经修复从 416 B 恢复到 1,312 B，设备 Web gzip 实测 65,494 B，接近 65,536 B 上限。设备侧增加 Web 功能时重测资源与 MQTT/WS 并发。S2 首轮曾复现既有手机 Nav SPP 建链瞬态堆低点 38,200 B，后续单独定位。[F3b HIL §1–3](../../reports/F3b-HIL.md) · [S2 HIL §3](../../reports/WP-FENCE-SRV-HIL.md)

## NOT_RUN 与后续待办

| 未执行项 | 已有证据与后续验收 |
| --- | --- |
| NVS 真机物理掉电 | 主机测试覆盖两阶段单槽写和双组切换恢复。后续在写入及切组窗口物理断电，复核启动后只出现整套旧值或整套新值。 |
| 室外有星 `fence.alarm` 真机事件 | S2 室内无有效 GNSS 定位。外场穿越边界，核对 enter/exit、槽版本、坐标和时间源。 |
| 实机 LED 周期目视校准与声振联动 | 主机已覆盖 `blink_ms` 轨道和掩码交集。外场实测周期、常亮、默认节奏及各输出组合。 |
| F3b 真实设备浏览器人工交互 | 已验证实机 HTTP/WS 和 gzip 下发，Playwright 119/119 来自 `web_mock`。用实机手机浏览器复核围栏页、语言、主题、冲突横幅和真实交互。 |
| 公司平台接入与本轮真机复测 | S3 使用本机 broker 和模拟器。平台部署后按一致性指南复测目标 broker 的 TLS/ACL、平台端队列与对账，以及至少一台宣告完整能力的设备。 |

前四项来自 [S2 HIL §4](../../reports/WP-FENCE-SRV-HIL.md) 和 [F3b HIL §4](../../reports/F3b-HIL.md)，本次 S3 沿用这些硬件记录。
