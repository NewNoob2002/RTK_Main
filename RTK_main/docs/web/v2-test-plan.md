# WebUI V2 测试计划

状态：已实施（WV2 已合入 `main`，现行实现见 `main/web/app`；设计定稿于 WV2-P1 草案 r2，2026-12-01；r2 按 P1 评审补错误码、保存五态、FM 映射、浏览器矩阵与 soak 方法）。
结果分级：PASS / FAIL / BLOCKED / NOT VERIFIED / NOT APPLICABLE。
Mock 结果只证明前端逻辑；任何“设备行为”结论必须来自 HIL（§6）。

## 1 层次

| 层 | 工具 | 位置 | 内容 |
| --- | --- | --- | --- |
| 单元 | Vitest + happy-dom | `main/web/app/tests/unit/` | protocol decoder（类型错、超长、容器上限截断、空组）、request-queue（id 1..65535 回绕跳 0、超时→unknown、在队列→cancelled、迟到 ACK 丢弃、`queue_full`、`too_long` 按 UTF-8 字节、table 槽 `busy`、`diag` 帧按 id 结束请求）、store（组替换、空组、断线清空、caps 两桶、pending 四种清除方式）、ring-buffer、geo（LLH→ECEF→ENU，已知点误差 < 1 mm）、skyplot 投影、i18n 键覆盖、OTA 头解析、预设按 catalog 过滤、产物 ES2017 可解析（acorn） |
| 集成 | Vitest + Node `ws` 假服务端 | `tests/integration/` | 重连退避 1/2/4/8/8、hello→caps→config→status 序列、caps 变化使草稿作废、断线时在途转 unknown/排队转 cancelled 且不重放、批量中途失败中止 |
| E2E | Playwright | `tests/e2e/` | 生产产物由 `web_mock.py --scenario X --index builds/web-dist/index.html.gz` 提供（与固件同一打包链） |
| 视觉回归 | Playwright `toHaveScreenshot` | `tests/e2e/visual/` | 8 个核心页面（Overview、GNSS、Data Output、Network、NTRIP、Firmware、System、Factory）× {Light, Dark} × {390×844, 1440×900}，外加 zh × 390 抽 4 页 = 36 张；基线存 `builds/web-artifacts/baseline/`（不入库） |
| 稳定性 | Playwright 长跑 | `tests/e2e/soak.spec.ts` | 见 §1.2 |

### 1.1 浏览器矩阵

- Chromium：全部 E2E + 视觉回归 + soak。
- WebKit：冒烟子集（E-01、E-02、E-03、E-04、E-12、E-14、E-20、E-26、E-30）+ 2 张截图/主题。
- Firefox：可选（环境装得上就跑冒烟子集，否则记 NOT VERIFIED）。
- 引擎模拟不能代替真机门户窗口（QG-21）。

### 1.2 Soak 方法

- mock `normal`，status 1 Hz 推送；每 10 s 切页，每 5 min 触发一次 `disconnect`→`reconnect`。
- 前 2 min 预热不计；之后每 60 s 经 CDP `HeapProfiler.collectGarbage` 后采样 `performance.memory.usedJSHeapSize`
  （仅 Chromium）与 `document.getElementsByTagName('*').length`。
- 仅开发/测试构建暴露 `window.__rtkDebug = {subs, timers, sockets, toasts}`（构建时常量剔除，生产包断言不含该名）。
- 通过条件：30 min 末与预热后首个样本相比 DOM 节点、订阅数、定时器数相等，JS 堆比值 ≤ 1.1；sockets 恒为 1；
  未捕获异常 0。

### 1.3 V1 回归资产

- `web_mock.py --selftest` 继续通过，并新增场景断言。
- `tools/web_mock/e2e_ota_ui.mjs`（V1 FakeDOM 夹具）已在 P4 切换时删除；其断言由 Playwright
  `tests/e2e/p4a-firmware.spec.ts`（E-19…E-23）与 `tests/unit/p4a-firmware.test.ts` 覆盖，对照表见
  `docs/reports/WV2-P4a-firmware-system-factory.md`“V1 断言覆盖”节。

## 2 Mock 场景（扩展 `tools/web_mock/web_mock.py`：`--scenario <name>`，确定性，无随机）

| 场景 | 行为 |
| --- | --- |
| `normal` | 默认（现有行为） |
| `nofix` / `single` / `float` / `fixed` | `status.gnss.fix` 固定，`hacc_mm` 相应缺失/给值 |
| `limited` | caps 缺星座、无 cutoff、无蜂窝 caps 帧、目录仅 GGA/RMC |
| `caps-change` | 连接 20 s 后推送新普通 caps（速率集合变化）；蜂窝 caps 帧不变 |
| `gnss-fail` | `state=failed`，gnss 组只有 state |
| `cell-offline` | 发蜂窝 caps 帧，status.cellular 未注册、CSQ 99 |
| `ntrip-fail` | NTRIP 连接错误状态 |
| `ack-timeout` | 指定键不回 ACK |
| `ack-late` | ACK 延迟 4 s（超过前端 3 s） |
| `ack-error` | 指定键回 `ok:false`，依次覆盖 `ws-protocol.md` §5 全部码：`bad_json` `too_long` `unknown_key` `bad_value` `locked` `busy` `unsupported` `failed` `timeout` |
| `save-fail` | `cmd save` 回 `failed`；`save-timeout`：不回 |
| `disconnect` | 30 s 后关闭 WS；`reconnect`：关闭后 5 s 恢复 |
| `table-ok` / `table-empty` / `table-timeout` / `table-error` | ntrip.table 正常列表 / 空 / 不回 / 回 `ok:false`（`failed`、`busy`） |
| `ota-ok` / `ota-fail` / `ota-stall` / `ota-busy` | 复用现有 OTA 注入开关；`ota-fail` 覆盖 `WebOtaReply.hpp:23–51` 全部错误码 `busy` `state` `length` `too_large` `bad_image` `validate` `timeout` `aborted` `flash`；回滚 409 `no_valid_other`（`WebOta.cpp:576`） |
| `ota-info-fail` | `GET /ota/info` 返回 500 或不回 |
| `factory-locked` | unlock 总是 `bad_value`（`WebModule.cpp:620–628`） |
| `netlost-omit` | caps 含 `ind.netlost.*`，但 `config` 省略该组快照（模拟 G6-1 1024 B 截断） |
| `invalid` | 混入非 JSON、未知 t、未知 status 组、类型错误字段、超长字符串、含 `<script>`/`<img onerror>` 的设备字符串 |
| `storage-off` | E2E 注入使 localStorage 读写抛异常 |
| `telemetry` | P5a 后：按协议发 sat 分页 + status.pos（固定数据集） |

每个场景在 `--selftest` 中至少一条断言。`--index <gz>` 让 mock 以打包产物提供 `/`。

## 3 E2E 用例

E-01 首次加载：业务请求 = 3、外部请求 0、404 0、控制台错误 0 · E-02 断开→退避→恢复，未保存草稿保留 ·
E-03 Overview 首屏（各 fix 场景文字 + 颜色 + 非颜色标识） · E-04 定位速率：成功 / `bad_value` / 超时→unknown 文案与“重新连接以同步” ·
E-05 星座开关与 caps 限制 · E-06 截止角越界本地拦截、Stepper 合并 · E-07 目录加载、单条修改、Off 仅在允许时、`ignored>0` 提示、非法历史值 ·
E-08 预设按 catalog 过滤、跳过项列出、部分失败三组结果 · E-09 恢复默认只发 overridden 条目 ·
E-10 GGA Gate 开关与阈值、`GGA held` 状态 · E-11 `cmd save` 成功 / `save-fail` / `save-timeout` ·
E-12 4G 表单保存五态（未保存、正在保存、已保存、部分成功或未知、失败），`net.enable` 最后发送、`enable_pending` ·
E-13 NTRIP 表单五态，密码只写不回显、不入 localStorage，caster 改动使源表作废 ·
E-14 源表 Loading/Success/Empty/Timeout/Error/Retry，进行中按钮禁用 · E-15 config/status 刷新不覆盖脏草稿 ·
E-16 白名单增删、MAC 格式校验、上限 4 · E-17 配对窗口 · E-18 Diagnostics 常驻项 + `cmd diag`/`diag.tasks` 渲染与截断提示 ·
E-19 OTA 本地预检：错误文件、错 project、空、截断、超大、快速切换文件、同版本提示 ·
E-20 OTA 成功全状态机（100% 上传 ≠ 验证成功；Accepted→Rebooting；不显示 Boot Confirmed 除非重连后版本确认） ·
E-21 OTA 停滞、断开、服务端全部错误码（文案逐码映射，未知码显示原码） · E-22 OTA 期间普通设置禁用 ·
E-23 回滚：`other == null` 禁用、409 `no_valid_other`、busy、成功；`ota-info-fail` 时 Firmware 页错误态与重试 ·
E-24 Factory：解锁 `bad_value`、成功、断线清除、SN 写入、恢复出厂二次确认文案（清配置/重启/断 Wi-Fi） ·
E-25 退出回蓝牙与空闲退出（bye 终态，不重连） · E-26 主题三态 + `storage-off` 降级 · E-27 中英文切换、协议值不翻译、360 px 长文本 ·
E-28 `invalid` 场景无异常、无 HTML 注入 · E-29 caps-change 草稿作废提示 · E-30 键盘全流程（Tab/Enter/Esc）与 Dialog 焦点 ·
E-31 P5b：天空图投影（北上、顺时针、Used 实心）与卫星表一致 · E-32 P5b：趋势/散点缓冲上限 ·
E-33 全局反馈：离线整页只读、行内 pending、不支持行内说明、Header `Upgrading`/`Rebooting`、Factory `LOCKED`/`UNLOCKED`、`prefers-reduced-motion` ·
E-34 卡片折叠记忆与复位 · E-35 控制台档位只读显示 · E-36 断网告警卡片（四键读写、掩码至少选一、快照缺失显示不可用） · E-37 NTRIP TLS 开关双向保存

### 3.1 FM ↔ E 映射

| FM | E | FM | E | FM | E |
| --- | --- | --- | --- | --- | --- |
| 01 | E-02、E-33 | 02–06 | E-03 | 07–09 | E-03、E-05 |
| 10–13 | E-03 | 14 | E-04 | 15–18 | E-05 |
| 19 | E-06 | 20–22 | E-10 | 23 | E-07 |
| 24–46 | E-07、E-08、E-09 | 47–51 | E-12 | 52 | E-03、E-13 |
| 53–57 | E-12 | 58–65 | E-13 | 66–67 | E-14、E-13 |
| 68–71 | E-18 | 72–74 | E-16 | 75 | E-17 |
| 76 | E-35 | 77–78 | E-25 | 79–81 | E-24 |
| 82 | E-23 | 83 | E-19 | 84 | E-20、E-21、E-22 |
| 85 | E-23 | 86 | E-34 | 87 | E-26 |
| 88 | QG-21（手动）+ §3.2 | | | | |

P2 起由脚本检查：功能矩阵中每个 FM 至少出现在本表一次。

### 3.2 门户窗口可自动化部分

真机门户窗口只能手动（QG-21）。可在 mock/HIL 上自动化的部分：`/generate_204`、`/hotspot-detect.html` 等探测路径
按 `WebServer.cpp:92–94` 列表现有行为返回、首页在无 localStorage、无 `crypto.subtle`、非 Secure Context 下可用（E-26 覆盖）。

## 4 视口

360×640、390×844、412×915、768×1024、1024×768、1280×800、1440×900、1920×1080。
每个视口（Chromium）：无水平滚动（`scrollWidth ≤ innerWidth`），导航可达全部页面，触控目标 ≥ 44 px（<640 px）。

## 5 质量门禁（QG）

| 编号 | 门禁 | 命令 / 证据 |
| --- | --- | --- |
| QG-01 | TypeScript strict 无错误 | `npm run typecheck` |
| QG-02 | Lint（无 innerHTML、styles 外无颜色字面量、禁用 API）、CSS 兼容、无循环依赖 | `npm run lint`、`lint:css`、`check:cycles` |
| QG-03 | 单元 + 集成全过 | `npm test` |
| QG-04 | 产物可复现 | `npm run check:dist` |
| QG-05 | 产物 ES2017 可解析 | 单测 `syntax.test.ts` |
| QG-06 | gzip ≤ 65,536 B（目标 ≤ 49,152 B） | `python3 tools/web_mock/pack.py` |
| QG-07 | 0 外部请求、0 404、业务请求 = 3 | E-01 |
| QG-08 | E2E：Chromium 全过、WebKit 冒烟全过 | `npm run e2e` |
| QG-09 | 8 视口无水平滚动 | §4 |
| QG-10 | 视觉回归评审通过（Architect 人工） | 截图集 |
| QG-11 | 对比度（token 表自动检查） | `npm run check:contrast` |
| QG-12 | 键盘与焦点 | E-30 |
| QG-13 | 30 min 稳定性 | §1.2 |
| QG-14 | mock 自检通过；原 `e2e_ota_ui.mjs` 断言已被 Playwright 覆盖（P4a 报告对照表） | `web_mock.py --selftest`、§1.3 对照表 |
| QG-15 | 固件构建通过、IRAM/DRAM 不变 | `idf.py build` + `size`，对比 P0b 基线 |
| QG-16 | `tools/ci/run_gates.sh` | 全量 |
| QG-17 | 冻结文件校验 | `sha256sum -c docs/frozen.sha256` |
| QG-18 | HIL：页面加载与功能抽检 | §6 |
| QG-19 | HIL：堆不劣于 V1 | §6 |
| QG-20 | 安全：XSS 用例、凭证不落 localStorage、生产包无 `__rtkDebug`/mock | E-13、E-28、构建断言 |
| QG-21 | 门户窗口（Android/iOS） | 用户手动，否则 NOT VERIFIED |
| QG-22 | P5a 协议：host 测试 + 帧 ≤1024 B + HIL | P5a 任务卡 |

## 6 HIL（Architect 执行，整机 `/dev/ttyUSB0` WiFi OTA）

V1 与 V2 同条件对比：`tools/hil/web_load.py` 首页传输 20 次中位数/P90；配置态 600 s 内 Free/Min/Largest；
GNSS 速率、星座、目录一条、白名单增删、源表一次（有 4G 时）、OTA 同版本上传一次、退出回蓝牙。
不执行出厂恢复、回滚、Flash 擦除（除非用户另行授权）。
