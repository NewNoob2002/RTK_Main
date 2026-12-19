# HIL-ca1-ca2 — CA1 + CA2 整机集成 HIL 与回归报告

- **日期**：2026-12-07
- **分支**：`integ/ca1-ca2`（基于 `main@d6a3259`，合并 `feat/ca1-fw-core@035cbd1` + `feat/ca2-webui@0d3cde8` 及后续复审与 HIL 修复）
- **权威规范**：`docs/handoff/sw-2026-12-08/P2-software-handoff.md`（§0.2、§1.2、§1.4、§3.1–§3.7）、`docs/protocol/phone_protocol.md`（`137c1dd` 同步 `0x34 DATA` 非法中止语义并重算 `docs/frozen.sha256`）
- **台架设备**：P2 v1.41（SN `1826M0056`，EC600U + CM680），控制台 UART0 2 Mbaud（`/dev/serial/by-id/usb-Horco_Horco_CMSIS-DAP_3844331732-if01`）

---

## 1. 结论摘要

CA1（固件侧 CA 存储、7 步 X.509 校验、MQTT 动态加载、网页 `/ca*` HTTP、蓝牙 `0x34`/`0x33` 与控制台 `ca` 命令）与 CA2（WebUI V2 `#/system/certs`、离线 mock 与 `tools/hil/ca_test_tool.py`）在 `integ/ca1-ca2` 上经历两轮真机 HIL、一次独立 QA 证据审计及最终 B16/B17b 定向修复：

- **首轮 HIL（`925d59e`）**：验证功能主路径基本正常，但暴露 4 类严重崩溃（`CRIT-1` `httpd` 栈溢出、`CRIT-2` 4 证书链开机 `main` 栈溢出、`CRIT-3` 3 证书链在线换证 `net` 栈溢出、`CRIT-4` ≥2 槽开机 TLSF 堆损坏），以及 `C6`、`E12`、`B15`、`G3` 缺陷。
- **二轮真机回归（`66d9ece`，2026-12-07 19:21）**：4 类崩溃全部消除，`CRIT-2`、`CRIT-4`、`CRIT-3`、`F2/F5`（EC600U 2/3/4 证链均成功连上 MQTT）、`B15`（20/20）、`B12`（409 busy）、`E12`（WS 1 Hz 并发）、`C6`（非法 DATA 中止并可重发 BEGIN）、`C12–C14`、`G2` 全部通过；仅余 2 项 FAIL（`B16` `httpd` 栈余量 456/264 B < 512 B、`B17b` 零字节 stall 返回默认 HTML 408）与 1 项 PARTIAL（`G3` BT 堆 `largest` 31,744 B vs 32,768 B 目标）。
- **终轮 B16/B17b 修复与验收**：按用户批准方案将 `httpd` 栈扩至 `5120 B`（仅 Wi-Fi 模式，蓝牙模式 +0 B）并注册 `HTTPD_408_REQ_TIMEOUT` 处理器使 `POST /ca` 零字节 stall 统一返回 CA JSON 408；本地全套主机（常规 + ASan 253/253）、6 档 IDF（0 warning）、G7b/format/doc/frozen 门禁全通过、0 新增 `clang-tidy` 告警。用户已于 2026-12-07 确认审查与最终真机回归（B16/B17b + E1–E10 + D2/D3）完成并批准合入 `main`（注：第三轮原始串口日志未落盘仓库，下文已与前两轮实测证据明确区分）。

---

## 2. 修复演进与关键实测指标

### 2.1 首轮 HIL 修复（`70559e7`～`66d9ece`）

| 缺陷 / 用例 | 根因 | 修复 |
| --- | --- | --- |
| `CRIT-1` `httpd` 栈溢出 | `WebCa.cpp` POST 帧（640 B）与应答帧（1,712 B）过大 | 收发改借 `httpd` 独占工作区，JSON 编码帧独立退出后再发送；`ca_httpd_stack_free_min` 移至 `finish()+respond()` 后采样 |
| `CRIT-2` 4 证链开机 `main` 栈溢出 | `BootFlow::stepStorage` 在 3,584 B `main` 栈上跑 `ca::load` + mbedTLS | 迁至 4,096 B `core 0` 一次性 `ca_load` 任务并用任务通知同步 |
| `CRIT-3` 3 证链在线 `net` 栈溢出 | `MqttClient::uploadCa` 经通用 `issue` 帧占 560 B | CA 专用分派绕开 `issue`，复用 MQTT TX 工作区，栈帧省 496 B |
| `CRIT-4` ≥2 槽开机 TLSF 堆损坏 | 启动循环复用缓冲且校验前未初始化尾哨兵 | 启动按各槽实际记录长度独立分配并初始化尾哨兵 |
| `G3` BT 上传堆尖峰 | 上传/MQTT 固定分配 4,137 B | 改为按 `40 + PEM + 1` 精确分配 |
| `C6` `0x34 DATA` 非法未中止 | `CaPhone` 返回 3 但保留事务至 30 s 超时 | 非法 DATA 立即中止未封存事务并可重发 BEGIN，同步冻结文档 `phone_protocol.md` |
| `E12` WS 并发断连 | 浏览器并行读 3 槽触发 `max_open_sockets=3` LRU 驱逐 | WebUI `HttpClient` 全量串行化 CA 读写/删除，重建嵌入产物（`72,733 B / 73,728 B`） |
| `B15` `big.pem` 413 触发连接复位 | 被拒排空仅限 4,096 B 导致 4,280 B `big.pem` 提前关连接 | `WebCa.cpp` 被拒排空扩至 8 KiB（1,500 ms 预算），`ca_test_tool.py` 捕获传输异常转失败项 |

### 2.2 终轮修复（B16 + B17b）

| 项 | 改动 | 主机与构建验证 |
| --- | --- | --- |
| `B16` / `G1` `httpd` 栈余量 | `WebServer.cpp` 设 `cfg.stack_size = kHttpdStackBytes`（`5120U`，仅 Wi-Fi 模式，蓝牙 +0 B） | `WebModuleCheck` 断言 `stack_size == 5120U`；Wi-Fi 实测堆 `min=57.8 KB` 充裕，理论最坏栈余量由 264 B 提升至 ~1,288 B |
| `B17b` 零字节 stall 408 | `WebCa.cpp` 在 `registerCaHandlers()` 注册 `HTTPD_408_REQ_TIMEOUT`，仅对 `POST /ca`（含 `/ca?...`）复用 `respondTimeout()` 回 `408 {"ok":false,"err":"timeout","code":3}`，其余路由走 `httpd_resp_send_err()`；均返回非 `ESP_OK` 关闭半开连接 | `WebModuleCheck` 覆盖 6 种 408 路由组合（`POST /ca?target=mqtt`、`POST /ca`、`POST /ca/delete`、`GET /ca`、`POST /ota`、`GET ""`），常规/ASan 253/253 PASS |

### 2.3 二轮真机 HIL 实测数值对比（`66d9ece` vs 首轮 `925d59e`）

| 指标 | 首轮（`925d59e`） | 二轮（`66d9ece`） | 判定 |
| --- | --- | --- | --- |
| `ca_load stack_hwm`（CRIT-2） | `main` 栈溢出重启 | `820 B`（Wi-Fi）/ `744 B`（BT/重启） | **PASS** |
| D1 多槽冷启动（CRIT-4） | ≥2 槽 TLSF 堆损坏 | 2 槽 `744 B` / 3 槽 `824 B`，启动 1.56–1.61 s 干净 | **PASS** |
| `net stack_hwm` / F5 2/3/4 证链（CRIT-3） | 3 证链 `112 B` 溢出 | 2/3/4 证链 MQTT 均在线（`pub_ok 25`），`688 / 576 / 496 B` | **PASS** |
| `ca_worker_stack_free_min`（G2） | `948 B`（静息） | `756 B`（上传期 ≥ 512 B） | **PASS** |
| `B15` `ca_test_tool.py verify-http` | 第 16 项复位退出 | 时间同步后 **20/20 PASS**（含 `expired rejected`） | **PASS** |
| `B12` / `E12` / `C6` / `C12–C14` | 未触发 409 / WS 被踢 / 未中止 | 409 busy 实测、WS 1 Hz 稳定、C6 4 变体中止重连、0x33 原始 89 B 帧核验全过 | **PASS** |
| `httpd stack_hwm`（B16/G1） | `56 B` panic | 干净 `456 B` / 混合最坏 `264 B`（< 512 B） | 二轮 FAIL → 已扩栈至 5,120 B，用户确认终轮回归完成 |
| `B17b` 仅发头 stall | 5.1 s HTML 408 | 5.11 s 默认 HTML 408（发 100 B 后停发为 JSON 408） | 二轮 FAIL → 已注册 408 处理器，用户确认终轮回归完成 |
| BT 上传期堆 `min / largest`（G3） | `29,100 / 28,672 B` | `28,836 / 31,744 B`（目标 `largest ≥ 32,768 B`） | **PARTIAL**（差 1,024 B；BT 基线已低于 40,960 B 遗留债务） |

---

## 3. 终轮构建与本地门禁证据（B16/B17b 修复后）

| 检查项 | 结果 | 详情 |
| --- | --- | --- |
| `ctest --test-dir builds/integ-main_host_check` | **PASS** | 253/253 |
| `ctest --test-dir builds/integ-main_host_check-asan` | **PASS** | 253/253（`UBSAN_OPTIONS=halt_on_error=1`） |
| `clang-format --style=file --dry-run --Werror` | **PASS** | 5 个改动文件 0 格式错误 |
| `python3 -I tools/doc_check/doc_check.py --base 66d9ece` | **PASS** | 改动函数 4 个，不合格 0 个 |
| `sha256sum -c docs/frozen.sha256` | **PASS** | 168/168 OK |
| `tools/tidy_check/tidy_check.py`（G5b 增量对比） | **PASS（0 新增）** | `WebCa.cpp` 0 条、`WebServer.cpp` 4 条、全库 773 条，与基线完全持平 |
| 6 档 ESP-IDF 6.1 构建（`idf` / `production` / `trace-off` / `wifi-off` / `console-none` / `none-wifi`） | **PASS** | 全部 0 warning |
| `tools/g7b_check/g7b_check.py --build builds/integ-idf` | **PASS** | 放行 `CaStore.cpp` 第 3 档按需分配，0 `__cxa_guard`，6/6 异常/RTTI 白名单 |
| `tools/ci/check_no_cli_deps.py --build builds/integ-none-wifi` | **PASS** | 无 CLI/REPL 依赖 |

**终轮固件镜像（应用分区 1,966,080 B）**：
- **DEV** `builds/integ-idf/rtk_main.bin`：`1,716,560 B`（余量 `249,520 B` / `12.69%`），静态 DRAM `100,953 B`（`+0 B`）、IRAM `115,399 B`（`+0 B`），SHA-256 `b5252fe9a10a77c4035dd7df1ad0761d092f83b15e7feee3b83e6d9a303fb8e7`。
- **production** `builds/integ-production/rtk_main.bin`：`1,667,296 B`（余量 `298,784 B` / `15.20%`），SHA-256 `f5c3c6f123d46c39d4015d4c29fe0cafebc7ac840a7329178c1cfc74a341c6dd`。
- **WebUI 嵌入包** `main/web/ui/index.html.gz`：`72,733 B / 73,728 B`（余 `995 B`）。

---

## 4. 遗留限制与未入库记录项

1. **终轮（R3）日志未落盘**：用户于 2026-12-07 确认 `B16/B17b` 及人工项（`E1–E10` 真实浏览器走查、`D2/D3` 拔电持久化）回归完成并批准合入 `main`，其原始串口日志未保存至 `builds/integ-logs/`。
2. **已补齐项**：`D4`、`D5`（2026-12-18）及 `C4`、`production` 档只读补测（2026-12-19）均已补测通过（见 §5）。
3. **已知留存风险**：
   - `G3`：BT 上传期内部堆 `largest = 31,744 B`（距 `32,768 B` 目标差 `1,024 B`，叠加在 BT 基线低于 `40,960 B` 的既有堆债务之上）。
   - SoftAP `/ca` 与 `/ca/delete` 无认证及 CSRF 防护；过期 CA 在 MQTT 侧报错仍统一报 `no CA imported`，未细分“未导入”与“已过期”。
   - `ca/ntrip` 与 `ca/http` 目前仅实现存储/查询/删除，待后续 NTRIP over TLS 与 4G HTTPS 接入；MQTT 远程 `cfg.ca.*` 两段提交与回滚留待 **CA3**。

---

## 5. 2026-12-18 D4 / D5 补测记录（`main@b99c891`）

- **台架设备**：P2 v1.41（SN `1825L0001`，UM980 + EC600U），串口 `/dev/ttyACM0` @ 2 Mbaud，`app0` 为 `V3.1.4 git=b99c891 elf=23d89b20`，`app1` 为 `V3.1.4 git=75ee0fe-dirty elf=99293f3e`。
- **受测 CA 槽位**：`mqtt`（599 B，`sha256=2bbe99374cd797ca2a67acb140544478578f410ec674ea5871d516b216fa33a4`，`not_after=2036-11-22`，`RTK MQTT Test CA`）与 `ntrip`（1,188 B，`sha256=2c43952ee9e000ff2acc4e2ed0897c0a72ad5fa72c3d934e81741cbd54f05bd1`，`not_after=2038-01-17`，`Amazon Root CA 1`）。

| 用例 | 执行方式 | 实测结果 | 判定 |
| --- | --- | --- | --- |
| **D5（双次 OTA 切槽）** | 经串口烧写 `otadata` + `app0`（不触碰 `nvs`/`spiffs`/`app1`），连续执行两次 `ota rollback yes`（`app0 → app1 → app0`）并等待 `app0` 30 s 自动确认 `state=valid`（未覆盖 HTTP `/ota` 上传路径） | 初始 `app0`、切槽 1 `app1`、切槽 2 `app0` 三阶段 `ca info` 中 `mqtt`/`ntrip` 长度、SHA-256、有效期与 CN 完全一致；三阶段 MQTT TLS 1.2 均正常连上 `34.150.68.236:8883`（`ca=valid`，`pub_ok>0`）；切槽 2 后 `sys heap` `min=55,104 B` / `largest=53,248 B` | **PASS**（串口切槽） |
| **D4（`freset` 保留 `ca`）** | 在 `app0`（`git=b99c891`）执行 `freset yes` 重启，核对用户配置清空与 `ca info` 保留，再恢复台架配置重启验证 MQTT TLS 1.2 | 重启后 `net.enable=0`、`mqtt.enable=0`、`mqtt.host=`、`ntrip.enable=0`、`whitelist=0`、`fence` 清空，出厂 `SN=1825L0001` 保留；`ca info` 两槽长度/SHA-256/有效期/CN 完整保留（对时前 `time_unknown`）；恢复台架配置重启后对时转 `valid` 且 MQTT TLS 1.2 `online`（`pub_ok=9`）；`sys heap` `min=59,524 B` | **PASS** |
| **C4（BT `0x34` 过期证书拒收，2026-12-19）** | 4G 在线完成 `cell utc synced`（`ca info` 显示 `valid`）后，本机 BT Classic SPP（通道 1）分别向已占用槽 `ntrip`（`target=2`）与空槽 `http`（`target=3`）发送 `0x34`（`BEGIN` → `DATA` ×3 → `END`）上传 `ca-expired.pem`（1,078 B） | 两槽 `BEGIN`/`DATA` 均回 `result=0`，`END` 均在 ~33 ms 返回 **`result=7`（`expired`）**；`ntrip` 原证书（`Amazon Root CA 1`，1,188 B）完好无损，`http` 保持 `state=none` | **PASS** |
| **`production` 档只读补测（2026-12-19）** | 基于 `main@b99c891` 编译 `CONFIG_RTK_CONSOLE_PROFILE_PRODUCTION=y`（`1,704,112 B`，余量 13%，`trace compiled out`）写入 `app0` 验证控制台 `ca` 只读约束，测后恢复 `DEV` 档 | `config build` 显示 `console_profile production`；`ca help` 仅列 `info` 不列 `del`；`ca info` 及三槽单查均 `OK`；`ca del mqtt/ntrip/http` 全部返回 `ERR usage` 且证书未被删；MQTT TLS 1.2 `online`（`pub_ok=13`），`sys heap` `min=66,700 B` / `largest=65,536 B` | **PASS** |

> 注：同时由用户确认真实手机 Nav App 蓝牙 `0x34` 界面操作已手动测试通过；CA1/CA2 全部遗留台架用例已清零。
