# 任务卡 FS1 — 围栏测试网页创建设备 MQTT 账户
状态：进行中（2026-12-24）
分支：`feat/fence-device-accounts`（独立 worktree）

## 目标
测试与中试时，在围栏测试网页上即可创建设备：登记 SN 的同时生成 MQTT 账户，支持批量、重置、删除，并能下载 CA，不再需要登录 VPS 执行脚本。

## 授权
- 上板 / 串口 HIL：否
- 外部账户与测试服务器：用户 2026-12-24 授权部署到香港测试 VPS 试用；凭证只写 VPS 的 `.env` 与 `accounts.env`
- 跨工程：`server/fence-test`；`RTK_main/docs/handoff/mqtt-self-hosting/examples/add-device.sh`（保留名检查）
- `server/fence-test/AGENTS.md` 规定不为生产需求加功能：用户确认本功能限于测试与中试，正式平台仍为 ThingsBoard
- 冻结文件、依赖、预算阈值、版本号：未授权，不改
- push、开 PR：用户 2026-12-24 授权；合入 `main` 须用户再确认

## 范围与设计
- `accounts/account_service.py`：与 broker 同机的小服务，仅监听内网，Bearer 令牌，只开放账户操作。fence-svc 对公网开放，不给它 Docker 或密码文件权限。
- fence-svc：`/api/accounts*`，沿用登录与同源校验。
- 前端：单台创建默认同时生成账户；批量创建、一次性密码弹窗、CSV 导出、CA 下载。
- 设备协议与固件不变。

## 验收
- 门禁：`run_gates.sh --skip-idf`（不改固件，IDF 项 NOT_RUN）
- 主机测试：`src/test/accounts.test.ts`；Playwright 步骤“批量创建设备账户”
- 真实 mosquitto 2.1.4：创建后可登录，重置/删除后旧密码失效、旧连接断开
- 测试 VPS：网页创建临时账户并实际登录 8883，随后删除

## 文档影响
`server/fence-test/README.md`、`.env.example`。协议与交接包接口无变化。
