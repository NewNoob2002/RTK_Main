# server/fence-test 规则

围栏 MQTT 测试服务端（fence-svc）、设备模拟器与双向一致性工具。用法见 `README.md`，仓库级规则见 `../../AGENTS.md`。

- **仅限测试环境**：单账户、无多租户、无生产级加固。生产平台是公司的 ThingsBoard，不得把本服务当作生产服务，也不要为了生产需求在这里加功能。
- **协议**：协议的权威定义在 `RTK_main/docs/protocol/mqtt_fence_protocol.md` 与 `RTK_main/docs/protocol/mqtt/`（Schema 与向量）。`protocol/` 只是它的实现，两者要在同一 PR 改，Ajv 直接加载仓库里的 Schema。
- **环境**：Node ≥ 22.13，用 `npm ci` 安装（锁文件入库），不要用 `npm install` 改锁文件，除非任务就是升级依赖。新增依赖需授权。
- **验证**：
  - 门禁 G2-fence-test 跑 `npm run typecheck`、`npm run build`、`npm test`（vitest）。
  - `npm run test:e2e`（Playwright）和 `conformance` 实测不在门禁内，用到时在报告里单独写结果。
- **凭证与部署**：配置从 `.env.example` 复制成 `.env`（已在 gitignore 中）。管理员密码、MQTT 与 ThingsBoard 令牌不入库。部署到测试 VPS 或连接真实平台需授权。
- **前端**：渲染一律用 `textContent`（防 XSS），不要引入 `innerHTML` 拼接。
