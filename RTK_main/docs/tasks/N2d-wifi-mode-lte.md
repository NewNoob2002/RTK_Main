# N2d — Wi-Fi 配网模式下允许 4G 上电与网页启用

- 分支/工作树：继续在 `feat/n2-ntrip`（`../RTK_Main-n2`），基线 = 本卡提交（父提交 bebd372，N2c 门禁 45/45 已过）。N2–N2d 一起 HIL 后再合入 main。
- 门禁：`tools/ci/run_gates.sh --prefix n2d --base 60b2218`（先 `. ~/esp/esp-idf/export.sh`）。
- 报告：`docs/reports/N2d-wifi-mode-lte.md`；完成时最后一行单独输出 `N2D-FINISHED`。
- 冻结文件只允许追加；不改 `frozen.sha256`（由我重算）、ADR、PROGRESS。

## 用户已定（2026-11-27）
- N2c 待裁决 1：0x11 只回前 15 个挂载点 —— **接受**，不改协议。
- N2c 待裁决 2：蜂窝板 4G 关闭时启动多占约 11 KB —— **接受**。
- N2c 待裁决 3：**配网网页也要能打开并配置 4G**。后续网页还会经 4G 拨号或 Wi-Fi STA 上网来配置 NTRIP、MQTT 等，因此 Wi-Fi 配网模式不再强制 4G 断电。

## 现状
- `main/modules/net/NetPolicy.hpp:49` `out.powerAllowed = !in.wifiConfig && !in.shutdown;`（来源 N1 复审 #7，非 ADR 条款），`NetModule.cpp:588/911` 与 `main/app/BootBuffers.cpp:56/91/234/258` 在 `kWifiConfig` 下不分配 NetBlock/kNet 栈/蜂窝 UART。
- N2c：网页开启走“待确认”路径，PDP Ready 后才持久化 `net.enable=1`；配网模式无 PDP，所以网页开启永远不落盘。

## 范围
1. **策略**：`kWifiConfig` 下按 `net.enable` 与低电/关机规则正常上电拨号；删除 wifiConfig 断电条件（关机、低电规则不变）。主机测试更新 NetPolicy 用例。
2. **资源**：蜂窝板在 `kWifiConfig` 下同样启动分配 NetBlock、kNet 栈与蜂窝 UART（该模式已释放 BTDM 内存，余量充足）；报告给出配网模式启动 free/min 估算。
3. **网页启用**：网页开启与 Nav/控制台同一路径，配网模式下 PDP Ready 后持久化 `net.enable=1`；关闭立即生效并持久化；APN/用户名/密码/鉴权在线变更沿用 N2c 运行期重拨。网页状态区显示 4G phase/SIM/CSQ/IP（若已有接口则复用）。
4. **NTRIP**：配网模式下 4G Ready 后，网页可拉源表（复用现有 kNet 拉表）与保存 NTRIP；是否在配网模式下启动 RTCM 流按现有 RTCM 来源仲裁执行，报告说明。
5. **共存检查**：Wi-Fi SoftAP 与 4G 同时工作时的峰值电流、UART 与 kNet 调度不新增约束；报告列出需 HIL 观察项（掉压、SoftAP 掉线）。
6. **文档**：如 `docs/protocol` 或网页接口文档有 4G 相关说明，只追加。

## 不做
- Wi-Fi STA 上网、MQTT（后续单独卡）；0x11 容量；Flash 优化；BLE。

## 约束
- 运行期无堆；DRAM 静态增量 ≤ 512 B，IRAM 0；Flash 报告即可。ADR-0018 单写者；密码不出现在日志/网页读回。

## 验收
- 门禁全绿（G1 除冻结追加）；新增主机测试在 bebd372 上失败：配网模式允许上电、关机/低电仍断电、配网模式启动分配、网页启用在 PDP Ready 后落盘。
- HIL（我执行）：进入配网模式，网页开启 4G → 拨号成功 → 重启进蓝牙模式确认已启用；网页关闭 4G 立即断电；网页改 APN 在线重拨；网页拉源表成功。
