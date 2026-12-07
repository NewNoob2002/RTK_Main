# CA2 WebUI 实施报告

日期：2026-12-07  
工作树：`/home/gtc/.paseo/worktrees/08lepp8y/ca2-webui`（分支 `feat/ca2-webui`）  
范围：`main/web/app`、`main/web/ui`、`tools/web_mock`、`tools/hil/ca_test_tool.py`；未修改 C/C++、CMake、Kconfig 或冻结文件。

## 交付内容

### 前端

- `src/core/http.ts`
  - 新增 `CaTarget`、`CaState`、`CaInfo`、`CaAccepted` 与 `getCaInfo` / `uploadCa` / `deleteCa`。
  - 上传使用 `Content-Type: application/x-pem-file` 与可选 `X-Ca-Sha256`；仅在调用方未提供 `Content-Type` 时才设置默认 `application/octet-stream`，不会重复设置同一请求头。
  - 错误结果保留后端 `err` 与 `code`。
  - 新增纯 TypeScript SHA-256（`sha256Hex`），兼容明文 HTTP 下无 `crypto.subtle` 的环境。
- `src/pages/certs.ts`（新增）：系统 → 证书页面。
  - MQTT / NTRIP / HTTP 三个独立目标；状态徽章 `none` / `valid` / `expired` / `time_unknown`。
  - 展示 CN、到期日、大小、SHA-256（可复制）；PEM 选择、前端预检（空文件、>4096 B、非 PEM）、上传、删除二次确认。
  - 上传使用读取后的 `new Blob([bytes])`，保证提交字节与 `X-Ca-Sha256` 严格一致。
  - SHA-256 复制优先使用 Clipboard API；不可用时降级为离屏 `<textarea>` + `document.execCommand("copy")`。
  - 离线或独占操作（升级等）时禁止上传/删除/刷新；服务端错误码映射为可读文案。
  - 中英文文案位于 `en-a.ts` / `zh-a.ts`。
- 路由与导航：`core/router.ts`、`ui/shell.ts`、`pages/routes-a.ts` 增加 `#/system/certs`，位于 System 分组。
- `pages/factory.ts`：工厂解锁用的嵌套 fieldset 改用 `fieldset-reset`，避免与 shell 的 `.device-controls` 选择器重复（E2E 严格模式冲突）。
- 生成的 `main/web/ui/` 已同步（`app.js`、`app.css`、`index.html.gz`）。

| 文件 | 说明 |
|---|---|
| `main/web/app/src/core/http.ts` | CA API + 纯 TS SHA-256 + 错误码透传 + 单次 `Content-Type` |
| `main/web/app/src/pages/certs.ts` | 证书页、字节一致性、复制降级 |
| `main/web/app/src/core/router.ts` | 新路由 |
| `main/web/app/src/ui/shell.ts` | 导航项与 System 分组 |
| `main/web/app/src/pages/routes-a.ts` | 路由挂载 |
| `main/web/app/src/pages/system.ts` | 导出 `Readout` 供证书页复用 |
| `main/web/app/src/pages/factory.ts` | 消除重复 `.device-controls` |
| `main/web/app/src/ui/components/{controls,display}.ts` | 导出 `ButtonControl` / `BadgeControl` |
| `main/web/app/src/i18n/{en-a,zh-a}.ts` | 证书页文案（中英） |
| `main/web/app/src/styles/{layout,pages-a}.css` | fieldset 复位、SHA 展示样式 |
| `main/web/app/tests/unit/http.test.ts` | SHA-256 向量、CA 请求/错误码、单次 Content-Type 断言 |
| `main/web/app/tests/e2e/certs.spec.ts` | 证书页上传/元数据/过期/删除 E2E |
| `main/web/app/tests/e2e/fixtures/ca-{valid,expired}.pem` | E2E 证书夹具 |

### Mock

`tools/web_mock/web_mock.py`：

- `GET /ca/info?target=`、`POST /ca?target=`、`POST /ca/delete?target=`。
- 完整 §3.4 错误映射：`busy` 409/1、`size` 413/2、`digest` 400/4、`not_pem` 400/5、`not_ca` 400/6、`expired` 400/7、`storage` 500/8、`target` 400/9、`not_found` 404/10。
- X.509 最小 DER 解析：1–4 个 PEM 块、`basicConstraints CA:TRUE`、有效期、CN 提取；不返回 PEM。
- 调试开关：`--ca-busy`、`--ca-storage`、`--ca-time-unknown`。
- 原有 OTA/WS/场景 selftest 无回归。

### 测试工具

`tools/hil/ca_test_tool.py`：

- `gen --out DIR`：生成 §3.7 五类证书（valid、expired、leaf、big、garbage）及 SHA-256。
- `verify-http --base URL --dir DIR`：针对本地 mock 执行 20 项上传/查询/删除/错误码断言；不接触真实硬件。

## 评审修复

- **[High] 重复 `Content-Type`**：`exchange()` 先检查上传头中是否已有 `Content-Type`（大小写不敏感），仅在缺省时设置 `application/octet-stream`；`uploadCa` 只发送一次 `application/x-pem-file`。
- **[Medium] 哈希与提交字节一致**：PEM 读取后以 `new Blob([bytes])` 作为上传体，摘要、预检与请求体来自同一份字节。
- **[Low] 明文 HTTP 复制降级**：`navigator.clipboard` 不存在或写入失败时，使用离屏 textarea + `execCommand("copy")`，成功后仍播报 `SHA-256 已复制`。
- **[Medium] 自动化 E2E**：新增 `tests/e2e/certs.spec.ts`，覆盖进入 `#/system/certs`、上传有效 CA 后状态/CN/SHA-256、上传过期证书显示 `expired · 7`、删除二次确认后恢复未导入；并断言请求头 `Content-Type` 精确为 `application/x-pem-file`。
- `tests/unit/http.test.ts` 记录全部 `setRequestHeader` 调用，断言 `uploadCa` 的 `Content-Type` 只出现一次。

## 验证结果

| 门禁 | 结果 |
|---|---|
| `npm run typecheck` | PASS |
| `npm run lint` | PASS（`node scripts/lint.mjs` 退出 0） |
| `npm run lint:css` | PASS |
| `npm run check:cycles` | PASS |
| `npm run check:contrast` | PASS（124 对，最低 3.28） |
| `npm run build:ui` | PASS |
| `npm run check:dist` | PASS（5 个资源逐字节一致） |
| `npm test` | PASS（19 文件，182 测试） |
| `npm run e2e` | PASS（121 测试，含新增证书 E2E） |
| `tools/web_mock/pack.py` | PASS |
| `web_mock.py --selftest` | PASS（39 场景 + HTTP/WS/OTA selftest） |
| `ca_test_tool.py verify-http` | PASS（20 项） |
| `sha256sum -c docs/frozen.sha256` | PASS |

### 体积

- `main/web/ui/index.html.gz`：68,165 B → **72,380 B**（+4,215 B，+6.2%），占 73,728 B 上限的 **98.2%**。
- `pack.py`：raw 239,639 B，gzip 72,380 B / 73,728 B。

### 实测

- Mock 五证书联调：valid 上传/查询成功；expired → 7、leaf → 6、big → 2、garbage → 5；digest 不匹配 → 4；缺失删除 → 10；target 非法 → 9；三个目标互不影响。
- 浏览器实测（HTTP mock + 构建产物）：三目标状态徽章、中文界面、空文件/非 PEM/超限预检、删除确认、过期证书报错 `expired · 7` 均符合预期，无页面异常。
- `busy` 409/1、`storage` 500/8、`time_unknown` 接受过期证书后返回 `time_unknown`，均通过 Mock 实测。
- 新增 E2E 同时验证上传头未被拼接（精确 `Content-Type`）与 SHA-256 展示值。

## 环境说明

- 工作树共享的 `node_modules` 缺少 `package.json` 已声明的 `terser@5.51.4`，导致首次 `build:ui` 失败；已用 `npm install --no-save --package-lock=false terser@5.51.4` 恢复本地依赖，`package.json`/`package-lock.json` 未变更。
- 项目配置的 Chromium 路径 `builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome` 不存在；E2E 使用系统 `/usr/bin/google-chrome-stable`。
- `builds/web-artifacts/baseline/` 原本为空，视觉快照首次运行会报 “snapshot doesn't exist”；已在忽略目录 `builds/` 下生成基线后复跑，最终 121 项全部通过。CI 应使用项目固定的 Chromium 与正式基线。

## 未完成 / 后续

- 真实硬件 HIL（CA1 固件侧）未执行；本报告仅覆盖 mock 契约与前端。
- 未执行 `git commit` / `git push`（按任务约束）。
- 多证书根链仍按 §3.3 等待 HIL 确认后放开；当前 Mock 接受 1–4 个 CA 证书块，前端不限制数量。
