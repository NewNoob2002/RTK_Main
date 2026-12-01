# WV2-P0b V1 WebUI 审计与资源基线

基线提交 `c3bb3c37ba1ef2023891b2ea7b3a57514506f266`，2026-11-30 至 2026-12-01（Asia/Seoul）。参考镜像为 ESP32 DEV 使用当前 `sdkconfig.defaults*`，Wi-Fi、OTA、门户及 trace 启用。构建、mock、浏览器和历史硬件值使用各自的测量口径。

## 核实清单

| 检查 | 结论 | 源码与观察 |
| --- | --- | --- |
| app.js 与 ES2017 声明一致 | **不属实** | 声明在 `main/web/ui/app.js:9`。全部 ES2018+ 语法位置：ES2018 对象展开 `1189`（`...caps`、`...cellularCaps`）、`1191`（`...(m.caps \|\| {})`、`...cellularCaps`）；ES2020 空值合并 `384,682`，可选链 `685`。数组/实参 spread 早于 ES2018。`replaceChildren`（381、424、620、673）为较新的 DOM API，属于另一个兼容维度。Acorn 2017/2018/2019 均在 384:40 拒绝，2020 通过。旧门户 WebView 可能在解析阶段整页失效。 |
| 普通 ACK 为 2 s | **属实** | `app.js:15,1104–1124,1206–1219`；普通设置 2,000 ms，超时释放队列并忽略迟到 ACK。设备同为 2,000 ms（`main/modules/web/WebModule.cpp:43–47,815–857`），没有给设备应答传输预留差值。后端另外给 `cmd save` 6,000 ms、退出 flush 1,500 ms。 |
| GNSS 输出在网页有独立长超时 | **不属实** | `app.js:371–375,398–409,1111–1124`。写周期与读取目录均走通用 2,000 ms。固件 WS 同为 2,000 ms，GNSS 模块开始应用后是 5,000 ms，控制台单条输出等待 6,000 ms。模块延迟完成票据及落盘/回滚与前端计时不同，浏览器可能先显示 timeout；迟到 ACK 被忽略，随后 config/目录回读可重新同步。 `main/modules/gnss/GnssModulePrivate.hpp:27`、`GnssModuleMaintenance.cpp:415–427`、`GnssModuleCmds.cpp:218–233`、`GnssModuleProbe.cpp:219–274`、`GnssCmds.cpp:43–46,356–373`（同目录）；`main/modules/web/WebModule.cpp:43–45,829–857`。 |
| NTRIP 源表代码 33 s，文档 31 s | **属实** | `app.js:16,609–626,1111–1116` 浏览器可并行等待 33,000 ms；`docs/web/ws-protocol.md:93` 的 31 s 是设备端网页应答预算。固件 `WebModule.cpp:718–758` 使用 30,000+1,000 ms，kNet 源表 30,000 ms，见 `main/modules/net/NetModule.cpp:960–969`、`components/cellular/include/cellular/NtripClient.hpp:20`。文档同段的槽 0 描述早于 N3，当前源表槽为 1（`main/modules/net/NetModule.hpp:39–40`）。 |
| OTA stall / total | **属实** | 前端 45,000 ms 无上传字节进展触发 abort（首次发送就启动，递增字节才重设），XHR 总 180,000 ms；设备 30,000/150,000 ms。OTA 信息单独 5,000 ms，手动切槽 15,000 ms。 `app.js:31–32,908–973,984–998,1239–1262`；`main/modules/web/WebOtaTransfer.hpp:25–28,118–193`。 |
| 重连退避 | **属实** | 1、2、4、8 s，随后固定 8 s；收到 hello 重置尝试次数。bye 或 OTA 状态抑制重连；正常失败解锁后可重连。 `app.js:18,875–895,1175–1184,1222–1230,1266–1306`。 |
| 双向 1024 B 上限 | **属实** | 浏览器上行在发送前计 UTF-8 字节，>1024 本地 `too_long`。`WebServer.cpp:552–585` 在读正文前检查 ESP 帧类型与长度，超长发 1009 并关连接，RX 邮箱另有限长（`WebModule.hpp:136–137` 的 `WebFrameMailboxView`，限长在 `WebMailbox.hpp:188–211`；Architect 按 agy 复审修正）；`components/web_proto/src/Request.cpp:230–237` 解析器独立返回 `too_long`，常量在 `include/web_proto/Request.hpp:17`。下行 `include/web_proto/Writer.hpp:15,187` 的定长 Writer 满即失败，`src/Writer.cpp:135–155` 检查目标容量，`WebServer.cpp:668–675` 入 TX 邮箱、`WebMailbox.hpp:188–209` 再查边界，`WebServer.cpp:622–639` 按已验证的长度发送。诊断 `diag` 可截断而保留总量；寻常帧编码失败不截断成 JSON。浏览器入口直接 JSON.parse，无独立下行限长。 `app.js:17,130–132,1107–1110,1279–1283`，`main/modules/web/WebDiagnostics.cpp:141–169`。 |
| status 为整组替换，组内缺失即不可用 | **属实** | `app.js:78,1202–1205` 只处理传来的 `dev/gnss/bt/cellular`，更新整组，未到的组保留。固件 `WebLogic.cpp:71–109,410–442` 比较快照，变化才整组编码，GNSS 无效的数值字段省略。首次 full status，新一轮成功排队后才记录该客户端的比较基线；周期目标 1 s，成功设置可额外推，TX 紧张可跳过。 `main/modules/web/WebModule.cpp:405–412,862–865,946–987`，`WebModule.hpp:108`。 |
| 主题仅跟随系统 | **属实** | `app.css:2–16` 深色默认、`prefers-color-scheme:light` 覆盖；`index.html:6` 宣告两个色系。 `app.js:249–290,1021–1039` 无手动主题入口。 |
| localStorage 保存了凭证 | **不属实** | `app.js:122–128,1028–1030` 仅以 `rtk.card.<id>` 存 1/0，读写异常静默降级；初始按卡片默认值，当次折叠仍有效。蜂窝/NTRIP 密码字段用 `autocomplete=off`，ACK 后清值，读回仅空值及 `set` 标记。Factory token 在成功后清空，失败时可留在当前输入框。普通用户名和密码的持久化在设备 NVS，页面仅持会话配置或输入草稿。 `app.js:587–590,650–655,681–686,752–757`；`main/modules/web/WebLogic.cpp:369–375`，`main/modules/storage/StorageModule.cpp:803–834,921–926,967–979`。 |
| 当前 DOM 渲染存在直接 HTML 注入 sink | **不属实** | `innerHTML` 仅见于 `app.js:9` 约束注释；当前动态内容经 `textContent`、`createTextNode` 和固定用途的属性，目录、挂载名、设备文本、MAC、OTA 文案未交给 HTML 解释器。 `app.js:94–107,362–381,619–621,743–746,814–823,1080–1091`。HTML 没有外部脚本和内联事件，打包器注入的是受版本控制的 JS/CSS。属于本次所见 DOM 写入面的静态核实。 `main/web/ui/index.html:1–33`，`tools/web_mock/pack.py:14–34`。 |
| WS 校验 Origin | **不属实** | `main/modules/web/WebServer.cpp:499–535,772–779` 仅做握手后会话登记与配额，`builds/wv2-p0-ref/sdkconfig:1803,1811–1812` 启用后置回调，未启用前置回调；本机 SDK `components/esp_http_server/src/httpd_uri.c:331–357`、`src/httpd_ws.c:102–206` 核对 WS 协议头，无 Origin 条件。门户的 Host 规范化只用于根页。风险为能访问配置网段的其他网站来源可能接触 WS 数据或非工厂设置，实际浏览器限制依运行环境。 |
| HTTP 各路由有应用认证 | **不属实** | 基线为本地 HTTP/WS，软 AP 用共享 WPA2-PSK。`WebServer.cpp:449–479,708–730,741–790` 首页检查的是目标 Host，未见 HTTP 认证；`WebOta.cpp:476–536,560–587` 的 OTA 安装与切槽以运行/状态/并发为条件，未绑定 Factory 解锁。能访问 AP 的客户端共享同一服务边界；Web 配置、凭证提交及固件请求缺少应用层身份或 TLS。 `docs/adr/ADR-0017-wifi-web-config.md:61–73`，`docs/web/ws-protocol.md:8–12`。 |
| Factory 解锁绑定 WS 会话 | **属实** | `WebModule.cpp:181–220,352–362,620–628,680–687,779–788` 以 fd 和 generation 绑定，新槽默认锁定，断线释放，错误 token 清锁；SN 通过设置 ACL，freset 单独检查。 `app.js:752–786,1175–1181,1285–1294` 断线清前端标志。没有独立解锁 TTL 或失败次数门控；凭证在 WS 明文协议中提交。 |
| OTA 前端检查与设备校验能证明签名来源 | **不属实** | `app.js:28–30,198–208,844–872` 读前 288 B，比较镜像与 app_desc 魔数、项目名字节、文件长度/容量；同版本是提醒，前端不验 chip。设备写入前独立检查长度、ESP32 chip ID、魔数和项目匹配，顺序写入并以 `esp_ota_end` 做 SDK 镜像校验，并按实际上传长度查镜像元数据、拒绝旧尾段补齐的截断镜像。成功才换 boot 槽。参考构建未启用 Secure Boot 和独立签名应用校验，完整性/格式校验不能证明发行者。 `main/modules/web/WebOtaTransfer.hpp:19–28,50–90,158–198`、`main/modules/web/WebOta.cpp:234–292,331–362`、`builds/wv2-p0-ref/sdkconfig:582,588`。 |

表中仅记录风险及证据。冻结协议较旧的 GNSS 输出描述仍写固定键和毫秒，现行目录 ACK 使用毫秒编码，网页写入值则是秒的字符串或 `default`；用 O3 实现作为 V1 迁移基线。 `docs/web/ws-protocol.md:28–31,60–63`、`main/modules/web/WebLogic.cpp:303–347`、`main/app/SettingsBackend.cpp:388–415`、`docs/reports/O3-gnss-msg-catalog.md`。

## 静态资源与固件构建

| 指标 | 结果 |
| --- | ---: |
| `main/web/ui/index.html` | 1,257 B |
| `main/web/ui/app.css` | 10,675 B |
| `main/web/ui/app.js` | 55,122 B |
| `main/web/ui/logo.png`（236×40 RGBA） | 6,394 B |
| 源文件合计 | 73,448 B |
| 打包 raw | 67,020 B |
| 打包 gzip | 20,983 B（V1 24,576 B 上限的 85.4%，余 3,593 B） |
| `rtk_main.bin` | 1,692,912 B（0x19D4F0） |
| 单 app 槽 | 1,966,080 B（0x1E0000，app0 与 app1 相同） |
| 单槽余量 | 273,168 B（0x42B10，13.89%） |
| IRAM | 119,711 / 131,072 B，余 11,361 B |
| DRAM 静态 | 99,059 / 124,580 B，余 25,521 B（.data 53,867，.bss 45,192） |
| Flash Code / Flash Data | 1,228,640 / 290,540 B |
| IDF size 的未填充镜像 | 1,692,798 B |

首页源码引用内联 SVG 标志，`logo.png` 存在且是构建依赖，但 HTML 无 `src="logo.png"`，当前打包不会把它放进 payload。`main/CMakeLists.txt:38–50,83` 运行同一个打包脚本并嵌入，独立生成 gzip 与构建输出逐字节相同。固件 `GET /` 回 gzip 和 no-store。 `main/web/ui/index.html:10–16,31`、`tools/web_mock/pack.py:14–34,60–75`、`main/modules/web/WebServer.cpp:449–470`、`partitions.csv:5–6`。

使用已安装的 `~/esp/esp-idf`（`v6.1`，`fff9895c82d744c7237be8847347bdd1b07c6643`），本机无工程规则中写的后缀路径。按规则指定 `idf6.1_py3.13_env`，其 python 链接落到 Python 3.14.10，依赖检查与构建成功。Xtensa GCC 为 15.2.0；构建禁用组件管理器，生成的 sdkconfig 写入构建目录。DRAM/IRAM 是 ELF 静态口径，余量与动态堆不能互换。

## 回环 mock HTTP / WS

适配器只把 mock 的根页面替换为实测的生产 gzip，WS 和 OTA 信息由仓库 mock 原样处理。本次连接业务请求为三次：`GET /` 200（gzip body 20,983 B）、`GET /ota/info` 200（JSON body 115 B）、`GET /ws` 101（升级本身无 body）。浏览器自动 favicon 和门户探测另计，页面资源无需独立请求；登录门户发生的额外请求随 OS 而变化。

| 帧 | UTF-8 payload（不含 WS 帧头） | 采样条件 |
| --- | ---: | --- |
| hello | 457 B | 首帧，含 caps 对象 |
| config | 204 B | 首次；改到 5 Hz 后 203 B |
| caps | 363 B | 默认 mock 握手无独立 caps 帧，改到 5 Hz 后捕获 |
| status 首次 | 314 B | 含 dev、gnss、bt |
| status 周期 | 253–254 B | 首帧后 10 个周期帧，dev+gnss |
| ack（gnss.catalog） | 634 B | 5 Hz 下目录回复 |
| status 周期频率 | 0.99979 Hz | 周期帧之间 9 个间隔，1,000.179–1,000.232 ms |

样本见 `builds/web-artifacts/mock-frames.json`。固件在蜂窝板握手时另发 `cellular:true` caps，带变化才发送该状态组，当前 mock 没有这批字段。mock 帧大小只代表本次配置和字段，固件状态频率的实机测量不在此样本内。 `tools/web_mock/web_mock.py:708–745,792–826,970–977`、`main/modules/web/WebModule.cpp:352–380,946–987`。

## 已有硬件记录

| 记录与日期 | 已实测指标 | 条件 |
| --- | --- | --- |
| `docs/reports/MW1-wifi-heap-diag.md:109–121`，2026-11-26 | A+B：8-bit Free 78,700 B、Min 73,956 B、Largest 73,728 B。A-only：43,576 / 25,524 / 40,960 B。更早基线：41,996 / 29,436 B，Largest 未记录。 | P2 v1.41 + CM680，Wi-Fi 配置态，A+B uptime 68 s。 |
| `docs/reports/HB.md:163–184`，2026-11-20（定稿提交 37aafb4 日期，报告未另列首页测试时刻） | 调优前 Free/Min/Largest 74,484 / 55,932 / 73,728 B；定稿 86,836 / 70,180 / 86,016 B。真机首页传输中位数/P90 调优前 166/485 ms，定稿 220/367 ms。 | 旧 P2 构建经 SoftAP；首页为 curl 新连接至 gzip 下载结束，每轮 20 个样本的脚本口径，无 DOM/JS 渲染。堆观察 600 s 与 60 s，条件不等长。 |
| `docs/reports/O3-gnss-msg-catalog.md:115–119`，2026-11-30 | Min 48,648 B。 | P2 CM680 与 N3/O3/UART IRAM 联测，15 次设置写入，场景不能替代网页稳态。 |
| 当前提交、当前页面的真机 Free/Min/Largest 及浏览器加载 | **NOT VERIFIED** | 上述报告为历史构建或场景，未连接设备。 |

关联记录对照 `docs/PROGRESS.md:28–29,36,42–49,57–59` 的 W0–W8、OTA O1–O3、MW1、N1–N3 与 GNSS O1–O3，结合 `docs/reports/N1-cellular-link.md:239` 起、`N3-ntrip-table-reopen.md:104–107`、`O2-gnss-out-ring.md:98` 起区分配置页、Nav 和控制台证据。OTA 的约 35 s 是上传/升级用时，和首页加载分属不同指标。

## Playwright 浏览器基线

Playwright 1.49.1、Chromium 131.0.6778.33、Node v26.13.0，Linux 无头、本机 HTTP 回环。两种视口分别调用 `page.emulateMedia({ colorScheme })`。每组 5 次新 browser context、禁用缓存、DPR 1、无网络/CPU 整形。使用默认 mock，蜂窝卡隐藏、Factory 保持默认折叠。该数据适合重跑相同配置进行 V1/V2 对照。

- DCL、load、FCP 取浏览器 Performance API，从 navigation start 起算。应用 ready 取脚本从调用 `page.goto` 起直到同时看到 Connected、GGA 目录下拉框以及 OTA 文件控件，含 Playwright 的等待开销。
- DOM 元素用 `querySelectorAll("*")`；DOM 所有节点用 TreeWalker，含 Document、doctype、文本、注释及隐藏节点。JS 堆为 ready 后、截图前的 Chromium CDP `Runtime.getHeapUsage`，无强制 GC。used、total 均为 JS 堆计数，不含图片等浏览器原生分配。
- 每次实际请求均为首页 200、WS 101、OTA 信息 200，加浏览器自动 `/favicon.ico` 204，共 **4 个 HTTP 请求含握手**。没有外部 URL 或独立 CSS/JS/图片请求；每次首页资源的 encoded/decoded body 都为 20,983 / 67,020 B。

时间均为毫秒，中位数 [最小–最大]。堆为中位数 B。

| 视口 / 主题 | DCL | load | FCP | 应用 ready | DOM 元素 / 全节点 | JS heap used / total |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 390×844 浅色 | 15.7 [14.2–48.5] | 25.0 [21.6–49.4] | 32.6 [29.1–54.2] | 70.2 [69.4–82.6] | 540 / 891 | 2,283,192 / 3,952,640 |
| 390×844 深色 | 14.8 [13.9–25.7] | 22.5 [21.0–26.7] | 44.0 [32.8–48.5] | 69.7 [61.7–70.9] | 540 / 891 | 2,282,648 / 3,952,640 |
| 1440×900 浅色 | 14.9 [14.3–23.0] | 23.1 [22.1–26.3] | 37.6 [35.5–41.5] | 67.2 [60.0–69.1] | 540 / 891 | 2,283,288 / 3,952,640 |
| 1440×900 深色 | 16.1 [15.4–23.4] | 24.4 [22.9–24.5] | 39.8 [37.7–52.0] | 68.2 [61.5–69.6] | 540 / 891 | 2,283,300 / 3,952,640 |

逐次数据、请求、TTFB 及页高见 `builds/web-artifacts/browser-metrics.json`。实测 20 次页面 JS 错误均为 0。每组首次导航用 `fullPage:true` 截整页。

| 视口 | 浅色 | 深色 | PNG 尺寸 |
| --- | --- | --- | ---: |
| 390×844 | [v1-390x844-light.png](../../builds/web-artifacts/screenshots/before/v1-390x844-light.png) | [v1-390x844-dark.png](../../builds/web-artifacts/screenshots/before/v1-390x844-dark.png) | 390×3,102 |
| 1440×900 | [v1-1440x900-light.png](../../builds/web-artifacts/screenshots/before/v1-1440x900-light.png) | [v1-1440x900-dark.png](../../builds/web-artifacts/screenshots/before/v1-1440x900-dark.png) | 1,440×1,568 |

390 px 截图可见 GNSS 输出目录右列控件被裁切。外层已是手机单列，目录仍用固定的两列 `.cols`，`.row`、select 最小宽度与卡片 `overflow:hidden` 共同影响可见宽度。 `main/web/ui/app.css:45–52,82–90,110–112`，`main/web/ui/app.js:352–354`。

## 命令与结果

| 结果 | 实际命令与证据 |
| --- | --- |
| PASS | `git rev-parse HEAD`、`git status --short`；`wc -c main/web/ui/* builds/web-artifacts/index.html* builds/wv2-p0-ref/rtk_main.bin`；`file main/web/ui/logo.png`。 |
| PASS | `python3 tools/web_mock/pack.py --out builds/web-artifacts/index.html.gz --out-html builds/web-artifacts/index.html`；`cmp builds/web-artifacts/index.html.gz builds/wv2-p0-ref/esp-idf/main/index.html.gz`。 |
| PASS | `IDF_PATH=$HOME/esp/esp-idf IDF_PYTHON_ENV_PATH=$HOME/.espressif/python_env/idf6.1_py3.13_env IDF_COMPONENT_MANAGER=0`（export），`. "$IDF_PATH/export.sh"`，`idf.py --version`，`idf.py -B builds/wv2-p0-ref -DSDKCONFIG="$PWD/builds/wv2-p0-ref/sdkconfig" build`，`idf.py -B builds/wv2-p0-ref size`。构建和 size 共用 `builds/wv2-p0-ref/build-size.log`，编译日志未匹配到 `warning:`，Kconfig 有 SDK 的 deprecation 通知。 |
| PASS | `node --check main/web/ui/app.js`；`node builds/web-artifacts/syntax.cjs`，结果见 `syntax.log`。ES2017/2018/2019 拒绝是兼容性审计发现。 |
| FAIL | 首次 `PYTHONDONTWRITEBYTECODE=1 python3 builds/web-artifacts/mock-baseline.py` 在采集器中有同名局部变量遮蔽标准库导入，修正后重跑。仓库 mock 自检直接在默认沙箱执行时因 AF_INET socket EPERM 失败，经批准后改为本机回环复跑。 |
| PASS | `bash builds/web-artifacts/run-mock-checks.sh`，采集器启动实际 mock、三路业务请求及 WS；默认和 CM680 mock 自检、Node OTA UI 夹具自检均退出 0。见 `builds/web-artifacts/mock-check-results.log` 和各项日志。 |
| PASS | `PYTHONDONTWRITEBYTECODE=1 python3 tools/hil/web_load.py --selftest`，仅验证负载脚本的离线采样逻辑。 |
| FAIL | 在 `builds/web-artifacts/tools/` 执行 `npx playwright install chromium`，首次未找到 PATH 内的 npx；显式加本机 Node PATH 后，安装器首次镜像发生下载超时，随后镜像已取得完整 ZIP，安装器停在解包阶段。本次手动解包并完成测量后终止该安装进程（退出 130）。使用 `PLAYWRIGHT_BROWSERS_PATH="$PWD/browsers" npm_config_cache="$PWD/npm-cache" TMPDIR="$PWD/../tmp" CI=1`，日志 `chromium-install*.log`。 |
| FAIL | `WV2_CHROMIUM=/opt/google/chrome/chrome ... node builds/web-artifacts/browser-baseline.cjs`，临时路径过长导致浏览器 SingletonSocket 启动失败。最终测量使用下载的 Chromium。 |
| PASS | `unzip -tq builds/web-artifacts/tmp/playwright-download-chromium-ubuntu20.04-x64-1148.zip`；`unzip -qo <同一 ZIP> -d builds/web-artifacts/tools/chromium-extracted`；验证解包的 `chrome --version` 为 131.0.6778.33。 |
| PASS | `WV2_CHROMIUM="$PWD/builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome" TMPDIR=/proc/self/cwd/builds/web-artifacts/tmp XDG_CONFIG_HOME="$PWD/builds/web-artifacts/chrome-config" XDG_CACHE_HOME="$PWD/builds/web-artifacts/chrome-cache" node builds/web-artifacts/browser-baseline.cjs`；20 次采样、4 张截图，`file builds/web-artifacts/screenshots/before/*.png` 核对尺寸。 |
| PASS | `sha256sum -c docs/frozen.sha256`；`git diff --exit-code HEAD -- main components tools sdkconfig.defaults sdkconfig.defaults.esp32 partitions.csv`。 |
| NOT_RUN | `tools/ci/run_gates.sh` 的合并全量门禁、trace-off 等非任务卡参考镜像。 |
| NOT_RUN | 真机 `tools/hil/web_load.py`、硬件测堆及浏览器加载。采用既有报告、有日期的测量记录。 |

WV2-P0b FINISHED
