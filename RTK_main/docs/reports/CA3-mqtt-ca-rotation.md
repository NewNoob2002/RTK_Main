# CA3 实施与主机验收报告 — MQTT CA 远程两段提交与回滚

- **日期**：2026-12-07
- **基线提交**：`main@c5b9114`（CA1+CA2 已合入 `8f6cd86`，`fence-test` TLS 1.2 已合入 `a2ad4f3`）
- **状态**：**固件、协议扩展、联调工具与全部主机/IDF 门禁已通过（PASS）；P2 + EC600U 实机 HIL 与平台联调为 `NOT_RUN`（待到公司接实机执行）**
- **依据文档**：[CA3 任务卡](../tasks/CA3-mqtt-ca-rotation.md)、[CA3 协议扩展](../protocol/mqtt/ca3/README.md)、[CA3 平台确认清单](../handoff/sw-2026-12-08/CA3-platform-checklist.md)

---

## 1. 改动清单

### 1.1 固件与协议规范（`RTK_main/`）

- **协议扩展与向量检查**：
  - 新增 `docs/protocol/mqtt/ca3/README.md`、`ca3.json`、`vectors.json`，定义 `cfg.ca.get` / `cfg.ca.set` / `cfg.ca.reset`（`ver:1`）、`dev.ca` 事件与扩展错误码 `64 CA_PARSE_FAIL` / `65 CA_NOT_CA` / `66 CA_EXPIRED`（独立于冻结的 S0 v1.0.1）。
  - 更新 `tools/mqtt_spec_check/check_spec.py`，纳入 `ca3.json` 与 10 条 CA3 扩展向量校验。
- **CA 存储与非实时作业端口**：
  - `main/modules/ca/CaStore.hpp/.cpp`、`CaMetadata.cpp`（新）、`CaVerify.cpp`：补齐 `ca/mqtt_new` 候选暂存、读取、原子提交/丢弃与启动清理；复用单一按需上传缓冲，试连期间拒绝跨通道写入/删除；采用 NUL 结尾字面量常量 `kMqttNewKeyName`（`static_assert` 对齐 `kMqttNewKey`）消除 `string_view::data()` 静态告警。
  - `main/modules/ca/CaMqtt.cpp`（新）与 `main/modules/net/MqttCa.hpp`（新）：实现 CA3 顺序分片接收、60 s 空闲/断线作废及末页/提交/删除在 core 0 临时任务（4,096 B 栈，完成后自删除回收）执行；在 `tools/g7b_check/heap_allowlist.txt` 登记 `CaMqtt.cpp` 第 3 档任务回收。
- **MQTT 协议与试连状态机**：
  - `main/modules/net/MqttProto.hpp/.cpp`、`MqttFence.hpp`：在 `dev.caps.ops` 宣告三项 CA3 操作，新增 768 B 原位 base64 分片解码（含 `hexNibble()` 索引解析与零拷贝注释豁免）、响应编码与 `dev.ca` 事件编码。
  - `main/modules/net/MqttClient.hpp/.cpp`、`NetModule.cpp`、`main/modules/fence/FenceModule.cpp`：实现旧链路末页 QoS 1 发布确认后启动 60 s 试连窗口（使用独立 `UFS:n3a_trial.pem`）、试连通过后原子提升并复用新会话、失败/超时/存储异常/前置变更自动回滚旧 CA（必要时复位模组）并上报 `dev.ca`；拆分 `pollCaAbort` / `pollCaSettlement` 控制认知复杂度与函数长度。
- **主机测试与文档**：
  - `test/cellular/TestMqtt.cpp`、`test/cellular/CMakeLists.txt`、`test/nvs_store/FakeNvs.c`、`tools/main_host_check/CaCheck.cpp`、`tools/main_host_check/CMakeLists.txt`：新增 `testRotationStorage`、`testRemoteUploadExpiry`、`testCaRotation`、`testCaProtocol` 等 CA3 回归用例。
  - 同步更新 `docs/PROGRESS.md`、`docs/handoff/sw-2026-12-08/P2-software-handoff.md`、`docs/tasks/CA3-mqtt-ca-rotation.md`、`docs/handoff/sw-2026-12-08/CA3-platform-checklist.md`。

### 1.2 测试服务器与联调工具（`server/fence-test/`）

- `protocol/ca3.ts`（新）、`codes.ts`、`schemas.ts`、`envelope.ts`、`client.ts`、`index.ts`：加载 `ca3.json` Schema 与 `dev.ca` 事件校验，实现 768 B 分片、本地 X.509 预检与 `FenceClient.caGet/caUpload/caReset`。
- `sim/device.ts`、`fleet.ts`、`control.ts`、`cli.ts`：新增 `--ca3` / `--ca3-mqtt-pem` 模拟支持、三目标存储、MQTT 两段暂存/试连提交与回滚、以及 `POST /sims/:sn/ca` 故障注入控制口（未启用 `--ca3` 的旧模拟设备仍返回 `2 UNSUPPORTED`）。
- `src/manager.ts`、`src/http.ts`：`onEvt` 校验并落库 `dev.ca` 事件（推送 WS `t="ca"`）；新增 `POST /api/ca/inspect`、`GET /api/devices/:sn/ca`、`POST/DELETE /api/devices/:sn/ca/:target`（支持 `skip_precheck` / `sha256_override` 负向联调，日志不落盘 PEM 原文）。
- `conformance/serverSide.ts`、`testDevice.ts`、`cli.ts`：支持 `mqtts://` TLS 1.2（`--ca/--cert/--key/--servername`），新增 4 项 CA3 一致性用例（未宣告自动跳过）及直连真机的 `conformance ca3 <get|set|reset>` 子命令（`mqtt` 自动等 `dev.ca` 并执行 `cfg.ca.get` 对账）。
- `web/src/pages/ca.ts`（新）、`detail.ts`、`admin.ts`、`events.ts`、`test/e2e/run.mjs`、`README.md`：设备详情页新增「CA 证书 (CA3)」标签页及 Playwright E2E 用例；新增 `protocol/test/ca3.test.ts`、`sim/test/ca3.test.ts`、`src/test/ca3.test.ts`。

---

## 2. 固件资源对比（vs CA1+CA2 基线）

基线取自 [HIL-ca1-ca2.md](HIL-ca1-ca2.md) §3（`integ/ca1-ca2` 终轮，合入 `8f6cd86`），均为 ESP-IDF v6.1 干净独立 `SDKCONFIG` 构建（空 `RTK_MQTT_CA_PEM`），应用分区容量 `1,966,080 B`（`0x1e0000`）。

| 指标 | CA1+CA2 基线 | CA3 当前构建 | 增量 | 余量 / 备注 |
| --- | ---: | ---: | ---: | --- |
| DEV `rtk_main.bin` | 1,716,560 B | 1,722,784 B | **+6,224 B** | 余 243,296 B（12.37%） |
| production `rtk_main.bin` | 1,667,296 B | 1,673,456 B | **+6,160 B** | 余 292,624 B（14.88%） |
| Flash Code (`.text`) | — | 1,226,120 B | — | `builds/ca3-logs/idf-size.txt` |
| Flash Data (`.rodata` 等) | — | 326,032 B | — | `builds/ca3-logs/idf-size.txt` |
| 静态 DRAM | 100,953 B | 101,137 B | **+184 B** | 占 81.18%，余 23,443 B |
| IRAM | 115,399 B | 115,399 B | **+0 B** | 占 88.04%，余 15,673 B |
| 运行期堆 / 栈（`kNet` / `ca_mqtt`） | G3 `largest=31,744 B` | `NOT_RUN` | — | 见 §4 实机 HIL 待补项 |

**当前固件产物 SHA-256（位于 `RTK_main/builds/`，未入库）**：
- DEV `builds/ca3-idf/rtk_main.bin`：`1906afcf649802f79f63f70a826e866bf5e0b5e462972890a77734550a589d3b`
- production `builds/ca3-production/rtk_main.bin`：`a46b6d8228e2800bc79fd4ac0a9de0e40bac2a2ce1920b5130165cb0ebcb97f7`

---

## 3. 主机、构建与工具验证结果

### 3.1 `RTK_main/` 门禁与规范校验

命令基线：`bash tools/ci/run_gates.sh --prefix ca3 --base c5b9114`（初轮 46/47 PASS，仅 `G5b-tidy` 检出 11 条新增告警；修复 `CaStore.cpp`、`MqttClient.hpp/.cpp`、`MqttProto.cpp` 后完成全项复验）。

| 检查项 | 命令 / 范围 | 结果 | 证据与说明 |
| --- | --- | :---: | --- |
| 协议 Schema 与 CA3 向量 | `uv run --offline --with jsonschema --with referencing python3 -I RTK_main/tools/mqtt_spec_check/check_spec.py` | **PASS** | 4 Draft-07 Schema、37 操作向量、18 消息向量、10 CA3 扩展向量全通过 |
| `G1-frozen` | `sha256sum -c --quiet docs/frozen.sha256` | **PASS** | 冻结文件零改动 |
| `G2` / `G2b` 主机 + ASan/UBSan | 14 套主机目录 + `gnss-all`（共 30 项）+ `G2-webui-certs` | **PASS** | 全 31 项 PASS；复验 `cellular` 6/6 + ASan 6/6、`main_host_check` 253/253 + ASan 253/253 |
| `G5-format` | 全库非第三方 C/C++ `clang-format --style=file --dry-run --Werror` | **PASS** | 0 格式错误 |
| `G6-doc_check` | `python3 -I tools/doc_check/doc_check.py --base c5b9114` | **PASS** | 改动函数 68 个，不合格 0 个 |
| `G3` / `G3b` 9 档 ESP-IDF 6.1 构建 | `idf`（+ `sdkconfig-fresh`）、`trace-off`、`wifi-off`、`ota-off`、`production`、`console-none`、`none-wifi`、`rtk_pure`（`esp32` / `esp32c3`） | **PASS** | 9 档全部 0 warning（修复 tidy 后 7 档主固件全部增量复编 0 warning） |
| `G5b-tidy` 增量对比 | `tools/tidy_check/tidy_check.py`（196 个翻译单元） | **PASS（0 新增）** | 由 784 条降至 **773 条**（与 CA1+CA2 基线完全持平）；`CaStore.cpp`/`CaMetadata.cpp`/`CaMqtt.cpp`/`CaVerify.cpp` 全部 0 告警 |
| `G7b-runtime` | `python3 -I tools/g7b_check/g7b_check.py --build builds/ca3-idf` | **PASS** | 放行 `CaStore.cpp` 堆白名单、0 `__cxa_guard`、ELF 异常/RTTI 6/6 白名单 |
| `G7c-no-cli-deps` | `python3 -I tools/ci/check_no_cli_deps.py --build builds/ca3-none-wifi` | **PASS** | `none-wifi` 无 CLI/REPL 依赖 |

### 3.2 `server/fence-test/` 联调工具与 TLS 1.2 演练

| 检查项 | 命令 | 结果 | 证据与说明 |
| --- | --- | :---: | --- |
| TypeScript 类型与构建 | `npm run typecheck && npm run build` | **PASS** | server `tsc` + web `vite` 0 错误 |
| Vitest 单元/集成/一致性 | `npx vitest run` | **PASS** | **43/43 suites、246/246 tests PASS**（含 28 项新增 CA3 协议/模拟/集成/一致性用例） |
| Playwright E2E（Chrome） | `npm run test:e2e` | **PASS** | **16/16 PASS**（含新增 CA3 面板查询/预检/上传/删除 E2E） |
| HIL 证书样本包生成 | `RTK_main/builds/ca3-hil-certs/`（已 git 忽略） | **PASS** | 生成 12 个样本 PEM（含 4 证链、过渡双根链、错链、过期/未生效、叶子、坏 PEM、超长 4,632 B、好/错 SAN Broker 证）与 `MANIFEST.json` |
| `conformance ca3` / `device` TLS 1.2 演练 | 本地 `mqtts://` TLS 1.2 Broker + CA3 模拟器 | **PASS** | **10/10 PASS**（get、4 页 http 上传、负向 65/66、MQTT 提交与 `tls` 回滚 + 自动对账、reset/32、5 项 conformance 用例、错 CA 拒连） |

---

## 4. 硬件实机验证（HIL）— `NOT_RUN`（待到公司执行）

以下 P2 + EC600U 实机验收项（对应 [CA3 任务卡](../tasks/CA3-mqtt-ca-rotation.md) §5 与 [CA3 平台确认清单](../handoff/sw-2026-12-08/CA3-platform-checklist.md)）当前均为 **`NOT_RUN`**，待次日台架通电后逐项执行并补录实测日志至 `docs/reports/HIL-ca3.md`：

| 编号 | 实机验证项 | 状态 | 验收要点 / 工具命令 |
| --- | --- | :---: | --- |
| `H1` | BT 模式 & Wi-Fi 配置模式 CA3 一致性（只读 + `http` 槽） | `NOT_RUN` | `conformance device --broker mqtts://... --write --only '^D-CAPS$|^CA-|^W-CA-'` |
| `H2` | BT 模式 & Wi-Fi 配置模式 MQTT 成功轮换（过渡链 / 新 CA） | `NOT_RUN` | `conformance ca3 set --target mqtt --pem ca-vps-overlap.pem --wait-event 75`；记录 `resp(staged=true)`、`online`、`dev.ca(applied=true)`、重启后 `cfg.ca.get` 与试连耗时 |
| `H3` | MQTT 错链回滚（`ca-wrong-chain.pem`） | `NOT_RUN` | 确认 `dev.ca(applied=false, reason="tls")`、旧 CA 恢复上线及恢复耗时 |
| `H4` | 受候选信任但 SAN 错误的服务端证书（`server-bad-san.pem`） | `NOT_RUN` | 在隔离测试端点验证 EC600U 主机名校验触发回滚 |
| `H5` | 60 s 试连超时回滚 & 旧 UFS 文件缺失恢复 | `NOT_RUN` | 断开/阻断试连触发 `timeout` 回滚；手动删旧 UFS 文件验证从 `ca/mqtt` 重传恢复 |
| `H6` | 末页应答发布故障、暂存后掉电与正式写入后掉电 | `NOT_RUN` | 核对掉电边界：写正式槽前掉电保留旧 CA 并清 `mqtt_new`；写正式槽后掉电切新 CA；重启后 `cfg.ca.get` 对账 |
| `H7` | 并发 NTRIP / 围栏回归 & 删除 MQTT CA 后本地恢复 | `NOT_RUN` | 轮换后验证 NTRIP 出流与围栏读写无退化；`cfg.ca.reset(mqtt)` 后经 Web `/ca` 或蓝牙 `0x34` 恢复并重连 |
| `H8` | 实机资源指标（栈余量 / 堆低水位 / `largest`） | `NOT_RUN` | 记录 `kNet`、`ca_mqtt` 栈 HWM 与内部堆 `min`/`largest`，对照 CA1/CA2 基线单列既有 G3 `31,744 B` 与 CA3 增量 |

---

## 5. 偏离、未决事项与授权边界

- **与契约偏离**：无。`MqttProto.cpp:314` 零拷贝转换 `std::span<char>` → `std::span<const uint8_t>` 使用具名 `NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)` 并附注释，避免引入 768 B 栈缓冲。
- **未决外部确认**：[CA3 平台确认清单](../handoff/sw-2026-12-08/CA3-platform-checklist.md) 中 10 项平台/Broker/联调签字项尚未勾选；NTRIP over TLS（待测试 caster 开放 TLS 端口）、4G HTTPS 客户端及 TLS 1.2 密码套件固化文档属独立后续范围。
- **授权边界**：本次未执行硬件烧录、串口操作、联网下载、`git commit` 或 `git push`（均 `NOT_RUN`）；所有变更保留在当前工作树待实机 HIL 后统一评审提交。
