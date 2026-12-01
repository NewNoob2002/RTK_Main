# WV2-P0b 功能矩阵

基线 `c3bb3c37ba1ef2023891b2ea7b3a57514506f266`。每行的 FM 编号是 V2 验收点，应核对正常流程和错误表现。型号、板型或功能开关限制沿用 V1。矩阵的 UI 行号均指 `main/web/ui/app.js`，另注路径者除外。

- **T** 对通用设置项提交单条 WS 请求，等待期间禁用控件并乐观显示。失败撤回乐观值，`unsupported` 标记不可用并禁用该项，随后能力更新重置标记。所有其他错误用带项目名的 toast，超时后忽略迟到 ACK。功效证据见 `app.js:323–325,1043–1055,1095–1155,1186–1219`。
- **O** 输出周期使用自己的目录控件。失败用 toast 并回到原目录值，下一次成功、caps 或 config 触发回查。目录控件只按连接/进行中状态禁用，未采用通用 `unsupported` 禁用标记。 `app.js:352–409,1135–1155`。
- **S** 蜂窝卡点击 Save 后按顺序发送脏字段，每条单独 ACK；首个失败停止，已提交字段保留，失败项与尚未发送项仍待保存。密码输入成功后清空。文本受注册表 ASCII 约束，空文本可清除；APN 三个文本键还排除引号和反斜杠。 `app.js:628–686`；`components/settings/src/Registry.cpp:1000–1028,1101–1120`。
- **输出周期域** U=UM980/UM981/UM982/CM680（CM680 目录独立），C=ComNav 家族目录，F=ZED-F9P，C 需编译启用 ComNav 驱动。U 定时枚举以 0/0.05/0.1/0.2/0.5/1/2/3/5/10 s 为并集，CM680 相应除 0.05/10 s，U 整秒域 0/1/2/3/5/10 s。C 平台枚举 0/0.5/1/3/5 s。F 的 GGA/GST/RMC/GLL/VTG/ZDA 名义枚举 0/0.2/0.5/1 s、GSA 0/1/3 s、GSV 0/1/4/5 s，过滤为定位周期整数倍且倍数 ≤255，当前合法默认周期也加入。RTCM 共同名义域为 0/1/2/5/10 s，再按型号过滤。LG290P 是预留目录，当前无绑定驱动和 V1 控件。实时可选项以目录位图为准。 `components/gnss/src/drivers/UnicoreReceiver.cpp:37–105`、`ComnavReceiver.cpp:458–470`、`UbloxReceiver.cpp:277–311`（同目录），`components/gnss/src/Receiver.cpp:41–57`、`components/gnss/src/CatalogEntries.hpp:22–49`，`main/data/GnssOutput.cpp:220–260,282–347`。

## 可用功能与验收编号

| 验收 | 功能 | V1 UI（app.js） | 消息 / API | 配置键 | caps 键 | 类型 / 范围 | 生效 | 持久化 | 正常流程 | 错误与表现 | V2 页面 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| FM-01 | 连接状态与自动重连 | connect:1266 / retry:1300 / onMessage:1172 | GET /ws → hello | — | — | v1；重试 1/2/4/8 秒 | 收到即显示 | 会话快照 | Connecting → Connected；断开标 Offline 并重连 | 迟到 ACK 忽略；待处理请求丢弃并提示；bye 或 OTA 成功停重连 | Overview |
| FM-02 | 设备板型 | SCHEMA:267 / W.kv:497 | hello.board | — | — | 板型字符串 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Overview |
| FM-03 | 设备固件版本 | SCHEMA:269 / W.kv:497 | hello.fw | — | — | 版本字符串 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Overview |
| FM-04 | 设备序列号显示 | SCHEMA:269 / cfgVal:213 | config.factory.sn | factory.sn | — | SN 字符串 1–16 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Overview |
| FM-05 | 顶部 / 设备蓝牙名称 | topBar:1066 / SCHEMA:270 | hello.bt_name | — | — | 设备名称字符串 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Overview |
| FM-06 | Wi-Fi 模式指示 | SCHEMA:267 / buildCards:1021 | HTTP /、WS /ws | — | — | 卡片固定 Wi-Fi 徽标 | 收到即显示 | 会话快照 | 进入配置页即显示 | 无单独错误 | Overview |
| FM-07 | GNSS 模块状态 | gnssBadge:292 / SCHEMA:252 | status.gnss.state | — | — | off/probing/configuring/running/failed/maintenance | 收到即显示 | 会话快照 | Module 文本与颜色徽标 | 缺失时隐藏徽标，Module 显示 -- | GNSS |
| FM-08 | GNSS 型号 | SCHEMA:252 / W.kv:497 | status.gnss.model | — | — | 型号字符串 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | GNSS |
| FM-09 | GNSS 接收机固件 | SCHEMA:252 / W.kv:497 | status.gnss.fw | — | — | 版本字符串 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | GNSS |
| FM-10 | 定位类型 | W.tiles:509 / topBar:1066 | status.gnss.fix | — | — | none/single/dgps/float/fixed | 收到即显示 | 会话快照 | 更新卡片和顶部 Fix、颜色 | 缺失显示 -- | Position |
| FM-11 | 参与定位卫星数 | W.tiles:509 / topBar:1066 | status.gnss.sats | — | — | 非负整数 | 收到即显示 | 会话快照 | 更新卡片和顶部 Sats | 缺失显示 -- | Satellites |
| FM-12 | 水平精度 | W.tiles:509、521 | status.gnss.hacc_mm | — | — | 整数 mm，≥1,000 时显示 m | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Position |
| FM-13 | 观测定位速率 | W.tiles:509、522 | status.gnss.hz | — | — | 整数 Hz | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | GNSS |
| FM-14 | 配置定位速率 | SCHEMA:253 / W.seg:412 / setKey:323 | WS set → ack/config | gnss.rate | gnss.rate | 整数 Hz，UM98x 1/2/5/10/20；CM680 1/2/5/10；F9P 1/2/5 | 在线应用并保存 | NVS | 点击选项，显示待确认；成功落盘后同步配置与有效周期 | bad_value/unsupported/busy/failed/timeout → T | GNSS |
| FM-15 | 星座 GPS | SCHEMA:256–258 / W.switch:341 | WS set → ack/config | gnss.const.gps | gnss.const.gps | 布尔 0/1 | 在线应用并保存 | NVS | 切换支持的星座；F9P 的 GPS 必开，省略开关 | bad_value/unsupported/busy/failed/timeout → T | GNSS |
| FM-16 | 星座 BeiDou | SCHEMA:256–258 / W.switch:341 | WS set → ack/config | gnss.const.bds | gnss.const.bds | 布尔 0/1 | 在线应用并保存 | NVS | 切换支持的星座 | bad_value/unsupported/busy/failed/timeout → T | GNSS |
| FM-17 | 星座 GLONASS | SCHEMA:256–258 / W.switch:341 | WS set → ack/config | gnss.const.glo | gnss.const.glo | 布尔 0/1 | 在线应用并保存 | NVS | 切换支持的星座 | bad_value/unsupported/busy/failed/timeout → T | GNSS |
| FM-18 | 星座 Galileo | SCHEMA:256–258 / W.switch:341 | WS set → ack/config | gnss.const.gal | gnss.const.gal | 布尔 0/1 | 在线应用并保存 | NVS | 切换支持的星座 | bad_value/unsupported/busy/failed/timeout → T | GNSS |
| FM-19 | 截止仰角 | SCHEMA:259–260 / W.stepper:430 | WS set → ack/config | gnss.cutoff | gnss.cutoff | 整数 0–90°；以 caps 为准 | 在线应用并保存 | NVS | 输入提交或增减，连点合并 700 ms | 越界本地提示；bad_value/unsupported/busy/failed/timeout → T | GNSS |
| FM-20 | GGA 门控开关 | SCHEMA:262–264 / W.switch:341 | WS set → ack/config | gnss.gga_gate.enabled | gnss.gga_gate.enabled | 布尔 0/1，默认 0 | 在线应用并保存 | NVS | 开启后在无 fix/卫星不足时挡 GGA；config 对应 gga_gate.enabled | bad_value/busy/failed/timeout → T | Data Output |
| FM-21 | GGA 门控阈值 | SCHEMA:264 / W.stepper:430 | WS set → ack/config | gnss.gga_gate.min_sats | gnss.gga_gate.min_sats | 整数 0–40，默认 8 | 在线应用并保存 | NVS | 调整阈值，config 对应 gga_gate.min_sats | 越界本地提示；bad_value/busy/failed/timeout → T | Data Output |
| FM-22 | GGA 门控状态 | gateHeld:237 / gateBadge:297 / topBar:1066 | config.gga_gate + status.gnss.fix/sats | gnss.gga_gate.enabled/min_sats | 同配置键 | OFF / HOLDING / PASSING；顶部 GGA held | 收到即显示 | 会话快照 | 随门控开关和状态重新推导 | 开启且定位/卫星值缺失时显示 HOLDING | Data Output |
| FM-23 | 读取接收机输出目录与应用值 | refreshGnssCatalog:391 / W.catalog:352 | WS cmd gnss.catalog → ack model/rows/periods/ignored | 目录覆盖项 | rows.<NAME>[3] 位掩码 + periods 字典 | 每行整数 [配置毫秒或 −1, 默认毫秒, 应用毫秒, mask]；UI 显示秒 | 同步后读出；caps/config 更新或写成功时重取 | 会话快照 | 按当前型号出现，选项按周期排序，显示 Default 和 Applied；历史非法已配值可见且禁选 | failed/busy/unsupported/timeout 静默，首次空目录隐藏 | Data Output |
| FM-24 | GGA 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.gga | rows.GGA[3] + periods（动态） | default 或目录中的秒数字符串；U、C、F；U/C 定时，F 按历元 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-25 | GST 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.gst | rows.GST[3] + periods（动态） | default 或目录中的秒数字符串；U、F；U 定时，F 按历元 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-26 | RMC 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rmc | rows.RMC[3] + periods（动态） | default 或目录中的秒数字符串；U、C、F；U/C 定时，F 按历元 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-27 | GSA 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.gsa | rows.GSA[3] + periods（动态） | default 或目录中的秒数字符串；U、C、F；CM680 禁亚秒 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-28 | GSV 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.gsv | rows.GSV[3] + periods（动态） | default 或目录中的秒数字符串；U、C、F；U 整秒，F 含 4 s 名义周期 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-29 | GLL 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.gll | rows.GLL[3] + periods（动态） | default 或目录中的秒数字符串；U、F；U 整秒，F 按历元 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-30 | VTG 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.vtg | rows.VTG[3] + periods（动态） | default 或目录中的秒数字符串；U、F；U 整秒，F 按历元 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-31 | ZDA 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.zda | rows.ZDA[3] + periods（动态） | default 或目录中的秒数字符串；U、F；U 整秒，F 按历元 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-32 | BESTPOSB 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.bestposb | rows.BESTPOSB[3] + periods（动态） | default 或目录中的秒数字符串；U；0/0.5/1/2 s；CM680 默认 0.5 s，UM98x 默认关 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-33 | SATSINFOA 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.satsinfoa | rows.SATSINFOA[3] + periods（动态） | default 或目录中的秒数字符串；UM980/UM981/UM982；U 整秒 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-34 | HEADINGA 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.headinga | rows.HEADINGA[3] + periods（动态） | default 或目录中的秒数字符串；UM982；U 整秒 | 在线重配成功后保存 | NVS gnss/out | 选择允许周期或 Default；有 0 才可选 Off；回查配置与应用值 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-35 | RTCM1005 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1005 | rows.RTCM1005[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-36 | RTCM1006 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1006 | rows.RTCM1006[3] + periods（动态） | default 或目录中的秒数字符串；U；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-37 | RTCM1033 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1033 | rows.RTCM1033[3] + periods（动态） | default 或目录中的秒数字符串；U；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-38 | RTCM1230 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1230 | rows.RTCM1230[3] + periods（动态） | default 或目录中的秒数字符串；F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-39 | RTCM1074 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1074 | rows.RTCM1074[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-40 | RTCM1084 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1084 | rows.RTCM1084[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-41 | RTCM1094 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1094 | rows.RTCM1094[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-42 | RTCM1124 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1124 | rows.RTCM1124[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-43 | RTCM1077 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1077 | rows.RTCM1077[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-44 | RTCM1087 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1087 | rows.RTCM1087[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-45 | RTCM1097 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1097 | rows.RTCM1097[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-46 | RTCM1127 输出周期 | W.catalog:352、362–385 / refreshGnssCatalog:391 | WS set → ack；重查 gnss.catalog | gnss.out.rtcm1127 | rows.RTCM1127[3] + periods（动态） | default 或目录中的秒数字符串；U/F；RTCM 周期域 | 在线重配成功后保存 | NVS gnss/out | 选择周期/Off/Default；回查 configured / applied；RTCM 实际输出受工作模式限制 | bad_value/unknown_key/unsupported/busy/failed/timeout → O | Data Output |
| FM-47 | 4G 阶段 | W.cellular:577、659–700 | status.cellular.phase | — | net.enable 控制卡片 | 链路阶段字符串 | 收到即显示 | 会话快照 | 蜂窝板状态更新到摘要 | 缺值显示 --；待保存缺值时省略 | Network |
| FM-48 | SIM 状态 | W.cellular:577、659–700 | status.cellular.sim | — | net.enable 控制卡片 | SIM 状态字符串 | 收到即显示 | 会话快照 | 蜂窝板状态更新到摘要 | 缺值显示 --；待保存缺值时省略 | Network |
| FM-49 | 信号 CSQ | W.cellular:577、659–700 | status.cellular.csq | — | net.enable 控制卡片 | 整数 0–31；99 显示 -- | 收到即显示 | 会话快照 | 蜂窝板状态更新到摘要 | 缺值显示 --；待保存缺值时省略 | Network |
| FM-50 | 蜂窝 IP | W.cellular:577、659–700 | status.cellular.ip | — | net.enable 控制卡片 | IPv4 文本，无地址 -- | 收到即显示 | 会话快照 | 蜂窝板状态更新到摘要 | 缺值显示 --；待保存缺值时省略 | Network |
| FM-51 | 4G 待保存 | W.cellular:577、659–700 | status.cellular.enable_pending | — | net.enable 控制卡片 | 布尔 | 收到即显示 | 会话快照 | 蜂窝板显示，Enable pending 只在布尔为真时出现 | 缺值显示 --；待保存缺值时省略 | Network |
| FM-52 | NTRIP 连接状态 | W.cellular:577、659–700 | status.cellular.ntrip | — | net.enable 控制卡片 | NtripState 字符串 | 收到即显示 | 会话快照 | 蜂窝板状态更新到摘要 | 缺值显示 --；待保存缺值时省略 | NTRIP |
| FM-53 | 4G 启用 | W.cellular:577–585、630–687 | WS set → ack/config | net.enable | net.enable | 布尔 0/1 | 开：在线拨号，Ready 后存；关：先存关，再下线 | NVS（Ready 才存开） | S；同批打开 4G 排最后；ACK 为已受理，摘要可显示 Enable pending | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | Network |
| FM-54 | APN | W.cellular:577–585、630–687 | WS set → ack/config | net.apn | net.apn | ASCII 0–31 字节 | 保存后合并约 1 s 在线重拨 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | Network |
| FM-55 | 4G 用户名 | W.cellular:577–585、630–687 | WS set → ack/config | net.user | net.user | ASCII 0–31 字节 | 保存后合并约 1 s 在线重拨 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | Network |
| FM-56 | 4G 密码 | W.cellular:577–585、630–687 | WS set → ack/config | net.pass | net.pass | ASCII 0–31 字节 | 保存后合并约 1 s 在线重拨 | NVS | S；ACK 成功清空输入，回读只显示 Password set | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | Network |
| FM-57 | 4G 认证方式 | W.cellular:577–585、630–687 | WS set → ack/config | net.auth | net.auth | 整数 0–3：NONE/PAP/CHAP/两者 | 保存后合并约 1 s 在线重拨 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | Network |
| FM-58 | NTRIP 启用 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.enable | ntrip.enable | 布尔 0/1 | 保存，运行时连接/停流 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-59 | Caster 主机 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.host | ntrip.host | 0–63 ASCII 字节，字母数字、点、连字符 | 保存；运行时按新配置连接 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-60 | Caster 端口 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.port | ntrip.port | 整数 1–65535，默认 2101 | 保存；运行时按新配置连接 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-61 | 挂载点 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.mount | ntrip.mount | ASCII 0–31 字节 | 保存；非空挂载点方可发起流连接 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-62 | NTRIP 用户名 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.user | ntrip.user | ASCII 0–16 字节，无冒号 | 保存；运行时读取新凭据 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-63 | NTRIP 密码 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.pass | ntrip.pass | ASCII 0–16 字节 | 保存；运行时读取新凭据 | NVS | S；ACK 成功清空输入，回读只显示 Password set | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-64 | GGA 上送间隔 | W.cellular:577–585、630–687 | WS set → ack/config | ntrip.gga_interval | ntrip.gga_interval | 整数秒 0–60，0 关闭，默认 10 | 保存；运行时按新间隔发送 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-65 | RTCM 来源 | W.cellular:577–585、630–687 | WS set → ack/config | rtcm.source | rtcm.source | auto/phone/ntrip | 保存；运行时重新设置仲裁 | NVS | S | 范围错误本地提示；bad_value/unsupported/busy/failed/timeout → S | NTRIP |
| FM-66 | 查询 NTRIP 源表 | W.cellular:609–626、690–696 | WS cmd ntrip.table → ack.mounts | 读取已存 ntrip.host/port、net.enable | net.enable 控制卡片 | ≤15 个名称；每个最多 15 B | 即时查询 | 会话 | 4G Ready 且 caster 已保存才可查询；等待时可保存其他设置；仅接纳相同 caster 结果 | busy/failed/timeout/unsupported → toast；空表显示无可选挂载点 | NTRIP |
| FM-67 | 从源表选择挂载点 | W.cellular:596–608、694–696 | 选中只改草稿；保存走 ntrip.mount | ntrip.mount | ntrip.mount | 源表显示的名称 | 点击 Save 方生效 | 会话草稿 → NVS | 下拉选中填入挂载点并标 dirty | caster 改动、失联或空表隐藏；保存失败走 S | NTRIP |
| FM-68 | 设备运行时间 | SCHEMA:270 / fmtUptime:134 | status.dev.uptime_s | — | — | 整数秒，显示 d/h/m/s | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Diagnostics |
| FM-69 | 空闲与最低堆 | SCHEMA:271 / W.kv:497 | status.dev.heap_free/heap_min | — | — | 整数 B，显示为 B/1024 并标 KB | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Diagnostics |
| FM-70 | 最大连续空闲块 | SCHEMA:272 / W.kv:497 | status.dev.heap_largest | — | — | 整数 B，显示为 B/1024 并标 KB | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Diagnostics |
| FM-71 | 最后复位原因 | SCHEMA:273 / W.kv:497 | status.dev.reset | — | — | 字符串 | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | Diagnostics |
| FM-72 | 蓝牙白名单查看与计数 | W.whitelist:729–748 / btBadge:301 | status.bt.whitelist | — | — | MAC 文本数组，设备至多 4 项 | 收到即显示 | 会话快照 | 显示每条地址和 paired 数量，空表显示提示 | 缺失显示 -- | Bluetooth |
| FM-73 | 增加蓝牙白名单地址 | W.whitelist:721–728 | WS set → ack/status | bt.wl.add | bt.wl.add（UI 直接显示） | AA:BB:CC:DD:EE:FF，列表至多 4 项 | 保存；下次 BT 启动使用 | NVS | 自动格式化 MAC；重复提示；成功清空输入 | bad_value/busy/failed/timeout → toast；保持状态列表 | Bluetooth |
| FM-74 | 删除蓝牙白名单地址 | W.whitelist:743–746 | WS set → ack/status | bt.wl.del | bt.wl.del（UI 直接显示） | AA:BB:CC:DD:EE:FF，列表至多 4 项 | 保存；下次 BT 启动使用 | NVS | 逐行 Remove；ACK/status 更新列表 | bad_value/busy/failed/timeout → toast；保持状态列表 | Bluetooth |
| FM-75 | 下次蓝牙启动允许配对 | SCHEMA:278 / W.switch:341 | WS set → ack/config | bt.pair_next | bt.pair_next | 布尔 0/1 | 保存；下次 BT 启动消费 | NVS 一次性标志 | 打开开关后重启回 BT 时开配对窗口，成功消费清标志 | bad_value/busy/failed/timeout → T | Bluetooth |
| FM-76 | 控制台构建档位 | SCHEMA:286–287 / W.kv:497 | hello.console | — | — | dev/production/none | 收到即显示 | 会话快照 | 更新对应字段 | 缺失显示 -- | System |
| FM-77 | 退出并返回蓝牙 | SCHEMA:288 / W.action:565 / command:553 | WS cmd exit → ack/bye(exit) | — | — | 3 秒内二次确认 | 重启 | RTC 一次性记录 | 若有待保存 GGA 门控则先 flush；ACK 后重启，横幅与 bye 停止重连 | busy/failed/timeout → toast，操作失败留在配置页 | System |
| FM-78 | 无人连接后自动退出 | onMessage:1222–1230 | WS bye(idle)（仍有可达客户端时） | — | — | SoftAP 无终端默认 300 s，OTA 暂停计时 | 收到即显示 | 会话快照 | 设备重启回 BT；收到 bye 显示空闲关闭横幅 | 终端已离开热点时无法依赖浏览器收到退出通知 | System |
| FM-79 | 工厂解锁 | W.factory:752–761 / onMessage:1175、1285 | WS unlock → ack；hello.factory | — | — | 非空 token 字符串，受单帧限制 | 即时 | 当前 WS 会话 | 匹配即显示 SN/Reset，清空 token；断线清解锁 | bad_value/busy/timeout → toast；保持锁定界面 | Factory |
| FM-80 | 写入工厂序列号 | W.factory:763–773、783–785 | WS set → ack/config | factory.sn | factory.sn（UI 以 unlock 门控） | 1–16 个 ASCII 字母/数字/连字符 | 保存；当前 SN 配置刷新，旧会话 hello 名称维持至重连/重启 | 出厂 NVS | 输入有效且不同的 SN，再按 Write | locked/bad_value/busy/failed/timeout → toast | Factory |
| FM-81 | 恢复出厂设置 | W.factory:774–786 / confirmBtn:528 / command:553 | WS cmd freset → ack/bye(freset) | 用户设置集合 | — | 解锁且 3 秒内二次确认 | 擦用户设置并重启 | 用户 NVS；保留出厂与迁移状态 | 两次点击后发请求，成功显示重启横幅 | locked/busy/failed/timeout → toast | Factory |
| FM-82 | 固件槽位、版本与状态 | fetchOtaInfo:1239 / W.ota:797–802 / otaBadge:305 | GET /ota/info | — | — | running/project/part/state/other/max/busy | 收到即显示 | 会话快照 | 显示当前、另槽版本和状态，更新上限用于文件校验 | 404/非 200/非法 JSON/5 s 超时统一提示不支持 | Firmware |
| FM-83 | 选择固件与版本比对 | W.ota:830–873 / parseOtaHeader:199 | GET /ota/info + FileReader | — | 有效 OTA info | 选择 .bin；长 >288 B、≤max；魔数和项目匹配 | 选中即检查 | 会话 | 读取头、显示当前→目标与大小；同版本标警告；换文件清除武装 | 读取失败、头错误或超限给出红字并禁用上传 | Firmware |
| FM-84 | 上传固件与进度 | W.ota:825 / startUpload:898 / finishUpload:875 | POST /ota，application/octet-stream | — | 有效 OTA info | 合法 .bin；3 秒内二次确认；前端 45 s stall/180 s total | 写另一 OTA 槽；切 boot 后重启回 BT | 应用槽 flash / otadata | 显示上传→校验→成功；锁住配置，成功停止重连 | busy/state/length/too_large/bad_image/validate/timeout/flash/aborted → 行内及 toast；网络错误清进度并恢复 | Firmware |
| FM-85 | 切换到另一固件槽 | W.ota:827 / startRollback:976 | POST /ota/rollback | — | OTA info.other 非空且非 busy | 3 秒内二次确认；XHR 15 s | 切 boot 槽后重启 | otadata | 有可启动另槽时启用，成功提示版本并进入重启态 | no_valid_other/busy/flash 或网络错误 → 行内及 toast；前两项重读 info | Firmware |
| FM-86 | 卡片折叠与记忆 | buildCards:1021、1028–1030 | 浏览器 details / localStorage | rtk.card.<id> | — | 字符串 1/0，每卡 | 即时 | 浏览器本地存储 | 默认展开（Factory 默认折叠），回访恢复 | 存储不可用时静默用默认值；当次仍可折叠 | System（作用于各页面） |
| FM-87 | 系统浅/深色 | 无 JS 入口；index.html:6 / app.css:2–16 | CSS prefers-color-scheme | — | — | 系统 light/dark | 即时跟随 | 系统偏好 | 切系统主题，页面自动变色 | 无手动切换；默认基色为深色 | System |
| FM-88 | 强制门户打开配置页 | index.html；进入后 connect:1266 | DHCP option 114、DNS UDP 53、HTTP 302 → GET / | 编译时 RTK_WIFI_CAPTIVE_PORTAL | — | SoftAP IPv4 与探测 URI | 进入 Wi-Fi 模式即时 | 会话 | 关联后由系统探测进入本地配置页面 | DNS 启动失败继续提供 HTTP/302；DNS 畸形包丢弃；系统未弹窗可访问 AP 首页 | Overview |

设备配置键以 `components/settings/src/Registry.cpp:940–1028` 和 `main/app/SettingsBackend.cpp:273–385,388–466,518–614` 为据。GNSS 实际下发与保存见 `main/modules/gnss/GnssModuleCmds.cpp:218–264,382–430,505–537`、`main/modules/gnss/GnssModuleProbe.cpp:219–274`。基站自测期间改 RTCM 可能回 busy，V1 目录本身没有按 rover/base 隐藏行。 `main/modules/gnss/GnssModuleCmds.cpp:394–400`。

蜂窝保存与重拨见 `main/modules/storage/StorageModule.cpp:879–926,948–980,1017–1058`、`main/modules/net/NetModule.cpp:974–1005`、`docs/web/ws-protocol.md:85–93`。源表等待 33 s，设备允许一个网页等待者，kNet 查询可能短暂停流，已有 HIL 复测记录。实际源表网络查询槽位请以 N3 当前实现为准，协议旧段仍写槽 0。 `main/modules/web/WebModule.cpp:692–758`、`main/modules/net/NetModule.hpp:39–40`，`main/modules/net/NetModule.cpp:955–968,985–1005`，`docs/reports/N3-ntrip-table-reopen.md:104–107`。


蜂窝组每个成功写命令都经 Storage 增加 `configRev`，Web 再广播 config。页面只在对应 ACK 成功后标记该项清洁，下一条从仍脏的输入提交。因此验收应同时检查单项写后 config 同步和多项中途失败的已有提交。 `main/modules/storage/StorageModule.cpp:1195–1229`、`main/modules/web/WebModule.cpp:854–865,1046–1053`、`app.js:630–658,681–696`。

**V1 门控徽标口径**。页面据最近 fix 与卫星数推算 HOLDING/PASSING；实际 GGA 质量门控从包中验证质量和卫星数，并等待达标 streak 才恢复放行。徽标可在恢复窗口先显示 PASSING。 `app.js:237–241,297–299`、`components/gnss/src/GgaQualityGate.cpp:186–219`。

蓝牙白名单容量见 `components/link_core/include/core/Types.hpp:16`；同步写入、一次配对与恢复出厂的真实存储行为见 `main/modules/storage/StorageModule.cpp:467–485,644–679,701–743,746–771,1176–1185,1237–1257`。Factory Reset 文案写“Erases all settings”，设备实际擦用户命名空间并保留出厂数据与迁移状态。进入 Wi-Fi / 回蓝牙依赖 RTC 单次记录和重启；门户路由、DNS 和无终端计时见 `main/app/RadioMode.cpp:106–110,146–161`、`main/modules/web/WebServer.cpp:449–495,741–797`、`main/modules/web/WebDns.cpp:230–274`、`main/modules/web/WebIdleTimer.cpp:13–38`。

OTA 接口及失败见 `main/modules/web/WebOta.cpp:476–591`、`main/modules/web/WebOtaReply.hpp:31–55`。上传优先由后端校验并控制重启；前端的文件类型提示仅为选择器过滤，头/项目/长度另做检查。

## 设备接口存在、V1 无浏览器控件

| 接口 | 行为与 V2 对应页面 | V1 可见性 / mock |
| --- | --- | --- |
| `cmd save` | GNSS 配置写接收机模块 flash，独立于日常 NVS 自动保存；设备等待预算 6 s。GNSS / Data Output。 `main/modules/web/WebModule.cpp:43–45,656–660,829–839` | V1 无保存按钮或调用入口，mock 仅回成功，无法验证模块 flash。 |
| `cmd diag` | 8-bit/internal 堆、BootArena 台账，超出 1024 B 时保留总量并截断条目。Diagnostics。 `main/modules/web/WebDiagnostics.cpp:127–169` | V1 只显示 status 中的 free/min/largest，无 diag 请求或响应渲染；mock 不实现。 |
| `cmd diag.tasks` | Wi-Fi 常驻任务栈与高水位，有界编码失败时 ACK failed。Diagnostics。 `main/modules/web/WebDiagnostics.cpp:84–115,127–134`、`main/modules/web/WebModule.cpp:761–775` | V1 无任务表；mock 不实现。 |
| `status.dev.heap_int_free / heap_int_min` | internal-capability 堆状态。Diagnostics。 `main/modules/web/WebLogic.cpp:71–78` | V1 无显示；mock 构造对应字段。 |

## Mock 已覆盖与缺口

| 层次 | 已覆盖 | 未覆盖或与设备有差异 |
| --- | --- | --- |
| HTTP / 门户 | 分离的 HTML/CSS/JS/logo 路由、favicon 204、门户探测/未知 GET/非规范 Host 302。实测另用构建目录适配器提供固件同款 gzip 首页。 `tools/web_mock/web_mock.py:442–495,1217–1242` | DHCP/DNS/IPv4、OS 门户弹窗与 Wi-Fi LRU；默认 mock 首页按源文件分开送，logo 路由可访问但当前首页未引用 PNG。 |
| WS / 通用设置 | 握手、hello/config/status、rate 改后 caps、类型/错误/ID 验证、超长 1009、错误注入、丢 ACK 配置、`--gnss-none` 缺值测试入口。 `tools/web_mock/web_mock.py:686–825,829–899,949–978,1243–1477,1882–1900` | 实际设备的 TX/RX 邮箱背压、三会话管理、Origin 安全与无线断链行为；默认 mock 每秒都发 dev+gnss，设备逐组比较。源表和诊断没有对应 handler。 |
| GNSS | 速率/目录/输出/门控/星座/截止角，默认和 `--caps-cm680` 两档通过仓库自检。 `tools/web_mock/web_mock.py:168–223,970–1034,1245–1288` | 真实接收机 ACK、NVS 事务、回滚、工作模式及 F9P/ComNav 型号差异。mock setup 当前并不模拟实际接收机固件。 |
| 蓝牙与 Factory | 白名单增删、配对标志、解锁及 SN 设置、exit/freset ack/bye。 `tools/web_mock/web_mock.py:883–930,1035–1089` | mock 白名单受 JSON 大小而非真实 4 项约束；状态进程内保存，freset 模拟关闭请求连接，未擦真实设置，配对窗口未在下一次蓝牙启动消费；没有 SoftAP 空闲回落。mock 错 token 保留变量的旧解锁值，设备失败清锁。 |
| 4G/NTRIP | 可查看前端从 caps 控制卡片的行为；默认 mock 隐藏这张卡。 `tools/web_mock/web_mock.py:144–185,901–926,949–1089`，`app.js:659–666` | 未模拟蜂窝 caps/config/status、运行时启停/Ready 持久化、APN 重拨部分成功、source table 并发/空表/失败/重开链路、RTCM 仲裁。 |
| OTA | Mock 头/长度/大小、错误注入、慢传/断线、busy、模拟重启与切槽；Node DOM 夹具验证非法头、UTF-8、守卫、进度和各种错误、回滚交互。 `tools/web_mock/web_mock.py:497–684,1515–1864`，`tools/web_mock/e2e_ota_ui.mjs:514` 起 | 实际 flash、分区可启动性、完整 SDK 镜像验证、bootloader 30 s 确认、掉电与回滚。Node DOM 夹具提供逻辑覆盖，真实浏览器测量见基线报告。 |

## WV2-P5b 卫星与定位

| 页面 | WebSocket | 页面行为 | 可用性 |
| --- | --- | --- | --- |
| Satellites（FM-11） | `hello.caps.tele`、`tele.on/off`、`sats` | 显示在视、跟踪和参与解算数量；天空图、C/N₀、星座筛选及逐星详情（点击或键盘选择天空图标记）来自同一卫星快照，不提供卫星列表。 | 需要固件提供 `sats`。逐频点筛选为 REQUIRES BACKEND。 |
| Position（FM-10 / FM-12） | `hello.caps.tele`、`tele.on/off`、`pos` | 显示定位解、九位小数经纬度、两种高度、精度、DOP、差分及运动信息。精度趋势与 ENU 散点按用户要求（2026-12-01）不提供。 | 需要固件提供 `pos`。缺字段显示 Unavailable，VACC 为 REQUIRES BACKEND。 |

两页位于 Monitor 组，手机从 More 进入。两页共享一个连接级订阅，离开后退订，断开时清除快照和历史。Mock 的 `fixed`、`none` 场景有明确遥测能力，`normal` 可用于旧固件兼容性验证。详见 [遥测矩阵](WV2-P0b-telemetry-matrix.md)。

## 命令与结果

| 结果 | 命令与证据 |
| --- | --- |
| PASS | `git rev-parse HEAD`；`nl -ba main/web/ui/app.js` 分段、`nl -ba docs/web/ws-protocol.md`；使用 `rg -n` 和 `nl -ba` 对照 Web、Settings、GNSS、Storage、Cellular、RadioMode 源码。 |
| PASS | `python3 builds/web-artifacts/feature-rows.py`，生成 FM-01 至 FM-88。 |
| FAIL | 直接在默认沙箱运行下面三项 loopback 测试，均在创建 AF_INET socket 时收到 EPERM；经批准的本机回环复跑如下。 |
| PASS | `bash builds/web-artifacts/run-mock-checks.sh` 中的 `python3 tools/web_mock/web_mock.py --selftest`、`python3 tools/web_mock/web_mock.py --selftest --caps-cm680`、`node tools/web_mock/e2e_ota_ui.mjs`；退出码全为 0，日志在 `builds/web-artifacts/`。 |
| NOT_RUN | FM 真机验收。此处是 V1 行为审计及后续 V2 验收编号。 |

WV2-P0b FINISHED
