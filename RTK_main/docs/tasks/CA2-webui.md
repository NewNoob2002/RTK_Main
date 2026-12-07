# 任务卡 CA2 — WebUI V2 证书管理页、离线 Mock 与 CA 测试工具

- **日期**：2026-12-07
- **执行代理**：`omp-deepseek`（`omp / magpie/workbuddy/deepseek-v4.1-flash`）
- **分支 / 工作树**：`feat/ca2-webui`
- **权威规范**：`docs/handoff/sw-2026-12-08/P2-software-handoff.md`（§3.1–§3.7）
- **边界分工**：本卡只改 `RTK_main/main/web/app/**`、`RTK_main/main/web/ui/**`、`RTK_main/tools/web_mock/**` 与 `RTK_main/tools/hil/` 下的 CA 测试辅助脚本，**禁止修改任何 C/C++/CMake/Kconfig/冻结文件**（固件侧由并行任务卡 `CA1-fw-core.md` 独占）。

## 1. 目标与范围

### 1.1 WebUI V2 证书管理页（`RTK_main/main/web/app/`）
- **HTTP 客户端扩展（`src/core/http.ts`）**：
  - 新增 `CaTarget = "mqtt" | "ntrip" | "http"`、`CaState = "none" | "valid" | "expired" | "time_unknown"`、`CaInfo` 接口与 3 个方法，严格对齐 §3.4 / §3.5 契约：
    - `getCaInfo(target: CaTarget)`: `GET /ca/info?target=<target>`
    - `uploadCa(target: CaTarget, pemBytes: Uint8Array, sha256Hex: string)`: `POST /ca?target=<target>`，请求头 `Content-Type: application/x-pem-file` 与 `X-Ca-Sha256: <64位小写hex>`
    - `deleteCa(target: CaTarget)`: `POST /ca/delete?target=<target>`
  - **关键约束（非 HTTPS SoftAP 兼容）**：设备热点地址为明文 `http://192.168.10.12/`，浏览器在非安全上下文中 `window.crypto.subtle` 为 `undefined`。必须在前端实现轻量级纯 TypeScript SHA-256（无外部依赖，≤60 行）计算 `X-Ca-Sha256`，不得只依赖 `crypto.subtle`！
  - 错误解码保留服务器返回的 `err` 与 `code`（§3.4：1=`busy`、2=`size`、4=`digest`、5=`not_pem`、6=`not_ca`、7=`expired`、8=`storage`、9=`target`、10=`not_found`），映射清晰的中英文提示。
- **路由与导航**：
  - 在 `src/core/router.ts`、`src/ui/shell.ts`、`src/pages/routes-a.ts` 的「系统 / System」分组下新增证书管理页（如 `#/certs` 或 `#/system/certs`，在侧栏 System 分组内紧邻 Firmware / System 呈现，并在「系统 → 维护」或「网络」页也可顺畅到达）。
- **页面功能（`src/pages/certs.ts` + 对应样式与 i18n）**：
  - 展示三类目标（**MQTT**、**NTRIP**、**HTTP**）各自的证书卡片或清晰分段切换：
    - 证书状态徽章：`none`（未导入）、`valid`（有效）、`expired`（已过期或未生效）、`time_unknown`（设备时间未知）。
    - 已导入时显示：Subject CN、到期日（`not_after`）、大小（字节）、SHA-256 摘要（支持复制/折行展示）。
    - 文件上传：支持选择 `.pem`/`.crt`/`.cer` 文件，前端预检（非空、≤4,096 B、包含 `-----BEGIN CERTIFICATE-----`），计算 SHA-256 后提交 `POST /ca?target=...`；上传中禁用重复提交，成功刷新该目标状态，失败按 §3.4 错误码展示人类可读的中文/英文原因。
    - 删除按钮：弹窗二次确认（特别是 MQTT 目标提示「删除后 MQTT TLS 将无法连接」），确认后调用 `POST /ca/delete?target=...` 并刷新状态。
    - 离线或设备处于其他独占操作（如 OTA）时禁用上传/删除操作。
  - **i18n**：同步补齐 `src/i18n/en*.ts` 与 `src/i18n/zh*.ts`（保持现有键检查/lint 通过）。
  - **体积门禁**：遵循 `docs/PROGRESS.md` 与 `scripts/check-dist.mjs` 的 `index.html.gz` 硬上限 **≤ 73,728 B**（当前 67,687 B，余量 ~6,041 B；请保持代码和样式精炼，控制新增 gzip 体积）。执行 `npm run build:ui` 更新 `RTK_main/main/web/ui/`。

### 1.2 离线 Mock 服务器（`RTK_main/tools/web_mock/web_mock.py`）
- 仅使用 Python 标准库（必要时调用本机 `openssl` 做真实 X.509 校验，找不到 `openssl` 时给出清晰回退），实现 §3.4 / §3.5 三个端点：
  - `GET /ca/info?target=<mqtt|ntrip|http>`
  - `POST /ca?target=<mqtt|ntrip|http>`（校验 target、1–4096 B、`X-Ca-Sha256`、PEM 块与 X.509 `CA:TRUE` 与有效期，支持 `--scenario` 或模拟错误以便 E2E 覆盖全部错误码！）
  - `POST /ca/delete?target=<mqtt|ntrip|http>`
- 确保原有 `web_mock.py` 全部场景与现有 Playwright/Vitest 测试无回归。

### 1.3 标准测试证书生成与验证脚本（`RTK_main/tools/hil/`）
- 新增 `RTK_main/tools/hil/ca_test_tool.py`（纯 Python 标准库 + 本机 `openssl`）：
  - `gen --out <dir>`：按 `P2-software-handoff.md` §3.7 精确生成 5 个标准测试文件（`ca-valid.pem`、`ca-expired.pem`、`leaf.pem`、`big.pem`、`garbage.pem`）并打印每个文件的字节数与 SHA-256。
  - `verify-http --base http://192.168.10.12 --dir <dir>`：针对 mock 或真机 HTTP 接口逐一跑完 5 类证书上传 + `/ca/info` + `/ca/delete` 断言并输出 `PASS/FAIL` 汇总表（严禁在任务执行期间访问真实串口或真机，仅针对本地 `web_mock.py` 运行验证！）。

## 2. 约束与门禁

- **冻结文件校验**：`sha256sum -c docs/frozen.sha256` 必须 100% PASS。
- **前端全量门禁**（在 `RTK_main/main/web/app/` 执行）：
  - `npm run typecheck`
  - `npm run lint`
  - `npm run lint:css`
  - `npm run check:cycles`
  - `npm run check:contrast`
  - `npm run build:ui`
  - `npm run check:dist`（验证 `index.html.gz <= 73,728 B`）
  - `npm test`（Vitest 全通过，新增 pure-TS SHA-256、HttpClient CA API、证书页逻辑单测）
  - `npm run e2e`（Playwright E2E 全通过，新增证书页上传/错误码/删除流程用例，覆写/覆盖 5 类测试证书场景）
- **打包验证**：运行 `python3 RTK_main/tools/web_mock/pack.py --ui-dir RTK_main/main/web/ui --out RTK_main/builds/ca2-pack/index.html.gz` 验证与 CMake 打包一致。
- **授权边界**：严禁安装新 npm/pip 依赖、严禁修改 C/C++ 文件或冻结文件、严禁 `git commit`/`git push`、严禁操作真实硬件设备。

## 3. 交付报告

撰写 `RTK_main/docs/reports/CA2-webui.md`，记录：
- 改动文件清单；
- `index.html.gz` 前后体积对比（距 73,728 B 余量）；
- 全部命令执行结果（逐项 `PASS/FAIL/NOT_RUN`）；
- `ca_test_tool.py` 针对本地 `web_mock.py` 的 5 证书联调结果；
- 未决项或与固件侧（CA1）的对接注意事项。
