# WebUI V2 围栏与 MQTT 表单优化

- 分支 `feat/web-fence-polish`，基线 `b5535df`。
- 协议依据为 `docs/web/ws-protocol.md` §10.3 第 3 节，gzip 预算依据为 ADR-0026 §7。

## 实现

- `#/fence` 的整套版本、报警和主报警槽改为紧凑的三列指标。槽位表和编辑选项用 `#编号 · 当前模式` 显示类型，随报警档案加载和刷新更新。列表提示类型 0–15 对应报警档案 0–15，控制声、光、振动和闪烁节奏。
- 空槽可新建围栏，已有槽可编辑属性和十进制度坐标。支持新增、删除及按多行 `lat,lon` 批量替换顶点。离线 SVG 随输入重绘，并保留顶点序号。批量替换会在应用前校验坐标格式和范围。
- 保存按量化后的 E7 点序列判断坐标变化。已有槽仅修改属性时发送 `fence.patch`。新建或修改坐标时发送 `fence.put`，校验 3–40 点、WGS-84 范围及首尾不重合。每帧最多 16 点，首帧携带完整元数据，后续帧在上一帧 ACK 后发送。外部修改时保留 Reload / Overwrite 提示。
- `#/network` 的 MQTT 表单按启用与 TLS 开关、主机与端口、密码与间隔分成三行，浏览器用例验证了 1280 px 和 360 px 下的同行对齐。
- `web_mock` 按 WebSocket 隔离草稿，末页通过才写入内存槽位并更新版本、来源和改动日志。自测覆盖单页写入、40 点分页读回、重复名称、非法坐标与总点数、错序、断连及其他连接无法续写。

## 文件与产物

- `main/web/app/src/pages/` 下的 `fence.ts`、`fence-model.ts`、`fence-vertices.ts` 和 `network.ts`。
- `main/web/app/src/styles/` 下的 `fence.css` 和 `pages-b.css`，以及 `src/i18n/` 下的中英文围栏词条。
- `main/web/app/scripts/build-post.mjs`、`tests/unit/syntax.test.ts`、`tests/e2e/fence.spec.ts` 和 `tests/e2e/p4b-pages.spec.ts`。
- `tools/web_mock/pack.py`、`tools/web_mock/web_mock.py`，以及重新生成的 `main/web/ui/app.css`、`app.js`、`index.html.gz`。

gzip 硬上限从 65,536 B 提至 73,728 B。基线 gzip 为 65,494 B，本次 Zopfli 产物为 67,687 B，增加 2,193 B，距新上限 6,041 B。标准库 gzip 回退产物为 70,951 B。构建与测试沿用现有依赖版本，缺少的构建依赖来自经锁文件完整性校验的本机缓存。

## 验证

| 命令 | 结果 |
| --- | --- |
| `npm run typecheck` | PASS，应用和测试类型检查通过 |
| `npm run lint` | PASS |
| `npm run lint:css` | PASS |
| `npm run check:cycles` | PASS |
| `npm run check:contrast` | PASS，124 组 |
| `npm run check:fm` | PASS，88 条 |
| `npm run build:ui` | PASS，`index.html.gz` 为 67,687 B，低于 73,728 B |
| `npm run check:dist` | PASS，两次独立构建与入库的 5 项产物逐字节一致 |
| `python3 -I tools/web_mock/pack.py` | PASS，采用预压缩件，与入库 gzip 逐字节一致 |
| `npm test` | PASS，19 个文件、174 个用例 |
| `npm run build:gallery` | PASS |
| `npx --no-install playwright test --workers=6` | PASS，120 个用例，含视觉快照。使用本机 Chromium 和独立测试端口 |
| `python3 -I tools/web_mock/web_mock.py --selftest` | PASS，39 个场景及 HTTP、WebSocket、OTA 自测 |
| `sha256sum -c docs/frozen.sha256` | PASS，168 项 |
| `git diff --check` | PASS |

## 验证范围

浏览器和 mock 的测试覆盖协议报文与页面交互。真机分片写入、断电持久化和 MQTT `fence.changed` 未做实测，部署坐标写入功能需要实现 `fence.put` 的固件。
