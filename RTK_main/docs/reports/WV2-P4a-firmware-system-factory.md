# WV2-P4a Firmware、System 与 Factory

基线提交 `eaeea7328a317a938371271c3ff31705e023d5bb`，独立 worktree 分支 `wv2/p4a`。生产 gzip 为 **35,493 B**，与同一工作区基线构建的 **27,515 B** 相比增加 **7,978 B**，通过 P4a 的 8,000 B 增量限额，余 **22 B**。两次独立构建的 5 个产物逐字节一致。共享脚本和旧测试仍以 P3 的 **32,768 B** 为上限，对应门禁失败。

## 文件

路径以 `main/web/app/` 为基准。

| 文件 | 内容 |
| --- | --- |
| `src/pages/routes-a.ts` | 接管 `firmware`、`system`、`system/factory` |
| `src/pages/firmware.ts` | 当前槽及备用槽信息、文件预检、确认、进度和错误状态 |
| `src/services/firmware-service.ts` | 精确项目字节匹配、跨路由 OTA 独占、同标签页的启动核对记录 |
| `src/pages/system.ts` | 只读设备信息、显示偏好、折叠复位、维护入口、退出确认 |
| `src/pages/factory.ts` | 会话授权、SN 草稿与回读、恢复出厂确认 |
| `src/i18n/en-a.ts`、`src/i18n/zh-a.ts`、`src/styles/pages-a.css` | 两套文案及窄屏文件输入布局 |
| `tests/unit/p4a-firmware.test.ts` | 镜像边界与启动确认条件 |
| `tests/e2e/p4a-firmware.spec.ts`、`tests/e2e/p4a-maintenance.spec.ts` | Playwright mock 回归、切页释放和审阅截图 |

## FM 验收

| FM | 位置与行为 | 对应用例 |
| --- | --- | --- |
| 76 | `system.ts` 的 Device 卡显示只读板型、固件、SN、蓝牙名与 `hello.console` | E-35 |
| 77 | `system.ts` 的退出确认经请求队列发 `cmd exit`。现有 transport 在成功 ACK 或 bye 后结束会话，ACK 超时显示结果未知 | E-25 |
| 78 | `system.ts` 提示无热点客户端时的空闲退出。现有 shell 显示 `bye idle` 并停止重连 | E-25 |
| 79 | `factory.ts` 仅以请求队列和设备会话授权为准，密码输入提交后清空，掉线回到 LOCKED | E-24、E-33 |
| 80 | `factory.ts` 使用 `settings.ts` 和 caps 校验 `factory.sn`，区分输入、在途和 config 回读，刷新保留脏草稿 | E-15、E-24 |
| 81 | `factory.ts` 二次确认清用户设置、重启和断 Wi-Fi，再经队列发 `cmd freset` | E-24 |
| 82 | `firmware.ts` 通过 `ctx.http.getOtaInfo()` 显示运行版、分区、状态、备用版和尺寸，错误有 Retry | E-23 |
| 83 | `firmware.ts` 与 `firmware-service.ts` 复用 `ota-header.ts` 读取 288 B，检查大小、魔数及项目字节，淘汰过期 FileReader 结果并提示同版本 | E-19 |
| 84 | `firmware-service.ts` 持有共享 `op` 令牌，`firmware.ts` 显示进度及逐码错误。已传完、设备受理和启动确认各有独立条件 | E-20、E-21、E-22、E-33 |
| 85 | `firmware.ts` 确认切槽影响，缺少可启动备用版时禁用，显示 `busy`、`no_valid_other` 及受理后重启 | E-23 |
| 86 | `system.ts` 的复位覆盖 Overview 和 P4a 的卡片记忆 | E-34 |
| 87 | `system.ts` 使用 `ui/preferences` 和现有 store 提供 Light、Dark、System 和语言切换，存储异常时保留当前内存设置 | E-26、E-27 |

## 与 V1 对照

| V1 基线 | P4a 行为及理由 |
| --- | --- |
| `app.js:1239–1263` 以 5 s 读取槽状态，失败统一提示不支持 | 沿用核心层 5 s 超时。Firmware 区分 404 与读取失败，提供 Retry，同时展示设备给出的镜像尺寸。 |
| `app.js:199–208,830–873` 校验 288 B 头、两处魔数、原始 UTF-8 项目字节、镜像大小及同版本 | 沿用原始字节匹配。区分空或截断、超限、错误头、项目不匹配。更换文件先撤销确认并关闭上传入口，再读取新头。保留同版本提示和完整版本字段宽度。 |
| `app.js:528–550,898–910,976–985` 三秒内确认，普通 WS 请求在途时禁止 OTA | Upload 和 Rollback 的对话框默认焦点在取消，支持 Esc，保留 3 s 窗口。实际发送前重新核对当前会话、文件、槽信息、共享 op 和请求队列。前端在 `pending_verify` 时先拦截上传，仍保留回滚入口。 |
| `app.js:910–973` 以 octet-stream POST，45 s 无进展和 180 s 总长超时，上传 100% 等待设备 | 沿用核心 XHR、同一请求体类型和超时。进度到文件实际字节数才显示 Verifying。只有 HTTP 200 且设备明确返回 `ok:true` 才显示 Accepted，并切换全局页头为 Rebooting。 |
| `app.js:875–894,1222–1229,1266–1307` 独占、上传中暂停自动重连，接受后显示重启横幅并停止重连 | op 独占跨路由持续，普通写入由 shell 和队列同时拦截。现有 Transport 在 OTA 中 WS 单独掉线时可能继续握手，前端仍保持全局 Upgrading 和写入锁。受理后终止该页自动重连。重新进入 Wi-Fi 配置并刷新同一标签页后，需匹配蓝牙名、项目、运行版本、目标版本和不同的有效运行槽，才能显示 Boot Confirmed。禁用会话存储或缺少证据时停在受理反馈。 |
| `app.js:943–973,987–1000` 按 OTA 码提示，连接错误文案判断旧版仍在运行 | 映射 `WebOtaReply.hpp` 的 9 个失败码与回滚 `no_valid_other`，保留原码，未知码原样显示。连接丢失时提示重连核对实际运行版。所有失败均由用户决定后续操作。 |
| `app.js:976–1015` POST 回滚、15 s 超时、无备用版或 busy 禁用，busy/no_valid_other 时重读信息 | 沿用同一端点、15 s 超时和重读，并在确认中明确重启和断 Wi-Fi。成功仅说明设备已受理切槽。 |
| `app.js:286–289,553–573,1222–1230` 只读控制台，两次点击退出，等待重启或 bye | System 增加集中设备只读数据、确认对话框、空闲提示和结果未知文案。终态由现有 Transport 管理。 |
| `app.js:752–786,1175,1285` 设备端解锁，V1 行内写 SN 和两次点击恢复出厂 | Factory 子路由单独展示授权状态，请求仍经设备鉴权。SN 以 config 回读确认。恢复出厂用明确后果的对话框，说明保留工厂 SN。 |
| `app.js:1021–1030` 卡片折叠记忆，主题仅跟系统 | 复用 P3 卡片和三态显示偏好。Factory 已是单独子页，授权卡默认展开，System 可复位当前分片及 Overview 的折叠。 |

## 验证

日志在 `builds/WV2-P4a/`。npm 命令从 `main/web/app/` 执行，Chromium 使用任务卡指定的二进制。固定 mock/陈列端口为 8791/8792，现有 `scenario.ts` 为各 E2E 场景启动独立的回环临时端口。

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `npm run typecheck` | PASS | 浏览器、配置及测试 TypeScript |
| `npm run lint` | PASS | 语法与安全成员检查 |
| `npm run lint:css` | PASS | CSS 兼容性与语义色 |
| `npm run check:cycles` | PASS | 源码依赖方向及无环 |
| `npm run check:contrast` | PASS | 78 组对比度 |
| `npm run check:fm` | PASS | 88 个 FM 归属和测试映射 |
| `npm run build` | FAIL | Vite、ES2017 解析及现有 `pack.py` 完成，P3 固定上限令脚本返回 1 |
| `npm run check:dist` | FAIL | 首份产物超过 P3 固定上限，脚本未到比较阶段 |
| `npm test` | FAIL | 构建前置步骤因 P3 固定上限停止 |
| `npm run e2e` | FAIL | 构建前置步骤因 P3 固定上限停止 |
| 独立 Vite `RTK_WEB_DIST_CHECK=1` 构建 | PASS | `repro.log` 记录 Vite 独立输出到 `builds/web-dist-check/` |
| `node scripts/build-post.mjs --check` | FAIL | 独立目录打包完成，P3 固定上限令脚本返回 1 |
| `cmp`、`sha256sum` | PASS | 对两份 HTML、JS、CSS、gzip、Logo 逐文件比对通过，哈希在 `dist.sha256` |
| Python 解压对照 | PASS | 内联 JS、CSS 与入口文件一致，压缩页无开发调试 API、分离资源链接或外部资源引用 |
| `node node_modules/vitest/vitest.mjs run --configLoader runner` | FAIL | 101 项 PASS，含 8 项 WS 集成及 2 项新增单元。唯一失败为旧 `syntax.test.ts:30` 中的 P3 gzip 上限 |
| `npm run build:gallery` | PASS | 生成独立陈列构建 |
| `node node_modules/@playwright/test/cli.js test --workers=4` | PASS | 49 项 PASS，含原有用例、16 项 P4a、E-01、两套视觉回归、8 个视口和 50 轮切页订阅/定时器稳定性 |
| `python3 -B tools/web_mock/web_mock.py --selftest` | PASS | 原版 mock 的 28 场景及 HTTP、WS、OTA 自检 |
| `sha256sum --quiet -c docs/frozen.sha256`、`git diff --check`、冻结路径差异检查 | PASS | 冻结清单、输入空白检查及 V1、mock、CMake 写入边界 |
| `build:ui`、ESP-IDF/HIL、WebKit、Firefox、门户真机、30 分钟 soak | NOT_RUN | 分片不写固件 UI，验收在前端构建及 Chromium mock 完成 |

`builds/web-artifacts/p4a-screens/` 有 12 张截图。每页覆盖 390×844、1440×900 与 Light、Dark，已核对 PNG 尺寸。截图使用 mock，Factory 截图为锁定态。E-24 的口令为测试夹具专用值。

## 需 Architect 处理

1. 合并 P4 时统一 `main/web/app/scripts/build-post.mjs:58` 与 `tests/unit/syntax.test.ts:30` 的阶段预算。建议保留生产 65,536 B 硬限，对 P4a/P4b 的增量用各自基线单独验收。合并更新门禁后重跑四条受影响的 npm 命令。
2. Chromium 131 对 mock 复用连接上的 HTTP 408 出现隐式 POST 重发。直接跑连续错误场景时，超时步骤收到下一码 `aborted`，见 `builds/WV2-P4a/e2e-408.log`。正式 E-21 只在 408 步使用 Playwright 转交 Python mock 的第一份真实响应，其余码走普通浏览器请求。应用每次确认只调用一次 XHR。固件上传失败应答已附 `Connection: close`，该行为在真实固件与浏览器组合上仍需验证。若设备观察到重复 POST，需从共享 HTTP 与固件协议层评估去重。
3. Transport 缺少在独占操作期间暂停 WS 退避并能在失败后恢复的接口。当前分片以共享 op 保持写入锁和页头状态，建议 Architect 在共享 transport 验证 OTA 场景后补暂停/恢复。启动入口的首次 `GET /ota/info` 当前未缓存，直接进入 Firmware 另做一次新读取。可让共享 HTTP 层复用首次请求并在换会话时失效，保持 E-01 Overview 的 3 请求行为。
4. 合并时把 P4b 卡片 ID 补入统一的折叠复位，并由 Architect 处理 V1 OTA FakeDOM 夹具退役。该夹具还包含 V1 横幅 CSS 和原本同屏显示的配置控件断言。原版 mock 缺 SoftAP 空闲 bye，E-25 在真实 mock 握手后从 Playwright 注入协议定义的 idle 帧，只验证浏览器的终态。固件允许回滚到不同项目的旧镜像，本页对项目不匹配的重连保留受理证据，避免作出启动确认。

WV2-P4a FINISHED
