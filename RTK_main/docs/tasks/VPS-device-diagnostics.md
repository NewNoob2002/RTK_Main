# 任务卡 VPS-device-diagnostics — VPS 测试页面按设备诊断

状态：进行中（2026-12-25）
分支：`feat/vps-device-diagnostics`（独立 worktree）

## 目标

在 VPS 测试页面按设备显示 NTRIP、HTTP 和 MQTT 会话、最近错误和断开方。通过内核监听表检查端口，隔离公网扫描噪声。

## 授权

- 用户于 2026-12-25 批准推送特性分支、开 PR、CI 通过后合入 `main`。
- 用户同日批准备份后部署到测试 VPS。部署保留现有 `.env`、`Caddyfile` 和证书，继续通过 `admin.env` 和 `state.json` 读取 cert-lab 凭据。
- 跨工程范围为 `server/fence-test/` 的 cert-lab 与配套测试页面。上板、串口 HIL、ExternalSpeak、冻结文件、组件依赖表、预算阈值与版本号均不在授权范围。

## 范围与设计

cert-lab 汇总监听器会话及 Mosquitto 日志。设备身份优先取自报标识，可按近期 MQTT 会话的公网 IP 推断。原端口、管理 API 路径及 `state.json` 格式沿用。

## 验收

- 后端在 Python 3.12、3.14 运行 unittest 并通过 Ruff `F,E9,B` 检查。
- 合入前执行仓库门禁。部署前备份，部署后通过 VPS 测试页面核对各服务状态及诊断数据。
- 不涉及固件或串口 HIL。

## 文档影响

同一 PR 同步 `server/fence-test/README.md` 的测试页面使用说明与 `docs/dev/doc-map.md` 的 cert-lab 映射。
