# 任务卡 CA1 — 固件侧 CA 证书存储、校验、MQTT 动态加载、网页 HTTP 与蓝牙 0x34

- **日期**：2026-12-07
- **执行代理**：`omp-gpt`（`omp / magpie/codex/gpt-6.2-sol`）
- **分支 / 工作树**：`feat/ca1-fw-core`
- **权威规范**：`docs/handoff/sw-2026-12-08/P2-software-handoff.md`（§0.2、§1.2、§1.4、§3.1–§3.7）
- **工程规则**：严格遵守 `RTK_main/AGENTS.md`、`tools/ci/run_gates.sh` 门禁、`docs/frozen.sha256`（冻结文件一字节不改）。
- **边界分工**：本卡只改固件 C/C++/CMake/Kconfig 与主机 C++ 测试，**禁止修改** `main/web/app/**`、`main/web/ui/**`、`tools/web_mock/**`（由并行任务卡 `CA2-webui.md` 独占）。MQTT 远程 `cfg.ca.*` 两段提交留在后续 `CA3`。

## 1. 目标与范围

### 1.1 Kconfig 与构建（§0.2、§3.7）
- `main/Kconfig.projbuild`：`CONFIG_RTK_MQTT_CA_PEM` 默认值改为空字符串 `""`；更新 help 说明空值时不嵌入任何内置 CA，运行期从 `ca/mqtt` 读取。
- `main/CMakeLists.txt`：
  - 当 `CONFIG_RTK_MQTT_CA_PEM` 为空时，不嵌入 `_binary_rtk_mqtt_ca_start`，定义 `RTK_MQTT_CA_EMBEDDED=0`（非空时保持校验 1–4096 B、生成 `RTK_MQTT_CA_ID`/`RTK_MQTT_CA_SIZE` 并定义 `RTK_MQTT_CA_EMBEDDED=1`，供调试/回退构建使用）。
  - `PRIV_REQUIRES` 补齐 `mbedtls`（`sdkconfig.defaults` 已默认开启 `CONFIG_MBEDTLS_PEM_PARSE_C`、`CONFIG_MBEDTLS_X509_CRT_PARSE_C`、`CONFIG_MBEDTLS_SHA256_C`，**不得改动冻结的 `sdkconfig.defaults`**）。

### 1.2 CA 存储与校验核心（`main/modules/ca/`）
- 新建 `main/modules/ca/`（如 `CaTypes.hpp`、`CaVerify.hpp/.cpp`、`CaStore.hpp/.cpp`、`CaModule.hpp/.cpp`、`CaCmds.cpp`，命名空间 `app::ca`）：
- **存储位置（§3.2）**：`NVS_STORE_CFG_PARTITION`（`"spiffs"`）的独立命名空间 `"ca"`，键名 `"mqtt"`、`"ntrip"`、`"http"`（预留 `"mqtt_new"` 常量供 CA3）。`nvs_store_erase_user()` 已不擦除 `"ca"`，符合恢复出厂保留 CA 原则，**不得修改冻结的 `components/nvs_store/include/NvsStore.h`**。
- **原子 Blob 格式（§3.2）**：
  - `ver u8`（=1）+ `rsv u8`（=0）+ `size u16 LE`（1–4096）+ `sha256[32]` + `not_after u32 LE`（Unix 秒，UTC，第一张证书到期日）+ `pem[size]`；整条 ≤ 4,136 B。
  - 若需保留 `not_before` 与 `cn`（≤64 B），可在启动/加载或更新时由校验层解析缓存到运行态摘要，或在 `CaMeta` 中常驻（三目标摘要合计 ≤ ~400 B 静态内存，极省 DRAM）。
- **7 步校验流水线（§3.3）**：写入 Flash 前严格按序执行，任一步失败返回对应统一结果码（§3.4，0–10），旧证书不变：
  1. `target` 为 `mqtt`(1) / `ntrip`(2) / `http`(3) 之一，否则返回 `9`（`target`）。
  2. 总长 `1..4096` B，否则返回 `2`（`size`）。
  3. 传输完整性：若调用方提供预期 CRC32（蓝牙）或 SHA-256（网页可选 `X-Ca-Sha256` / MQTT），逐字节比对，不符返回 `4`（`digest`）。
  4. PEM 与 X.509 解析：
     - 仅允许 `-----BEGIN CERTIFICATE-----` ... `-----END CERTIFICATE-----` 块（拒绝杂散文本或非证书 PEM 块，如 PRIVATE KEY）；至少 1 张、至多 4 张。
     - ESP-IDF 构建用 `mbedtls_x509_crt_parse` 逐张解析（释放后无泄漏）；主机测试可链接系统 `OpenSSL::Crypto` 或 `mbedtls`（按 `tools/main_host_check/CMakeLists.txt` 探测 `find_package(OpenSSL)`）以在主机单测中验证真实 OpenSSL 生成的 5 类证书。解析失败返回 `5`（`not_pem`）。
  5. CA 属性：逐张检查 `basicConstraints` 必须存在且 `CA:TRUE`，任意一张非 CA（如叶子证书）返回 `6`（`not_ca`）。
  6. 有效期检查：结合现有 `TimeBase`（`appContext().fence` 或共享时钟快照）判断当前设备时间是否已知（`source != TimeSource::kUptime`）：
     - 时间已知时，检查每张证书 `notBefore <= now <= notAfter`，不满足返回 `7`（`expired`）。
     - 时间未知时允许写入，运行态查询返回 `ca_state = 3`（`time_unknown`）；取得可靠时间后查询动态重判为 `1`（`valid`）或 `2`（`expired`）。
  7. 原子写入 `ca/<target>`，更新运行态摘要（`state`、`size`、`sha256`、`not_after` YYYY-MM-DD、`cn` ≤64 B），日志仅打印 SHA-256 前 8 字节（16 位 hex），**严禁打印 PEM 原文**。写入失败返回 `8`（`storage`）。
- **单一上传会话管理**：
  - 同一时刻仅允许 1 个活动上传会话（HTTP 与 BT 互斥）；并发请求返回 `1`（`busy`）。
  - 4,096 B 暂存缓冲与写入缓冲不得造成蓝牙模式常驻堆回归，请评估静态/复用策略（例如复用单一 4,136 B 共享暂存缓冲，并在报告中给出精确 DRAM/堆差值，确保 `NetBlock + FenceModule` `static_assert` 及全内存门禁通过）。
  - 蓝牙会话 30 s 无 DATA 或蓝牙断开自动作废并释放会话，已存证书不变。
- **控制台命令**（DEV / PRODUCTION 诊断）：新增 `ca` 命令组（至少 `ca info [mqtt|ntrip|http]`；DEV 档支持 `ca del <target>`），走 `cli::outPrintf` / `cli::fail`。

### 1.3 `MqttClient` 与 `NetModule` 动态加载（§0.2、§3.2、§3.7）
- `NetModule` 启动及 `ca/mqtt` 变更/删除时，从 `CaStore` 读取 MQTT CA（若 `ca/mqtt` 不存在且编译期 `RTK_MQTT_CA_EMBEDDED=1` 可作回退；默认空构建无回退）。
- 动态构造 EC600U UFS 文件名 `UFS:n3a_<sha256前16位小写hex>.pem`（定长 `std::array<char, 32>` 缓冲），传给 `MqttClient::bindCa(...)`。
- 若 `mqtt.tls == true` 且无有效 CA（未导入）：`MqttClient::start` 不发起 TLS 拨号，记录专门本地错误码（如 `kNoCa`，`errorText` 显示 `"no CA imported"`），`mqtt status` 可清晰展示未导入 CA。
- 更新或删除 `ca/mqtt` 后触发 `NetModule` 重新绑定 CA 并调用 `MqttClient::reconnect()`；旧 UFS 证书可通过新哈希文件名区分，无需破坏现有 `kCaList → kCaDelete → kCaUpload` 流程。

### 1.4 网页 HTTP 接口（§3.4、§3.5）
- 在 `main/modules/web/` 新增 `WebCa.cpp`（或扩展 `WebServer.cpp`），在 Wi-Fi 配置模式下注册 3 条 URI（同步调大 `WebServer.cpp` 中 `kBaseUriHandlers`！）：
  - `GET /ca/info?target=<mqtt|ntrip|http>`：
    - 未导入返回 `200` `{"ok":true,"target":"mqtt","state":"none"}`；
    - 已导入返回 `200` `{"ok":true,"target":"mqtt","state":"valid|expired|time_unknown","size":...,"sha256":"<64 hex>","not_after":"YYYY-MM-DD","cn":"..."}`；
    - `target` 非法返回 `400` `{"ok":false,"err":"target","code":9}`。
  - `POST /ca?target=<mqtt|ntrip|http>`：
    - 读取原始 PEM 请求体（支持可选 `X-Ca-Sha256` 64 位 hex 头）；超 4096 B 或 0 B 立即拒并返回 `413` `{"ok":false,"err":"size","code":2}`。
    - 按 §3.3 校验并写入；成功返回 `200` 含与 `/ca/info` 一致的证书元数据 JSON；失败严格按 §3.4 返回 HTTP 状态码（`409 busy/1`、`413 size/2`、`400 digest/4`、`400 not_pem/5`、`400 not_ca/6`、`400 expired/7`、`500 storage/8`、`400 target/9`）和 `{"ok":false,"err":"...","code":N}`。
  - `POST /ca/delete?target=<mqtt|ntrip|http>`：
    - 已导入则删除并返回 `200` `{"ok":true,"target":"..."}`；未导入返回 `404` `{"ok":false,"err":"not_found","code":10}`；非法 target 返回 `400` `{"ok":false,"err":"target","code":9}`。
- 线程契约：遵循 `WebOta.cpp` / `WebModule` 模式，不直接从 httpd 线程无保护地写共享状态（使用锁/执行器投递或互斥保护 CA 存储操作）。

### 1.5 蓝牙 `0x34` 分包上传与 `0x33` 真实状态（§1.2、§1.4）
- `BtLinkModule.cpp`：
  - `thingsboardCaState(context)` 改为读取 `ca/mqtt` 真实状态（0 未导入 / 1 有效 / 2 过期或无效 / 3 时间未知；0x33 `ca_custom=1` 在 `ca_state` 为 1 或 3 时允许，或按 §1.4 规则：已导入有效 CA 时为 1）。
- `components/link_core/private_include/PhoneCompatService.hpp` + `components/link_core/services/PhoneCompatService.cpp` + `BtLinkModule.cpp`：
  - 注册消息号 `0x34`（**不修改**任何 `components/link_core/include/**` 冻结头），实现 §1.4 全部 5 条子命令（小端编码）：
    - `0x00 INFO`（查询）：请求 `0x00` + `target u8`；应答 `result u8` +（成功时）`ca_state u8` + `size u16` + `sha256[32]` + `not_after`（`year u16`、`month u8`、`day u8`）+ `cn_len u8` + `cn[cn_len]`（≤64 B UTF-8）。目标未导入时 `result=0` 且 `ca_state=0`（或与 §3.4 一致：请明确文档化并确保 `INFO` 查询未导入返回 `result=0, ca_state=0, size=0, sha256=0, not_after=0, cn_len=0` 还是 `result=10` — **约定**：按 §1.4 表 `ca_state=0` 表示未导入，因此 `INFO` 对合法 target 未导入时返回 `result=0, ca_state=0` 与后续零填充、`cn_len=0`；`DELETE` 对未导入目标返回 `result=10`；非法 `target` 均返回 `result=9`）。
    - `0x01 BEGIN`（设置）：`0x01` + `target u8` + `total_len u16`（1–4096）+ `crc32 u32`（IEEE 802.3）→ 应答 `result u8`。
    - `0x02 DATA`（设置）：`0x02` + `offset u16` + `len u16`（1–512）+ `data[len]` → 应答 `result u8`（偏移不连续/无会话/超时/长度错返回 `3`）。
    - `0x03 END`（设置）：`0x03` → 应答 `result u8` +（`result==0` 时）`sha256[32]`。
    - `0x04 DELETE`（设置）：`0x04` + `target u8` → 应答 `result u8`（未导入返回 `10`）。
  - 会话超时 30 s（在 kLink 轮询中检查）与 PHONE 断开回调自动中止未完成会话。

## 2. 约束与门禁

- **严禁修改冻结文件**：`sha256sum -c docs/frozen.sha256` 必须 100% PASS。
- **严禁违反堆规则**：自有 `.obj` 堆符号白名单 `python3 -I tools/g7b_check/g7b_check.py --build builds/ca1-idf` 必须 PASS（不引入任何未授权的 `malloc`/`new`/`std::string`/`std::vector`）。
- **代码格式与注释**：改动文件通过 `clang-format --style=file --dry-run --Werror` 与 `python3 -I tools/doc_check/doc_check.py --base main`，新增代码无新增 `clang-tidy` 告警。
- **构建产物位置**：所有临时构建目录放 `RTK_main/builds/ca1-*`，不得在源码目录建 `build/`。
- **授权边界**：严禁烧录、串口操作、`git commit`/`git push`、联网下载。

## 3. 测试与验收

1. **主机单元测试（常规 + ASan/UBSan）**：
   - 在 `tools/main_host_check` 新增 `ca_check`（及更新 `web_module_check`、`main_*`），覆盖：
     - 使用真实 X.509 测试证书覆盖 §3.7 全部 5 类用例：`ca-valid.pem`（0）、`ca-expired.pem`（7，时间已知时拒、时间未知时存为 `time_unknown` 且时钟就绪后动态变 `expired`）、`leaf.pem`（6）、`big.pem`（2）、`garbage.pem`（5）、以及非证书 PEM（如 PRIVATE KEY → 5）、错误 CRC32/SHA-256（4）、非法 target（9）、重复/并发上传（1）、多证书链（2 张 CA 均合法 → 0；1 CA + 1 leaf → 6；5 张 → 5）。
     - NVS 持久化与重启重载（`ca/mqtt`、`ca/ntrip`、`ca/http` 互不覆盖；`freset` 保留 `ca`）。
     - `MqttClient`：无 CA 时拒绝 TLS 拨号并报 `no CA imported`；导入 CA 后按新 SHA-256 生成 `UFS:n3a_<16hex>.pem` 并重连。
     - Web HTTP：`/ca/info`、`/ca`、`/ca/delete` 全部状态码与 JSON 格式（含 `X-Ca-Sha256` 校验与不匹配拒收）。
     - 蓝牙 `0x34`：完整 `BEGIN → DATA(多片) → END → INFO → DELETE`、偏移不连续(3)、30 s 超时作废、断开作废、并发忙(1)，以及 `0x33` 查询 `ca_state` / `ca_custom` 联动。
2. **IDF 构建**：
   - 默认构建（空 `RTK_MQTT_CA_PEM`）、`trace-off`、`wifi-off`、`production`、`console-none`、`none-wifi` 全部 0 warning。
   - 记录 Flash 增量、静态 DRAM 增量与 `NetBlock`/`FenceModule` 尺寸。
3. **交付报告**：撰写 `RTK_main/docs/reports/CA1-fw-core.md`，按 `AGENTS.md` §3 记录改动清单、内存对比、全部命令执行结果（`PASS/FAIL/NOT_RUN`）及任何设计取舍。
