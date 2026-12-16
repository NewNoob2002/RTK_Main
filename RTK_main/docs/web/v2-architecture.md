# WebUI V2 架构设计

状态：已实施并持续演进（2026-12-01 WV2 初版定稿；2026-12-14 PR #4 补齐 WebAuth 登录鉴权；2026-12-15 PR #5 切至 Material Design 3，现行视觉规范见 [`main/web/DESIGN.md`](../../main/web/DESIGN.md)，gzip 硬上限已提至 **96 KiB**）。
依据：`docs/tasks/WV2-webui-v2.md`（已归档，`git show 2e7790a^:RTK_main/docs/tasks/WV2-webui-v2.md`）、`docs/reports/WV2-P0a-research.md`、
`docs/reports/WV2-P0b-{baseline,feature-matrix,telemetry-matrix}.md`、`docs/web/ws-protocol.md`（v1，本文不修改协议）。

## 1 目标与不变量

- 功能矩阵 FM-01…FM-88 每一项在 V2 有归属页（§5）和验收用例（`docs/web/v2-test-plan.md` §3 映射表）。
- 协议 v1 不变：WS URL `/ws`；帧 `hello/caps/config/status/ack/bye/diag/diag.tasks`（下行）与
  `set/cmd/unlock`（上行）的字段、id 规则、err 码不变；双向单帧 ≤1024 B；
  `status` 按**组整体替换**，组内缺字段 = 不可用，不做深合并。
- 固件交付形态不变：单个内联 HTML，gzip 后 `EMBED_FILES`，`GET /` 一次请求，`Cache-Control: no-store`。
  ESP-IDF 构建不依赖 node。
- 生产离线：无外部 URL；生产包内不含 mock 数据或 mock 回退。

## 2 构建流水线

```
main/web/app/  (TypeScript 源码；开发期 npm，node_modules 由 main/web/app/.gitignore 忽略)
   npm run build
     1. Vite + esbuild，target es2017，format iife，单 JS、单 CSS，固定文件名，sourcemap=false
     2. 自写插件把 HTML 改写为 pack.py 认识的形态（无 type=module / crossorigin / 前导 /）：
          <link rel="stylesheet" href="app.css">   <script src="app.js"></script>
     3. 输出到 builds/web-dist/，再仅复制 index.html/app.css/app.js 三个文件到 main/web/ui/
        （不清空目录，logo.png 保持不动）
        │
        ▼
main/web/ui/{index.html, app.css, app.js}   (生成物入库；app.js/app.css 头部 /*! GENERATED … 不要手改 */，无时间戳/路径)
        │  ESP-IDF：main/CMakeLists.txt → tools/web_mock/pack.py
        ▼
index.html.gz  (EMBED_FILES)  —— gzip 硬上限 98,304 B（96 KiB，由 build-post.mjs 使用 terser + zopfli 预压缩并由 pack.py 校验）
```

- 生成物写回 `main/web/ui/` 并入库：固件构建、CMake 依赖与 V1 相同；没装 node 的机器照常编固件。
- `pack.py` 的改动（P2）：`MAX_GZIP_BYTES = 64 * 1024`；两处 `re.sub` 改为 `re.subn` 并断言替换次数为 1，
  否则报错退出（现状是匹配失败静默输出未内联页面）。`main/CMakeLists.txt:48` 日志文案与
  `main/modules/web/WebServer.cpp:45,469` 中“≤ 24 KB”的注释同步改为 64 KiB（仅文案/注释，无逻辑改动）。
- 可复现性门禁 `npm run check:dist`：用已安装的 `node_modules` 构建到 `builds/web-dist-check/`，与入库的
  `main/web/ui/{index.html,app.css,app.js}` 逐字节 `cmp`；不一致即失败。离线可跑。
  更换 `package-lock.json` 时另跑一次干净 `npm ci`（需要网络，由 Architect 执行）。
  确定性约束：无 sourcemap、无时间戳/主机路径、LF 行尾、固定入口顺序。
- JS 语法目标：`build.target = ['es2017','safari12','chrome61','firefox60']`；esbuild 降级 `?.`/`??`/对象展开。
  禁用 ES2017 之后才有的 DOM/运行时 API（`replaceChildren`、`structuredClone`、`Array.prototype.at`、
  `Object.fromEntries` 等）：`npm run lint` 检查源码，单测 `syntax.test.ts` 用 acorn（ecmaVersion 2017）解析产物。
- CSS 兼容目标 Safari 12：禁用 `color-mix()`、flex 容器上的 `gap`（grid 的 `gap` 可用）、CSS 嵌套、`:has()`、
  容器查询、`aspect-ratio`、`inset`；由 `npm run lint:css`（仓库内 Node 脚本）检查。
- devDependencies：`typescript`、`vite`、`vitest`、`happy-dom`、`@playwright/test`、`acorn`、`ws`。
  lint / lint:css / check:contrast / check:dist / check:cycles 均为 `main/web/app/scripts/` 下的自写 Node 脚本，
  不引入 eslint/stylelint。运行时依赖 = 0。图标为内联 Lucide 几何（ISC + Feather MIT 声明以 `/*! */` 注释随产物发布）。
- 开发：`npm run dev` 起 Vite（HMR），`/ws`、`/ota*` 代理到 `tools/web_mock/web_mock.py --scenario <name>`。

## 3 目录

```
main/web/app/
  package.json  package-lock.json  tsconfig.json  vite.config.ts  index.html  .gitignore
  scripts/  build-post.mjs  check-dist.mjs  lint.mjs  lint-css.mjs  check-contrast.mjs  check-cycles.mjs
  src/
    main.ts                  启动：主题→i18n→store→transport→router→shell
    core/   transport.ts  protocol.ts  request-queue.ts  store.ts  router.ts  lifecycle.ts  caps.ts  http.ts
    services/ gnss.ts  output.ts  network.ts  ntrip.ts  bluetooth.ts  ota.ts  system.ts  factory.ts  telemetry.ts
    ui/     dom.ts(h()/text 构造，禁止 innerHTML)  icons.ts  components/*.ts  shell.ts
    pages/  overview.ts gnss.ts satellites.ts position.ts output.ts network.ts ntrip.ts
            bluetooth.ts diagnostics.ts firmware.ts system.ts factory.ts
    charts/ skyplot.ts  cn0-bars.ts  trend.ts  enu-scatter.ts  ring-buffer.ts  geo.ts
    schema/ settings.ts（键、类型、范围、单位、所属页面、caps 依赖、pending 清理方式——唯一出处）
    i18n/   en.ts  zh.ts  index.ts
    styles/ tokens.css  base.css  layout.css  components.css
  tests/ unit/  integration/  e2e/  fixtures/
```

依赖方向（禁止反向与循环，`check:cycles` 检查）：`pages → services → core`；`pages → ui`；
`charts` 只依赖 `core/store` 类型与 `ui/dom`；`core` 不引用 DOM。

## 4 核心层

### 4.1 transport.ts — 唯一 WebSocket

- 单例，全应用一条连接；页面切换不重建。URL `ws(s)://<location.host>/ws`。
- 退避 1/2/4/8 s 后固定 8 s；收到 `hello` 清零（V1 `app.js:18,1182,1302`）。
- `bye` 后停止自动重连，按 `reason`（`exit`/`idle`/`reboot`…）显示终态文案（FM-77/FM-78）。
  OTA 已被设备接受进入重启时同样停止重连。
- 上行：`JSON.stringify` 后按 UTF-8 计字节，>1024 本地拒绝 `too_long`，不发送。
- 下行：`JSON.parse` 失败或非对象 → 丢弃并计数（Diagnostics 显示），不抛到 UI。

### 4.2 protocol.ts — 运行时校验

- 每种下行 `t` 一个手写 decoder（无库），输出窄化类型；未知 `t` 与未知 status 组忽略（为 P5a 向前兼容）。
- 字段类型不符按“缺失”处理；字符串长度上限 128。容器上限按设备真实上限校验，超出截断并计数：
  catalog `rows` 为**键值对象**（≤ 64 键）、`periods` ≤ 24（`WebLogic.cpp:314`）、`bt.whitelist` ≤ 4
  （`core/Types.hpp:16 kMaxAlarms`）、`ntrip.table` 最多 32 个挂载点（`ws-protocol.md`）、P5a `sat.rows` ≤ 32/页。
- 空组 `{}` 是合法 status 组（表示该组全部字段不可用），按组替换覆盖旧值。
- 设备字符串一律经 `textContent` 渲染（XSS 面为零的前提），见 `ui/dom.ts`。

### 4.3 request-queue.ts — 请求与 ACK

- id：`1..65535`，自增回绕跳过 0（`ws-protocol.md:54`，`Request.cpp:9–10`，V1 `app.js:1107`）。
- 前端超时 = 设备超时 + 余量。余量用于覆盖传输与调度，让设备在自己的超时点发出的 `err:"timeout"` ACK 能被收到：

| 类别 | 前端超时 | 设备侧 | 并发 |
| --- | ---: | --- | --- |
| 普通 `set`、`cmd gnss.catalog`、`cmd diag`、`cmd diag.tasks`、`unlock` | 3,000 ms | `set` 2,000 ms（`WebModule.cpp:43`），其余即时 | 串行队列，上限 32，满则本地拒绝 `queue_full` |
| `cmd save` | 7,500 ms | 6,000 ms（`WebModule.cpp:44`） | 普通队列 |
| `cmd exit` | 3,000 ms | flush 1,500 ms（`WebModule.cpp:45`） | 普通队列 |
| `cmd ntrip.table` | 33,000 ms | 31,000 ms（`WebModule.cpp:732`、`NtripClient.hpp:20`） | 独立槽 1 个；槽占用时按钮禁用，调用方本地拒绝 `busy`，不排队 |

  V1 普通请求为 2,000 ms（与设备相等，无余量，P0b 基线已指出），V2 改为 3,000 ms。

- HTTP 请求（`core/http.ts`，XHR，不入 WS 队列）：`GET /ota/info` 5 s、`POST /ota/rollback` 15 s、
  `POST /ota` 停滞 45 s / 总计 180 s（设备 30 s / 150 s，`WebOtaTransfer.hpp:25–27`）。沿用 V1 值。
- 响应匹配：`ack` 按 `id`；`cmd diag`/`cmd diag.tasks` 成功时回 `t:"diag"`/`t:"diag.tasks"`（带 `id`），失败回 `ack`，
  两者都按 `id` 结束请求。
- 请求结果五种：`ok`、`error(err)`、`unknown`（已发送但未收到应答：超时或断线）、`cancelled`（还在本地队列未发出就断线，
  确定未执行）、`rejected`（本地校验/`too_long`/`queue_full`/`busy`，未发出）。迟到 ACK 丢弃并计数。
- `unknown` 的处理：协议 v1 没有“读取 config”的命令（`WebModule.cpp:631–690`），设备只在握手或 `configRev`
  变化时发 `config`。因此：
  - 若设备实际执行了修改，随后的 `config` 帧会带来新值，pending 随之清除；
  - 否则 UI 回退到最后确认的 config 值，并显示“结果未知”提示，附“重新连接以同步”按钮（主动断开重连，
    握手后得到完整 config）；
  - `gnss.out.*` 键 unknown 后自动发一次 `cmd gnss.catalog` 刷新目录。
  - 不把 unknown 显示为“失败”，也不声称“已重新读取”。
- 批量操作（APN 表单、NTRIP 表单、输出预设、恢复默认）：严格串行；任一条 `error`/`unknown` 即中止后续条目，
  后续条目标 `cancelled`；结果行列出 已应用 / 失败或未知 / 未执行 三组。不称“原子”。
  依赖顺序由 service 编排，例如 4G 表单中 `net.enable=1` 永远排最后（V1 `app.js:632–655`，FM-51）。
- 断线：在途请求转 `unknown`，排队请求转 `cancelled`，均不重放；重连握手后由设备值覆盖。
- 危险/非幂等命令（`cmd freset`、`cmd exit`、`unlock`、HTTP `POST /ota/rollback`、`POST /ota`）永不自动重试。

### 4.4 store.ts — 状态分层

单一 store，按切片订阅（`subscribe(slice, fn)` 返回取消函数，`lifecycle.ts` 收集，页面卸载时统一释放）。

| 切片 | 来源 | 规则 |
| --- | --- | --- |
| `conn` | transport | connecting / online / offline / left（bye 后终态） |
| `caps` | hello.caps、caps 帧 | 设备有两种 caps 帧：普通 `{"t":"caps","caps":{…}}` 与蜂窝 `{"t":"caps","cellular":true,"caps":{…}}`（`WebLogic.cpp:350–366`），普通帧不含蜂窝键。store 分两桶 `gnssCaps` / `cellularCaps` 各自整体替换，对外提供合并视图。蜂窝可见性用 `has(caps,"net.enable")`（与 V1 `app.js:76,660,1186–1193` 相同）。caps 变化时重算可见性，已不支持的脏草稿作废并提示 |
| `config` | config 帧 | 设备确认值，唯一可信源 |
| `pending` | request-queue | key → {value, reqId, clearBy}。显示值 = pending ?? config。清除方式由 `schema/settings.ts` 按键声明：`config`（下一帧 config 出现该键）、`status:bt`（`bt.wl.add/del` 在 ACK 后等 `status.bt.whitelist` 更新）、`catalog`（`gnss.out.*` ACK 后刷新目录）、`ack`（只写密钥 `net.pass`、`ntrip.pass`：ACK ok 即清除，回显为“已设置/未设置”，永不显示值）。error/unknown/cancelled 立即回退 |
| `drafts` | 表单 | 多字段表单（APN、NTRIP、SN）；`config` 更新不覆盖“脏”草稿，显示“设备值已变化”提示；caster 改动后源表结果作废（FM-67） |
| `status` | status 帧 | 组级替换：`status[group] = frame[group]`；无深合并；断线或收到新 `hello` 时整个切片清空，各项显示 `--`/Unavailable |
| `telemetry` | `status.pos`（瞬时值在 `status` 切片）、P5a `sat` 帧 | 环形缓冲只从新到的帧追加，缺字段或空组产生断点，不回填旧值；重连清空 |
| `op` | ota/factory/system | 独占：idle / ota.* / rebooting / resetting；非 idle 时普通设置控件禁用 |
| `ui` | 本地 | theme、lang、route、卡片折叠（`rtk.card.<id>`，FM-86）；localStorage 读写包 try/catch，失败用默认值 |
| `factory` | unlock ack | 会话级；断线清除；永不持久化 |

### 4.5 router.ts — Hash 路由

`#/overview` 默认。路由表带 caps 守卫：守卫不满足时页面不在导航中出现，直接访问显示“此设备不支持”空状态。
切换页面：卸载旧页（释放订阅、定时器、ResizeObserver），焦点移到新页 `<h1>`；`document.visibilityState`
为 hidden 时图表停止重绘。

## 5 信息架构与功能归属

页面与 FM 映射（FM 编号见 `docs/reports/WV2-P0b-feature-matrix.md`；“Header”指全局状态条）：

| 页面 | 路由 | 内容与 FM | 显示条件 |
| --- | --- | --- | --- |
| Header（全局） | — | 连接状态与 `Upgrading`/`Rebooting`（FM-01、FM-84）、Fix（FM-10）、卫星数（FM-11）、设备名（FM-05）、`GGA held`（FM-22）、主题切换 | 总是 |
| Overview | `overview` | 定位：Fix、卫星、HACC（≥1000 mm 显示 m，FM-12）、观测速率（FM-13）；GNSS 模块状态/型号/固件（FM-07–09）；4G 与 NTRIP 状态（FM-47、FM-52）；GGA Gate 状态（FM-20–22）；设备：板型（FM-02）、固件（FM-03）、SN（FM-04）、Wi-Fi 模式指示（FM-06）、运行时间（FM-68） | 总是 |
| GNSS | `gnss` | 定位速率（FM-14）、星座（FM-15–18）、截止角（FM-19，Stepper 700 ms 合并）、模块信息只读（FM-07–09） | 总是 |
| Satellites | `satellites` | 天空图、C/N₀、卫星表、星座过滤、Used 区分 | P5a 之后，caps `telemetry.sat` |
| Position | `position` | Lat/Lon/高程(MSL)、HACC、DOP、差分龄期、精度趋势、ENU 散点 | P5a 之后，caps `telemetry.pos`；之前不出现在导航（避免与 Overview 重复） |
| Data Output | `output` | 动态目录 NMEA/RTCM（FM-23–46：configured/default/applied、Off 仅在允许时、`ignored>0` 提示、非法历史值 disabled）、预设与恢复默认（规则见 §5.1）、GGA Gate 开关与阈值（FM-20–21）、“保存到设备” `cmd save`（V1 无入口） | 总是 |
| Network | `network` | 4G 阶段与 `enable_pending`（FM-47、FM-51）、SIM（FM-48）、CSQ（99→`--`，FM-49）、IP（FM-50）、4G 启用（FM-53）、APN（FM-54）、用户名/密码（FM-55–56）、认证方式（FM-57）；Wi-Fi 热点只读：SSID（= `hello.bt_name`）、当前访问地址（`location.host`）——协议 v1 无更多 SoftAP 字段 | 4G 部分按 `has(caps,"net.enable")` |
| NTRIP | `ntrip` | 启用（FM-58）、连接状态（FM-52）、Caster/端口/挂载点/用户/密码（FM-59–63）、GGA 间隔（FM-64）、RTCM 来源（FM-65）、源表获取六态与选点填入草稿（FM-66–67） | `has(caps,"net.enable")` |
| Bluetooth | `bluetooth` | 白名单增删 ≤4（FM-72–74）、配对窗口（FM-75） | 总是 |
| Diagnostics | `diagnostics` | `status.dev` 运行时间、堆、内部堆、最大块、复位原因常驻（FM-68–71）；`cmd diag`、`cmd diag.tasks`（V1 无入口）；前端计数（丢帧、迟到 ACK、超时、重连次数） | 总是 |
| Firmware | `firmware` | OTA 全流程（FM-80–84）、回滚（FM-85） | 总是 |
| System | `system` | 设备信息、控制台档位（FM-76）、断网告警卡片（G6-4：开关/阈值/蜂鸣/PDP-NTRIP-MQTT 掩码，快照缺失显示不可用）、主题三态（FM-87）、语言、卡片折叠复位、退出回蓝牙（FM-77）；空闲自动退出提示（FM-78） | 总是；断网告警卡片按 `ind.netlost.*` caps 显示 |
| Factory | `system/factory` | 解锁（FM-79，徽标 LOCKED/UNLOCKED）、SN 写入（FM-80）、恢复出厂（FM-81） | System 页“维护”区进入；侧栏不单列一级 |

FM-86（卡片折叠记忆）、FM-88（门户 HTTP 行为，后端）以及离线只读遮罩为跨页项，分别在 `ui` 切片、测试计划 §3、shell 落地。P2 完成时用脚本从功能矩阵抽取 FM 编号，与本表和测试映射表做差集，必须为空。

- PC（≥1024 px）：左侧固定 Sidebar（分组：监控 Overview/Satellites/Position/Diagnostics；配置 GNSS/Data Output/
  Network/NTRIP/Bluetooth；维护 Firmware/System），顶部 Header。
- 平板（640–1023 px）：Sidebar 折叠为图标栏。
- 手机（<640 px）：顶部紧凑 Header + 底部 Tab（Overview / GNSS / Output / More），More 打开 Drawer 列出其余页面。
- 离线时（`conn` ≠ online）所有配置控件只读，页面顶部 Alert 说明（V1 `body.offline` 行为，属 FM-01）。

### 5.1 输出预设与恢复默认

- 预设不硬编码报文表：每个预设是“报文名 → 期望周期”的意向表，提交前按当前 catalog 过滤——目录里没有的报文跳过，
  期望周期不在该报文 `periods` 内的取不大于期望值的最大允许值，仍无则跳过；跳过项在确认对话框中列出。
- 恢复默认：只对当前 configured ≠ default 的条目发 `set <key>=default`，确认框显示条数。
- 两者都是逐条串行批量（§4.3 规则），每条会触发接收机重配，确认框提示预计耗时（条数 × ~1 s）。

## 6 遥测与图表（P5a/P5b）

- 帧格式以 `docs/reports/WV2-P0b-telemetry-matrix.md` 草案为起点，P5a 任务卡定稿并写入 `ws-protocol.md`
  （增量：新增 `t:"sat"` 分页帧、`status.pos` 组、caps `telemetry.{sat,pos}`）。V1 页面忽略未知 `t`/组，兼容。
  `sat.age_ms` 是龄期（差值）而非时间戳，设备端钳制到 `INT32_MAX` 后发标量，不用 `[hi16,lo16]`（P0b 复审 Minor-4）。
- 设备发送频率 ≤1 Hz；仅在至少一个客户端位于 Satellites/Position 页时发送（上行订阅命令，P5a 定稿）。
  Overview 不显示天空图，不订阅遥测。
- 浏览器缓冲：趋势 120 点（1 Hz × 120 s），ENU 散点 300 点，均为定长环形缓冲；重连/切换参考点清空。
- 天空图：北上、方位顺时针、`r = R·(90−el)/90`；实心 = used，空心 = 仅可见；仰角 <0 或无效不画。
- 缺失字段显示 Unavailable，不补 0；HACC/VACC 标注“接收机估计”，不称“误差”。

## 7 预算

| 指标 | 上限 | 目标 |
| --- | ---: | ---: |
| 生产包 gzip（pack.py / build-post.mjs 实测） | 98,304 B（96 KiB，PR #5 MD3 修订；初版 65,536 B） | ≤ 86,016 B |
| 运行时外部请求 | 0 | 0 |
| 业务 HTTP 请求（`/`、`/ws`、`/ota/info`；不含浏览器自动的 `/favicon.ico` 204） | 3 | 3 |
| WS 连接 | 1 | 1 |
| Toast 同时显示 | 3 | 3 |
| 请求队列 | 32 | — |
| 未捕获异常 / 资源 404 | 0 | 0 |

`pack.py` 超上限即构建失败；`npm run build` 打印 gzip 体积，超过 49,152 B 目标时警告。

## 8 后端改动边界

- WV2-P2：`tools/web_mock/pack.py`（上限、`subn` 断言）、`main/CMakeLists.txt` 日志文案、`WebServer.cpp` 注释；
  `tools/web_mock/web_mock.py` 增加 `--scenario` 与 `--index <gz>`（用打包产物而不是源文件提供页面）。无 C++ 逻辑改动。
- WV2-P5a（已完成，HIL-2 通过）：`tele.on`/`tele.off` 订阅与 `sats`/`pos` 帧（`ws-protocol.md` §8），
  限 `main/modules/web/`、`components/web_proto/` 及只读访问 GNSS 快照；遥测相对 `status` 错开半周期以保证 1 Hz。
  逐频点 C/N₀、VACC、RTCM 报文计数仍属 REQUIRES BACKEND；只读 `cmd config.get` 未做。
- WV2 修复（HIL-1 后）：`WebServer.cpp` 异步发送后刷新 httpd LRU 计数，避免只收不发的 WS 被第 3 个 HTTP 连接淘汰。
- WV2-C1：`status.corr` 差分来源与 `RtcmArbiter` 新鲜度、OLED 来源显示（`docs/reports/WV2-C1-correction-source.md`）。

## 9 安全边界与已知风险

- **HTTP / WS 应用层认证（2026-12-14 PR #4 `2eaedf3` 已落地）**：除 SoftAP WPA2 外，已启用 WebAuth 账号登录（`GET /login`、`POST /auth/login`、`POST /auth/logout`、`GET /auth/me`、`POST /auth/password`）、`rtk_sid` 会话 Cookie、按 IP 登录失败限速（`429`）；未登录访问主页面重定向至 `/login`，访问 `/ota*`、`/ca*` 返回 `401`，未认证连接 `/ws` 立即以关闭码 `4401` 断开。
- OTA 头检查非签名；未启用 Secure Boot。UI 文案不得称“签名校验”。
