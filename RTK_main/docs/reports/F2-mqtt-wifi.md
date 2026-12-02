# F2 — MQTT 在 Wi-Fi 模式运行 + 网页 MQTT 状态（实施报告）

- 日期：2026-12-02
- 分支：`feat/f2-mqtt-wifi`（基线 `a6e06d3`）
- 任务卡：`docs/tasks/F2-mqtt-wifi.md`
- 上游决策：ADR-0026 §7a、§8；N3a；N3b；`docs/web/ws-protocol.md`

---

## 1. 改动摘要

### D1：去门控（MQTT 与服务器报警在 Wi-Fi 模式生效）

- `main/modules/net/NetModule.cpp`：删除 `NetModule::pollMqtt()` 中的 `context_->radioMode == RadioMode::kBluetooth` 门控；保留其余门控条件（`rt.enabled && !rt.devOff && !rt.gate.lowLatched() && !rt.shutdownStarted && !rt.mqttManualStop`），同一 `enabled` 同时控制 `rt.mqtt.poll()` 与 `net::stepServerWarning()`。
- `main/modules/net/ServerWarning.hpp`：更新 `stepServerWarning()` 参数注释，移除“蓝牙模式”限制说明。
- `docs/tasks/N3a-mqtt.md`：在第 53 行加注“其中‘Wi-Fi 配网模式下不建链’已由 ADR-0026 §8 替代”。
- **BT↔Wi-Fi 切换路径复核**：
  - 全仓库复核 `requestRadioMode()`（`main/app/RadioMode.cpp`）及全部调用方（`WebModule`、`ConsoleSetup`、`BtLinkModule`、`OledActions`），切换路径中**没有**显式停止 MQTT 的代码。
  - `main/app/BootBuffers.cpp`（`hasNet`）与 `main/module_list.inc`（`NetModule` 为 `kNormalOnly`、`IndicatorModule` 为 `kAlways`）均已在 Wi-Fi 模式下启用。
  - 注：受 ESP32 BT/Wi-Fi 启动期互斥约束（ADR-0017），BT↔Wi-Fi 切换经 `esp_restart()` 软重启进入目标模式，重启后 `NetModule` 按持久化配置自动经 4G 建链 MQTT（与 NTRIP 一致）。

### D2：WebSocket `status.mqtt` 分组与节流

- `main/modules/web/WebLogic.hpp` / `main/modules/web/WebLogic.cpp`：
  - 新增 `MqttWebState`（`off|idle|connecting|online|backoff|closing`）、`MqttWebStatus`、`mqttWebState()`、`mqttStateName()`、`shouldSendMqttGroup()`、`writeMqttGroup()`。
  - `StatusSnapshot` 新增 `std::optional<MqttWebStatus> mqtt`，仅在蜂窝/MQTT 可用（`netConfig.available == true`）时由 `WebModule::sampleStatus()` 采样；非蜂窝板省略该组。
  - 线格式：`{"mqtt":{"state":"...","err":<i32>,"pub_ok":<u32>,"pub_fail":<u32>,"rx":<u32>,"warn":0|1|2}}`。
  - **节流选择与理由**：完全复用现有 1 Hz `status` 推送节拍，不增加帧率；首次 `status` 或关键字段（`state`/`err`/`warn`）变化时在当拍立即推送；仅计数器（`pub_ok`/`pub_fail`/`rx`）变化时按 `kMqttCounterThrottleMs = 5000 ms`（≥ 5 s）节流。理由：`mqtt.interval` 最低可配为 1 s 且下行可能连续到达，按 5 s 节流匹配默认遥测周期，避免每秒追加 80–115 B 挤占 TX 邮箱，同时确保链路状态、错误码和服务器报警零延迟展示。
- `main/modules/web/WebModule.hpp` / `main/modules/web/WebModule.cpp`：
  - `ClientSlot` 新增 `lastMqttSentMs`；当某拍仅因计数节流省略 `mqtt` 分组时，保留 `slot.lastStatus.mqtt` 为上次实际发送基线，确保满 5 s 后增量不丢。
- `docs/web/ws-protocol.md`：更新 §1、§2 并新增 §9 文档化 `status.mqtt` 字段与节流策略。

### D3：网页 MQTT 状态卡片、i18n 与 Mock

- `main/web/app/src/core/protocol.ts`：`StatusGroups` 与 `decodeFrame()` 新增 `mqtt` 分组严格校验（`err` 为 int32，`pub_ok`/`pub_fail`/`rx` 为 uint32，`warn` 限幅 `0..2`）。
- `main/web/app/src/pages/network.ts`：Network 页 MQTT 卡片头部增加状态徽标（语义色 + 几何形状 + 本地化文字，不单靠颜色），正文表单上方增加只读状态栏：最后错误码、发布成功/失败数、收到消息数、服务器报警状态（带颜色 + 形状 + 文字徽标）。
- `main/web/app/src/i18n/en-b.ts` / `zh-b.ts`：补全中英文状态、标签与报警文案。
- `main/web/ui/{index.html,app.js,app.css}`：由 `npm run build:ui` 重新生成入库。
- `tools/web_mock/web_mock.py`：`CELLULAR_CAPS` 补齐 `mqtt.*` 配置键与校验，`_send_status_locked` 按同款 5 s 计数节流发送 `status.mqtt`，新增 `mqtt-online`、`mqtt-warn`、`mqtt-backoff` 三个场景及 `--selftest` 覆盖。

### D4：内存与边界约束

- ESP32 侧无新增堆分配；`MqttWebStatus` 为 20 B 值类型，随 `ClientSlot` 落入 Wi-Fi 模式专属 `BootArena`（蓝牙模式零增量）。
- 未触碰 `main/modules/fence/`、蓝牙协议及 `Frame.hpp`。

---

## 2. 偏离与说明

1. **`status.mqtt.state` 保留 `closing`**：任务卡示例列出 `idle|connecting|online|backoff|off`，实际 `app::mqtt::State` 含 5 态（`kIdle`/`kConnecting`/`kOnline`/`kBackoff`/`kClosing`）。实施时将 `kIdle && !mqtt.enable` 映射为 `off`、`kIdle && mqtt.enable` 映射为 `idle`、其余四态原样映射并保留 `closing`，与控制台 `mqtt status` 一致并写入 `docs/web/ws-protocol.md` §9。
2. **既有基线检查项说明**：
   - `sha256sum -c docs/frozen.sha256`：本任务未修改任何 `frozen.sha256` 条目；基线 `a6e06d3` 上 `components/stream_demux/CMakeLists.txt` 与 `sdkconfig.defaults` 已存在既有校验和不匹配，未作改动。
   - `tools/g7b_check/g7b_check.py --build builds/F2-hil`：自有目标文件 171 个，堆白名单放行 0 个堆符号，`__cxa_guard` 0 处；ELF 中 `TraceText.cpp.obj` 拉入 `functexcept.o`（`_ZSt24__throw_out_of_range_fmtPKcz`）为基线既有项，与 F2 无关。

---

## 3. 验证记录

| 检查项 | 命令 | 结果 | 备注 |
|---|---|---|---|
| 主机检查（普通） | `cmake -S tools/main_host_check -B builds/F2-host -G Ninja && cmake --build builds/F2-host && ctest --test-dir builds/F2-host --output-on-failure` | **PASS** | 241/241（含新增 `wifi_mqtt_allowed` 双向、`testMqttFrames`、`testMqttStatusPushAndThrottle`） |
| 主机检查（ASan/UBSan） | `cmake -S tools/main_host_check -B builds/F2-host-asan -G Ninja ... && cmake --build ... && ctest ...` | **PASS** | 241/241 |
| C++ 格式门禁 | `clang-format --style=file --dry-run --Werror <9 个改动 C++ 文件>` | **PASS** | 0 违规 |
| 函数注释门禁 | `python3 -I tools/doc_check/doc_check.py --base a6e06d3` | **PASS** | 改动函数 10 个，不合格 0 个 |
| Web mock 自检 | `python3 tools/web_mock/web_mock.py --selftest` | **PASS** | 37 个场景（含 `mqtt-online`/`mqtt-warn`/`mqtt-backoff`）与协议校验全过 |
| 网页静态门禁 | `npm run typecheck && npm run lint && npm run lint:css && npm run check:cycles && npm run check:contrast && npm run check:fm` | **PASS** | 124 对比度对 min 3.28；88 FM 条目全覆盖 |
| 网页单测与集成 | `npm test` | **PASS** | 18 文件 163/163（含新增 `protocol.test.ts` 与 `p4b-pages.test.ts` MQTT 用例） |
| 网页产物一致性 | `npm run build:ui && npm run check:dist` | **PASS** | 两次独立构建与 `main/web/ui` 逐字节一致 |
| 网页 E2E + 视觉回归 | `PW_CHROMIUM=... WV2_MOCK_PORT=8805 WV2_GALLERY_PORT=8806 npx playwright test` | **PASS** | 115/115（含新增 3 项 F2 MQTT E2E、24 张 P4b 截图无溢出/遮挡、25 张视觉基线对比） |
| 固件构建 | `. ~/esp/esp-idf/export.sh && IDF_COMPONENT_MANAGER=0 idf.py -B builds/F2-hil -DSDKCONFIG=builds/F2-hil/sdkconfig build` | **PASS** | 0 error，产物 `builds/F2-hil/rtk_main.bin` |
| 堆白名单检查 | `python3 -I tools/g7b_check/g7b_check.py --build builds/F2-hil` | **PASS（新增部分）** | 自有代码 0 堆符号；`TraceText.cpp.obj` 拉入 `functexcept.o` 属基线既有 |
| 硬件在环（HIL） | — | **NOT_RUN** | 由 Architect 在真机执行（见 §5） |

---

## 4. 体积与资源统计

### 网页单页体积（ADR-0017 硬上限 65,536 B，F2 预算 ≤ +600 B）

| 指标 | 基线（`a6e06d3`） | 本次（F2） | 增量 | 预算/上限 |
|---|---|---|---|---|
| Raw HTML+CSS+JS | 199,448 B | 201,256 B | +1,808 B | — |
| **Gzip (`index.html.gz`)** | **63,492 B** | **64,013 B** | **+521 B** | **≤ +600 B / ≤ 65,536 B（97.7%）** |

### WebSocket 帧预算（硬上限 1,024 B）

- `status` 最坏全量帧（`dev` + 39 B ASCII `gnss.fw` + 4 MAC `bt` + `cellular` + `corr` + `mqtt`）：**838 B / 1,024 B**（`mqtt` 组最坏 +115 B，余量 186 B）。

### 固件 Flash / RAM（`builds/F2-hil`）

| 指标 | 基线（N3b `docs/reports/N3b-server-warning.md`） | 本次（F2） | 增量 | 说明 |
|---|---|---|---|---|
| `rtk_main.bin` | 1,623,904 B | **1,625,840 B** | **+1,936 B** | 含网页 gzip +521 B 及 C++ `status.mqtt` 编码/采样约 +1,415 B |
| OTA 分区剩余 | 17% | 340,240 B（17%） | — | 分区大小 1,966,080 B（`0x1e0000`） |
| DRAM 静态占用 | — | 99,833 B（80.14%） | 0 B（蓝牙模式） | `ClientSlot::lastMqttSentMs` 与 `MqttWebStatus` 位于 Wi-Fi 模式 `BootArena` |
| IRAM | — | 115,399 B（88.04%） | — | 剩余 15,673 B |

---

## 5. 留给 Architect 的 HIL 验收清单

- [ ] 烧录 `builds/F2-hil/rtk_main.bin` 到 P2 真机，确认启动无异常日志。
- [ ] 进入 Wi-Fi 模式（`radio wifi` 或按键切换），确认 4G 拨号就绪后 **NTRIP + MQTT + 网页**三者同时运行。
- [ ] 记录 Wi-Fi 模式并发运行时的堆统计（`sys status` / 网页 Diagnostics），核对 **min heap ≥ 40 KB**（ADR-0017 预算）与 `net` 任务栈 HWM。
- [ ] 在网页 `#/network` MQTT 卡片核对：状态徽标（颜色 + 形状 + 中英文文字）、最后错误码、发布成功/失败计数（确认计数按 ≥ 5 s 更新且不增加 WS 帧率）、收到消息数、服务器报警状态。
- [ ] 向测试 broker 下发旧版 `warning="1"` / `"2"`：确认在 **Wi-Fi 模式**下触发/停止板载声光震报警，且网页 MQTT 卡片服务器报警徽标即时切换为“报警中 / 已解除”。
- [ ] 执行 BT ↔ Wi-Fi 切换（以及关闭/重启 `mqtt.enable`），确认切换后 MQTT 在目标模式下正常建链在线，无需人工干预。
