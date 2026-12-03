# WP-FENCE-SRV S3 交付简报

2026-12-03，分支 `feat/srv-s3`，基线 `b5535df`。S3 交付 MQTT 测试服务前端坐标编辑及公司平台交接文档。适用设备为历史 S2/F3b HIL 的 P2 v1.41（ESP32 / ESP-IDF 6.1）。本次验证环境为 Node.js 26.13.0、系统 Chrome、进程内 Aedes broker 和设备模拟器。

## 改动

- `server/fence-test/web/` 的围栏编辑页支持逐点编辑纬度和经度、手动添加单点、批量粘贴 `lat,lon`、删除和调整顺序。列表与 Leaflet 多边形和编号标记双向同步。地图和列表统一按 `caps.limits.max_points`、坐标范围及 `1e−7` 度量化的首尾重合规则校验，批量错误时整批保留待修正文本。P2 围栏 Type 选择和列表显示对应的 Alarm Profile 0–15，保存沿用原版本 `if_ver`。
- `server/fence-test/web/test/coordinates.test.ts` 新增 11 项坐标校验用例，`server/fence-test/test/e2e/run.mjs` 增加列表与地图联动测试并读取模拟设备记录，校验顶点顺序和 Type 落盘。
- [平台交接清单](../handoff/wp-fence-srv/README.md) 索引冻结协议 v1.0.1、Schema、向量和自检器，附平台实现、双向一致性测试、已知限制三份指南。文档交接归档按清单导出，`server/fence-test/` 服务及前端源码留在项目仓库。

## 验证

| 命令或场景 | 结果 |
| --- | --- |
| `npm ci --offline --no-audit --no-fund` | PASS，本地缓存按 lockfile 安装。 |
| `npm test` | PASS，8 个测试文件、210/210 项。 |
| `npm run typecheck`、`npm run build` | PASS，服务与前端类型检查、编译及打包。 |
| `npm run test:e2e` | PASS，15/15 项。报告和截图位于 `server/fence-test/test-results/`。 |
| 独立 CLI `server --slow`、`device --write --slow` | PASS，参考服务 12/12、模拟设备 31/31，均无跳过，含 40 点分页和事务超时。 |
| `(cd RTK_main && sha256sum -c docs/frozen.sha256)` | PASS，168/168 项。相对 `b5535df`，`RTK_main/main/`、`RTK_main/components/`、`RTK_main/docs/protocol/` 与冻结清单自身的 diff 为空。 |
| 交接归档解包自检 | PASS，7/7 项协议散列、25 处相对文件链接。`uv run --offline --with 'jsonschema>=4.18' --with referencing python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py` 的 5 组检查均通过。归档成员中无 `server/`。 |
| `git diff --check` 与暂存区校验 | PASS。 |
| 公司平台、固件构建与本轮真机复测 | NOT_RUN。沿用 [S2 MQTT HIL](WP-FENCE-SRV-HIL.md) 与 [F3b Web/WS HIL](F3b-HIL.md) 记录。真机掉电、外场报警、声光振目视校准及 F3b 手机浏览器实机验证见 [已知限制](../handoff/wp-fence-srv/KNOWN-LIMITATIONS.md)。 |
