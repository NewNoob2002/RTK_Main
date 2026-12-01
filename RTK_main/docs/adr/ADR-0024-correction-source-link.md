# ADR-0024 差分来源与承载

- 状态：采纳
- 日期：2026-12-01
- 范围：RTCM 仲裁快照、OLED、WebSocket v1、Web mock

## 背景

产品需要展示差分从哪里来，以及通过设备的哪个接口进入。P2 使用 EC600U 的 4G 栈连接 NTRIP caster，也可接收手簿 App 经经典蓝牙 SPP 转发的 RTCM。手簿协议没有携带手簿自身的差分接入方式。[手簿协议](../protocol/phone_protocol.md)

## 决策

来源由 RTCM 的生产或转发路径决定，当前为 `ntrip` 和 `phone`。承载描述设备侧的输入接口，P2 的映射为 `ntrip` → `cell`、`phone` → `bt`。手簿使用网络或电台属于手簿上游，设备只发布 `bt`。E1 的板级电台标识本身不构成已接通的 RTCM 承载。

仲裁保留 `rtcm.source=auto|phone|ntrip` 和现有 NTRIP 5 s 新鲜窗及 3 s 去抖。通过仲裁时记录来源的接收毫秒和有效标志，NTRIP 候选探测继续使用自己的到达时钟。状态界面优先显示仲裁选中的新鲜来源，其次显示另一仍新鲜的来源。两路均无新鲜数据时显示 `none` 或 `--`。龄期表示通过来源仲裁以来的时间，GNSS 定位解的差分龄期仍由接收机提供。

Web 在已有 `status` 中发布整组 `corr`，`age_ms` 仅在有新鲜数据时出现。能力对象中 `corr.links` 公布板型已接通的承载，不随当前联网或收流状态变化。OLED 使用 `4G NTRIP`、`BT APP` 和 `--`。[WebSocket 协议](../web/ws-protocol.md)

## 后续扩展

接通 Wi-Fi STA 的 NTRIP 后，来源仍可为 `ntrip`，由实际 RTCM 流报告 `wifi` 承载。电台接通 RTCM 后再加入 `radio` 承载，并为该输入定义来源和仲裁规则。支持多个承载时，随接受记录保存实际承载，能力只枚举该板型固件已实现的 RTCM 输入。协议仍采用可扩展的字符串值，配置策略的改变由后续 ADR 定义。
