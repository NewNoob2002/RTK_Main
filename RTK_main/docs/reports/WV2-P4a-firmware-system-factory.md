# WV2-P4a Firmware、System 与 Factory

分支 `wv2/p4a`。P4 起点 `eaeea7328a317a938371271c3ff31705e023d5bb` 的 gzip 为 **27,515 B**，评审修复前 worktree 已合并 `9c99861` 的生产门禁和 `b04c01e` 的 Transport 接口。最终 gzip 为 **36,149 B**，相对 P4 起点增加 **8,634 B**，通过本轮放宽的 9,500 B 增量限额，余 **866 B**。两次独立构建的 5 个产物逐字节一致。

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
| `tests/unit/p4a-firmware.test.ts`、`tests/unit/p4a-system.test.ts` | 镜像边界、OTA 状态机、超时、启动确认与 WS 结果文案 |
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
| `app.js:875–894,1222–1229,1266–1307` 独占、上传中暂停自动重连，接受后显示重启横幅并停止重连 | op 独占跨路由持续，普通写入由 shell 和队列同时拦截。上传启动暂停 WS 重连，close 和 bye 在暂停期间均可恢复。失败、中止或卸载 Firmware 页时恢复 Transport，离开路由仍保留在途 HTTP 和全局写入锁。受理后终止该页自动重连。重新进入 Wi-Fi 配置并刷新同一标签页后，需匹配蓝牙名、项目、运行版本、目标版本和不同的有效运行槽，才能显示 Boot Confirmed。禁用会话存储或缺少证据时停在受理反馈。 |
| `app.js:943–973,987–1000` 按 OTA 码提示，连接错误文案判断旧版仍在运行 | 映射 `WebOtaReply.hpp` 的 9 个失败码与回滚 `no_valid_other`，保留原码，未知码原样显示。连接丢失时提示重连核对实际运行版。所有失败均由用户决定后续操作。 |
| `app.js:976–1015` POST 回滚、15 s 超时、无备用版或 busy 禁用，busy/no_valid_other 时重读信息 | 沿用同一端点、15 s 超时和重读，并在确认中明确重启和断 Wi-Fi。成功仅说明设备已受理切槽。 |
| `app.js:286–289,553–573,1222–1230` 只读控制台，两次点击退出，等待重启或 bye | System 增加集中设备只读数据、确认对话框、空闲提示和结果未知文案。终态由现有 Transport 管理。 |
| `app.js:752–786,1175,1285` 设备端解锁，V1 行内写 SN 和两次点击恢复出厂 | Factory 子路由单独展示授权状态，请求仍经设备鉴权。SN 以 config 回读确认。恢复出厂用明确后果的对话框，说明保留工厂 SN。 |
| `app.js:1021–1030` 卡片折叠记忆，主题仅跟系统 | 复用 P3 卡片和三态显示偏好。Factory 已是单独子页，授权卡默认展开，System 可复位当前分片及 Overview 的折叠。 |

## 评审修复

依据 `builds/web-artifacts/reviews/WV2-P4a-review.md`。本轮只改分片源码、测试和报告。

| 评审项 | 修复与证据 |
| --- | --- |
| FAIL-1 | 陈列用例的缺省端口与 Playwright 配置统一为 8788。实际门禁使用分片端口 8791/8792。 |
| FAIL-2 | `FirmwareOperation` 发送上传前调用 `suspend()`。失败和中止释放 op 并 `resume()`，受理调用 `leave()`。Firmware 路由卸载恢复 Transport，并保留在途 HTTP 和跨路由写入锁。E-21 关闭真实 mock WS、分别覆盖 close/bye、等待超过最大退避时间并计数。失败路径在浏览器收到受控 503 后只发起一次新连接；另有路由卸载恢复测试。成功路径观察 mock 重启关闭独立 WS，推进时间并核对原页面未重连。 |
| FAIL-3 | Factory 分别保存 unlock、SN 和 freset 结果。口令错误留在授权区，SN 的结果由 SN 区 Alert/SaveState 呈现，恢复出厂结果在重置按钮旁。发起重置时清除旧的 SN 成功提示。E-24 覆盖授权卡折叠后写入和重置仍能看到对应错误、重置失败和超时不出现 SN 保存态。 |
| FAIL-4 | 补齐 OTA 状态机、前进字节、全部失败、并发、离线、busy、版本不一致、会话存储异常和请求队列互锁单测。另测 System ACK 结果文案。Chromium 覆盖 3 s 与换会话撤防、WS 请求在途、无 OTA 端点、FileReader 失败及无障碍播报、180 s XHR 配置与原生超时回调、真实限速下的中间百分比、Factory caps 和写入边界。V1 断言对照见下节。 |
| Minor-1 | 倒计时用确认对象的身份决定是否关闭，撤防时清理定时器。发送时用单调时钟检查截止时间。E-20 注入系统时间回拨、超过 3 s 和替换 hello，核对均未发 POST。 |
| Minor-2 | 新选文件清除旧页面的 Boot Confirmed 状态。E-20 在重启核对后选第二个文件，验证显示 Ready。 |
| Minor-3 | SN 草稿即使已回退到当前设备值，caps 作废也显示提示。E-24 注入更短的域并核对回读值与警示。 |
| Minor-4 | SN 在途以 store pending 为准。已受理但不同的 SN 回读会结束等待、保留草稿并显示差异。E-24 核对编辑与重置重新可用。 |
| Minor-5 | 安装信息在连接中有加载态，无法读取时有占位。待确认镜像会说明等待约 30 s 后用 Retry，回滚入口仍可用。 |
| Minor-6 | 上传和验证期间由服务注册 `beforeunload`，离开文档时由浏览器决定是否提示，操作终态释放监听。单测核对处理器在开始和终态的行为。 |
| Minor-7 | 文件读取和预检失败写入全局 live region。System 离线清除旧 SN 回显。两项均有 Chromium 回归。 |
| Minor-8 | Factory 仅禁用设备 fieldset，折叠按钮继续可用。授权卡解锁后显示会话结束规则。E-24 验证离线仍可折叠且操作保持锁定。 |
| Minor-9 | 文件选择器使用主题 token 及适合窄屏的垂直间距，兼容带前缀和标准选择器。System 的 SN、蓝牙名用等宽字体，显示偏好卡增加 monitor 图标。加入解锁、验证、错误、确认和 360 px 中文截图，实查深色移动端。 |

### V1 OTA 夹具断言覆盖

V1 文件为 `tools/web_mock/e2e_ota_ui.mjs`。V2 下列用例运行生产 gzip，协议边界数据由原版 Python mock、明确标出的浏览器注入或单元夹具提供。

| V1 用例及断言 | V2 证据 |
| --- | --- |
| PASS 1（516–526）旧版 404、显示不支持、WS 正常，其他设置可用 | E-23 `receiver without the OTA endpoint` 实跑 `--no-ota`，核对真实 404、Firmware 控件禁用和 System 退出仍可用。 |
| PASS 2（534–621）四项槽位读数、无文件禁传、287/288 B、图片魔数与描述符魔数错误、错项目与 BOM 伪匹配、全部十组 UTF-8 向量、32 B 不越界、超限、同版本提示、快速重选立即撤防 | E-19 从真实读数和文件输入核对槽位、大小、各错误、同版本与同步重选。魔数、BOM、全部 V1 UTF-8 字节向量及无 NUL 的 32 B 字段由 `p4a-firmware.test.ts` 逐个验证。V2 统一使用纯 TypeScript 解码路径，覆盖 V1 原生及 fallback 共用的解码预期。 |
| PASS 3（630–660）exit 与 set 在途禁传、ACK 超时后重启横幅不出现、互锁恢复 | `inflight exit and SN write both interlock Firmware until each ACK deadline` 分别拦截 exit 和同一请求队列的 SN set。选中有效文件时为 Header Validated 并禁传，超过 ACK 超时恢复、仍 Connected。E-25 单独核对结果未知与无重放。 |
| PASS 4（668–728）先确认才上传、文件及全部设置锁定、WS 掉线期间无离线退化或重连、多次进度、受理展示重启、模拟重启断开 observer | E-20 检查二次确认、上传按钮和文件选择锁定、GNSS/Data Output/Bluetooth 页共享 fieldset、Factory 解锁后 SN/写入/重置和 System 退出禁用。E-21 数 close/bye 后的连接次数，仍显示 Upgrading。原来 5 个 Factory DOM 节点的计数换为锁定态两个入口加解锁态三个设备操作的断言。真实 Chromium CDP 限速验证中间进度，服务单测检查四次独立前进。E-20 核对 100% Verifying、Accepted/Rebooting、observer 被 mock 重启关闭、旧界面无重连，及刷新后的 Boot Confirmed。Unit 请求队列验证 GNSS、GGA gate、Bluetooth 的 set 均在发帧前拦截。 |
| PASS 5（738–773）9 个 OTA 码逐条映射，隐藏进度，恢复文件和上传控件 | E-21 原版 `ota-fail` 循环使浏览器读取全部 9 个码及逐码文案，检查控件恢复。408 以原版 mock 第一份响应转交，原因见 Architect 项。 |
| PASS 6（776–794）XHR 网络错误、进度隐藏、供用户处置后可操作 | E-21 注入网络连接复位，断言行内 `disconnected`、进度隐藏和两控件恢复。V2 请用户核实实际运行版。 |
| PASS 7a（802–827）45 s 停滞、`xhr.timeout = 180000`、进度清除、WS 恢复 | E-21 实跑 `ota-stall` 并用虚拟时间推进 45 s，检查无自动重发、进度清除。另测同一服务的失败与 close/bye 恢复。原生 XHR 配置在浏览器测试及真实 `HttpClient` 的单测均核对 180000。 |
| PASS 7b（834–851）原生 XHR 总超时回调清进度并解锁 | E-21 保留原生 XHR 定时器并在夹具中缩短等待，核对生产配置后触发原生回调。单测持续推进上传字节，确保从 180 s 总时限结束且停滞计时器被取消。 |
| PASS 8（859–868）横幅左右对齐、居中、窄屏边距 | V2 使用 shell 内的全局 Alert。E-20 实测 390 与 1280 px 时 Alert 与卡片左右边界重合，覆盖原 CSS 数值对应的布局意图，V2 使用自己的响应式间距。 |
| PASS 9（871–900）备用槽为空禁用、上传后替代版本可用、首次点击无 POST、第二次才切槽、重启、不显示上传条 | E-20 核对无备用版、真实 OTA 重启后获得备用版、首次点击 0 条、确认后 1 条 POST、Accepted/Rebooting、回滚按钮禁用及进度隐藏。E-23 另测 busy 与 no_valid_other。 |

## 验证

日志在 `builds/WV2-P4a/`。npm 命令从 `main/web/app/` 执行，显式使用 8791/8792 及任务卡指定 Chromium。现有 `scenario.ts` 为各专项用例分配本机回环临时端口。

| 命令或检查 | 结果 | 证据 |
| --- | --- | --- |
| `npm run typecheck` | PASS | 浏览器、配置及测试 TypeScript |
| `npm run lint` | PASS | TS 语法、兼容性及安全成员 |
| `npm run lint:css` | PASS | CSS 兼容性及语义色 |
| `npm run check:cycles` | PASS | 源码依赖方向及无环 |
| `npm run check:contrast` | PASS | 78 组对比度 |
| `npm run check:fm` | PASS | 88 个 FM 归属及测试映射 |
| `npm run build` | PASS | Vite、ES2017、内联 gzip，36,149 B |
| `npm run check:dist` | PASS | 独立构建的 HTML、JS、CSS、Logo 和 gzip 逐字节一致 |
| `npm test` | PASS | 15 个测试文件、136 项，含 8 项 WS 集成 |
| `npm run e2e -- --workers=4` | PASS | Chromium 65 项，含两套视觉回归、8 个视口和 50 轮切页释放验证 |
| `npm run build:gallery`（e2e 前置） | PASS | 独立陈列构建 |
| `python3 -B tools/web_mock/web_mock.py --selftest` | PASS | 原版 mock 的 28 场景及 HTTP、WS、OTA 自检 |
| `node tools/web_mock/e2e_ota_ui.mjs` | PASS | V1 原版 OTA 全部断言通过 |
| PNG 尺寸、`sha256sum --quiet -c docs/frozen.sha256`、`git diff --check` 与共享路径差异检查 | PASS | 17 张尺寸正确，冻结清单及写入范围通过 |
| `build:ui`、ESP-IDF/HIL、WebKit、Firefox、门户真机、30 分钟 soak | NOT_RUN | 本分片验收为既有 npm 构建、Chromium mock 及单元/集成，未写入固件页面资源 |

截图目录为 `builds/web-artifacts/p4a-screens/`。基础 12 张覆盖三页、Light/Dark 与 390×844/1440×900。额外 5 张覆盖 Factory 解锁、Firmware Verifying、中文 360×640 的初始、确认和预检错误。Factory 和 OTA 测试仅用夹具口令，截图未录入口令。

## 需 Architect 处理

1. Chromium 131 对 mock 复用连接的 HTTP 408 出现隐式 POST 重发。正式 E-21 仅在 408 步透传 Python mock 的第一份真实响应。应用每次确认只调用一次 XHR，真实固件失败应答已附 `Connection: close`。建议修正 mock 的 408 关闭语义，并在真实设备与浏览器组合上验证。
2. 启动时的首个 `GET /ota/info` 响应仍由共享入口丢弃，直接进入 Firmware 会另做一次取样。可在共享 HTTP 层复用首次请求并在换会话时失效。E-01 的 Overview 保持 3 个业务请求。
3. 合并时把 P4b 卡片 ID 补入统一折叠复位，并据 V1 覆盖表处理原夹具退役。P4a 对 GNSS、GGA gate、Bluetooth 的生产写入锁验证落在共享队列和 shell，P4b 最终控件随合并回归。
4. 原版 mock 缺 SoftAP 空闲 bye，E-25 在真实 mock 握手后注入协议定义的 idle 帧。跨项目回滚保持保守策略，项目不匹配时不会显示 Boot Confirmed。

## Architect 复核修正

- `src/pages/firmware.ts` 视图卸载时不再调用 `transport.resume()`：上传由 `FirmwareOperation` 跨页面保留，离开 Firmware 页提前恢复会在上传期间重新发起 `/ws` 重连，违背 V1 `otaUploading` 保护。E-21 `page-exit` 用例改为断言离开页面 9 s 后仍只有 1 个 socket、连接保持离线。gzip 36,133 B（增量 8,640 B）。

WV2-P4a FIX FINISHED
