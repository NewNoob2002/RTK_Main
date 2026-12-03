# JSON1 实施报告（零分配 JSON 解析器）

基线提交：`d28d122`（分支 `feat/json1-parser`，工作区未提交）。硬件在环验收（HIL）未执行，栈水位与 OTA/MQTT 实机行为留待上板验证。

## 改动清单

| 文件 | 改动 |
| --- | --- |
| `components/web_proto/include/web_proto/JsonParser.hpp`（新增） | `JsonType`、`JsonParseStatus`、`JsonOptions`、12 B `JsonToken`、`JsonDoc`（`find`/`findChild`/`decodeString`/`readUInt32`/`readInt32`/`readUInt64`/`readBool`/`isNull`/`isObject`/`isArray`/`raw` 与路径包装 `getString/getUInt32/getInt32/getUInt64/getBool`）、`parseJson`、`isValidUtf8`、`decodeJsonString`、流式 `scanFlatObject`、容错 `scanTopLevelId`。 |
| `components/web_proto/src/JsonParser.cpp`（新增） | 词法器（显式有界栈，无递归）、DOM 构建器、RFC 8259 + RFC 3629 严格校验；全程无堆、无异常、无 RTTI。 |
| `components/web_proto/CMakeLists.txt` | `_web_proto_srcs` 追加 `src/JsonParser.cpp`。 |
| `components/web_proto/src/Request.cpp` | 迁移到 `scanFlatObject`；`web::Request`/`parseRequest` 接口与既有 20 个用例行为不变。 |
| `main/modules/net/MqttProto.cpp`、`MqttProto.hpp`、`MqttClient.cpp` | `Requests::handle` 与 `decodeWarning` 迁移到 `parseJson` + `scanTopLevelId`；`Requests` 增加 32 token 成员与 `scratchTokens()`；新增四参数 `decodeWarning` 重载（三参数版本保留）；`cache` 的 `op` 由字符串改为内部 `Op` 枚举；`MqttClient.cpp` 仅一行改为使用四参数重载。 |
| `test/web_proto/test_web_proto_json.cpp`（新增）、`test/web_proto/CMakeLists.txt` | 45 个 Unity 用例并接入 foreach 列表。 |
| `tools/main_host_check/CMakeLists.txt` | `net_logic_check` 的 include 目录补充 `components/web_proto/include`（`MqttProto.hpp` 现在包含 `web_proto/JsonParser.hpp`，经 `NetMailbox.cpp` 传递）。 |
| `docs/reports/JSON1-zero-alloc-json.md` | 本报告。 |

未改动冻结文件（`AGENTS.md`、`docs/**`（`docs/reports/` 除外）、`Request.hpp`/`Writer.hpp`/`Error.hpp`、`test/host/**`、`reference/**`）。

## 设计要点

- **DOM 解析器**：每个"值"一个 12 B token（`start/end/keyStart/next/size` 均为 u16 + `type` + `flags`），成员键位置记在值 token 上，`next` 指向子树之后，子树 O(1) 跳过；输入上限 65 535 B（`kMaxJsonInputBytes`），深度由显式位栈控制，`kMaxJsonDepth = 16`，默认 `maxDepth = 8`。
- **严格性**：拒绝非法 UTF-8（过长、代理项、> U+10FFFF、截断）、BOM、裸控制字符、尾随非空白；转义仅 `\" \\ \/ \b \f \n \r \t \uXXXX`，孤立代理项拒绝；`allowUnicodeEscape=false` 时遇 `\u` 即语法错误；重复键在所有层级拒绝，包含转义等价键（`"id"` 与 `"id"`）。
- **严格整数读取**：只接受十进制整数字面量，拒绝引号、小数、指数、溢出；`readUInt64` 配合 `max = 2^53-1` 覆盖 S0 的 `utc_ms`。
- **Request 不使用 DOM**：稠密 1 KiB 帧约 172 个成员，DOM 需要约 2 KB 栈，不适合 `kLink`（3584/4096 B）。因此新增流式 `scanFlatObject`：词法与重复键校验后逐成员回调，保持原有"遇到 id 越界立即 kBadValue"的先后顺序；成员键偏移暂存沿用约 344 B 的 `uint16_t` 数组（与旧版 `nameStart_` 同量级）。
- **MQTT**：`handle` 先用 `scanTopLevelId` 容错预提取顶层唯一合法 u32 `id`（损坏点之前的成员才可信，第二个 `id` 键即判重复，嵌套 `id` 与字符串里的 `"id":` 文本不会被误认），再用严格 `parseJson` 校验整包；严格解析失败的报文，只要 id 可靠就回 code 1，否则丢弃。
- **字符串比较**：全部使用指针 + 长度的 `slice`，不使用 `string_view::substr/compare`（避免 G7b 禁止的 throw 符号）。

## 与任务卡/旧行为的差异（须评审确认）

1. **IDF 路径**：`~/esp/esp-idf-v6.1` 不存在，使用 `~/esp/esp-idf`（tag v6.1）；`IDF_PYTHON_ENV_PATH=~/.espressif/python_env/idf6.1_py3.13_env`。
2. **常量名**：冻结的 `Writer.hpp:15` 已定义 `web::kMaxJsonBytes = 1024`，故解析器输入上限命名为 `kMaxJsonInputBytes = 65535`。
3. **多出一个枚举值**：`JsonParseStatus::kAborted`（`scanFlatObject` 回调主动中止）；卡片规定的六个值保持不变。
4. **MQTT 行为收紧（S0 §3 一致性）**：
   - 嵌套层/未知成员中的重复键，现在回 code 1（旧版只检查顶层关键字段）；
   - `\ud800` 之类孤立代理项现在被拒绝（旧版接受）；
   - 200 B 载荷超过 32 个 token 时回 code 1（旧版无上限）；
   - 以上均是严格解析失败而 id 仍可靠的情形，行为符合 S0"可靠唯一 id → code 1，否则丢弃"。`test/cellular/TestMqtt.cpp` 全部既有断言不变且通过。
5. **`decodeWarning`**：token 数受调用方提供的数组限制（生产路径复用 `Requests::tokens_`，32 个；三参数兼容版本局部 16 个）；`handle` 与 `decodeWarning` 在同一 `Client::receive` 内互斥使用同一暂存。

## 门禁结果

| 命令 | 结果 |
| --- | --- |
| `cmake -S test/web_proto -B builds/json1-web_proto -G Ninja && cmake --build … && ctest`（4 个测试可执行文件，含 45 个 JSON 用例） | PASS |
| 同上 + ASan/UBSan（`builds/json1-web_proto-asan`） | PASS |
| `test/cellular`（`builds/json1-cellular`，6/6，含 `test_mqtt`） | PASS |
| `test/cellular` + ASan/UBSan（`builds/json1-cellular-asan`） | PASS |
| `tools/main_host_check`（`builds/json1-mainhost`，242/242） | PASS |
| `tools/main_host_check` + ASan/UBSan（`builds/json1-mainhost-asan`） | PASS |
| `idf.py -B builds/json1 build`（0 warning） | PASS |
| `idf.py -B builds/json1-notrace -DSDKCONFIG=… -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.esp32;<CONFIG_RTK_TRACE_ENABLE=n>" build` | PASS（0 warning） |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/json1` | PASS（异常/RTTI 白名单内 6/6，堆符号放行 0） |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/json1-notrace` | PASS |
| `clang-format --style=file --dry-run --Werror`（全部改动的 C++ 文件） | PASS |
| `python3 -I tools/doc_check/doc_check.py --base main` | PASS（改动函数 89 个，不合格 0 个） |
| `sha256sum -c docs/frozen.sha256` | PASS（全部 OK） |
| HIL（OTA/MQTT/Web 实机、栈水位复测） | NOT_RUN（任务禁止烧录与串口） |

## 镜像尺寸（`idf.py size`，基线为同一提交 `d28d122` 在临时 worktree 中构建）

| 段 | 基线 | JSON1 | 差值 |
| --- | --- | --- | --- |
| Flash Code（.text） | 1 161 192 | 1 162 660 | +1 468 B |
| Flash Data（.rodata 等） | 310 448 | 310 368 | −80 B |
| IRAM | 115 399 | 115 399 | 0 |
| DRAM（.data + .bss） | 99 713 | 99 713 | 0 |
| Total image | 1 641 632 | 1 643 020 | +1 388 B |
| `rtk_main.bin` | 0x190d10 | 0x191280 | +1 392 B |

`CONFIG_RTK_TRACE_ENABLE=n` 变体：Flash Code 1 152 348，IRAM 115 399，DRAM 99 297，`rtk_main.bin` 0x18c940（未做同配置基线对比）。

DRAM 静态占用不变是因为 `Requests` 位于 `NetModule::Runtime` 中（启动期预留的 NetBlock），不进入静态 `.bss`；但 `Requests` 对象本身增大 384 B（32 × 12 B token 成员），即 kNet 运行态预留增加 384 B。`main_host_check` 的启动分配用例已通过，实机堆/NetBlock 余量仍需 HIL 确认。

## 栈占用估计

数据来自 xtensa 编译器 `-fstack-usage` 单帧大小（IDF 默认优化等级，对 `JsonParser.cpp`/`Request.cpp`/`MqttProto.cpp` 重新编译得到）。调用链数值是对帧大小**求和的上界估计**，并非运行时实测水位。

| 函数 | 单帧 |
| --- | --- |
| `web::parseJson` | 176 B（最深链 → `DomBuilder::readKey` 80 B → `sameString` 112 B，上界约 370 B） |
| `web::scanFlatObject` | 160 B |
| `web::scanTopLevelId` | 144 B |
| `web::decodeJsonString` | 80 B |
| `JsonDoc::find`/`findChild`/`decodeString`/`equalsString` | 各 64 B |

调用方：

- **`parseRequest`（kLink）**：旧版 `parseRequest` 432 B + 递归下降 64 B 帧链（约 690 B 量级）；新版 `parseRequest` 448 B（含 344 B 键偏移暂存）+ `scanFlatObject` 160 B + 回调链。无转义的常见路径回调链 ≈ `onMember` 32 + `handleMember` 48 + `parseTextField` 48 ≈ 130 B，合计约 740 B；含转义解码时再加 `decodeText` 48 B + `decodeJsonString` 80 B，上界约 870 B。较旧版常见路径约 +50 B，最坏路径约 +180 B。kLink 栈为 3584 B（BT）/4096 B（Wi-Fi），Wi-Fi 并发下曾仅 496 B 余量，**需在 HIL 中复测 kLink 水位**。
- **`Requests::handle`（kNet）**：新版 `handle` 128 B（旧版 192 B）+ `max(parseJson 链 ≈ 370 B, cache 208 B)`，约 500 B；旧版 `handle` 192 B + `cache` 192 B ≈ 384 B。上界约 +115 B。kNet 栈 3072 B，HIL 实测余量约 704 B，估计仍有约 590 B，**需复测**。
- **`decodeWarning`（kNet）**：生产路径使用四参数重载（112 B）+ `parseJson` 链约 370 B ≈ 480 B；旧版 144 B（+ 旧扫描器帧）。token 数组借用 `Requests::tokens_`，不占栈。三参数兼容版本局部 16 token（192 B）帧为 256 B，生产路径不使用。**需复测**。

## 测试覆盖（`test_web_proto_json.cpp`，45 用例）

全部类型与嵌套；多级路径与 S0 `fence.put`（顶点数组）、`fence.patch`、`fence.sync.begin`、`alarm.profile.set` 报文；合法/非法 UTF-8（过长、代理项、> U+10FFFF、截断、BOM、裸控制字符）；转义集合、`\uXXXX`、代理对、孤立代理项、`allowUnicodeEscape=false`；重复键（顶层/嵌套/数组内对象/转义等价）与关闭检查；`find` 边界（空段、尾部 `.`、字符串上下钻）；严格整数边界（0、-0、INT32_MIN/MAX、UINT32_MAX、2^53−1、前导零、小数、指数、溢出、范围参数）；深度超限（含 30000 层恶意输入）；token 溢出；空输入；输入 65 535 B 上限；解码缓冲不足；容错 id 预提取（损坏点前后、重复 id、转义等价 id、嵌套 id 不误认、非法值、深度预算）；`scanFlatObject` 的回调顺序、中止、暂存溢出。

## 未解决 / 待确认

1. 栈水位、NetBlock 余量、MQTT `Requests::handle` 与 WS `parseRequest` 已完成真机 HIL 复测（见下节）；`decodeWarning` 实机 `warning="1"/"2"` 下行注入本轮 `NOT_RUN`（主机测试已覆盖，且共享同一 `parseJson` 与 `Requests::tokens_`）。
2. 上述 5 项与旧行为的差异已确认接受（符合 S0 §3 严格 JSON 与重复键拒绝约定）。
3. F4 若把下行从 200 B 提到 1500 B，需重新评估 `Requests::kTokenCapacity = 32` 与 `kNet` 栈。
4. 沙盒中 clangd 对新头文件曾误报 `std::span` 未声明（缺 C++20 编译数据库），真实编译与 `-Werror` 构建均通过。

## 真机 HIL 验收结果（2026-12-03，P2 v1.41 `1826M0056`）

- **构建**：`builds/json1-hil/rtk_main.bin`（基于 `3f7e8e6`，使用真实 VPS CA `vps-ca.pem`）
  - 体积：**1,642,592 B**（`0x191060`，OTA 槽余 16%）；静态 DRAM 99,713 B；IRAM 115,399 B（余 15,673 B）；`g7b_check` PASS（178 目标、0 堆符号、6/6 白名单）。
  - SHA-256：`d34ebf55698e1757440e2bea1dbb02e4a63869beebc4c82e9fd14642dde5bbad`。
- **升级与确认**：经 `wlan1` Wi-Fi SoftAP `POST http://192.168.10.12/ota` 上传至 `app1`，重启后 30 s 自动确认 `running app1 state=valid`。

| 验证项 | 结果 | 实测数据（对比基线 `F1F2-HIL` `a8ebb623`） |
| --- | --- | --- |
| 蓝牙空载堆（4G + NTRIP + MQTT TLS 1.2 在线） | **PASS** | `free=49,004 B`、`min=45,328 B`（≥ 40,960 B，较基线 `45,840 B` −512 B，符合 `Requests` +384 B）、`largest=45,056 B` |
| 蓝牙任务栈 HWM（含 MQTT `Requests::handle` 实测） | **PASS** | **`net=704 B`**（与基线 `704 B` 一致，≥ 512 B）、`link=2,352 B`、`io=864 B`、`spp_worker=1,440 B`、`trace_out=736 B`；`oled=480 B`（既有） |
| MQTT `Requests::handle` 实机往返（VPS `34.150.68.236:8883`） | **PASS** | `online`、`pub_ok=44`、`pub_fail=0`、`rx_msgs=7`、`rx_dropped=0`；经 `fence-svc` 实发 `dev.status`（239 ms `code=0`）、`dev.caps`（249 ms `code=0`）、含嵌套数组/对象与转义串的未知 op `foo.bar`（255 ms `code=2 UNSUPPORTED`） |
| Wi-Fi 并发堆（4G + NTRIP + MQTT + WS） | **PASS** | `free=74,648 B`（WS 活跃 `74,296 B`）、`min=69,364 B`（≥ 40,960 B，余 +28.4 KB）、`largest=73,728 B` |
| Wi-Fi 任务栈 HWM（含 WS `parseRequest` 压测后） | **PASS** | **`link=1,312 B`**（栈 4,081 B，与基线 `1,312 B` 一致，≥ 512 B）、**`net=704 B`**、`io=672 B`、`trace_out=704 B`、`httpd=2,024 B`、`wifi=1,044 B`、`tcpip=2,104 B`；`oled=480 B`（既有） |
| WS `parseRequest` 路径与边界实测 | **PASS** | `hello`/`config`/`status.mqtt`（`online` `rx=2`）、`diag`/`diag.tasks`、含转义值 `set`（触发 `decodeJsonString` 回 `unknown_key`）、重复键（`bad_json`）、`\u0064iag`（`bad_json`）、残缺 JSON（`bad_json`）、793 B / 68 键稠密对象（`scanFlatObject` 正常回 `diag`）、`gnss.gga_gate.min_sats` 写入并恢复（`ok=true`）、`tele.on`/`tele.off`（`ok=true`） |
| `decodeWarning` 实机 `warning="1"/"2"` 下行注入 | **NOT_RUN** | 本轮未单独向 `v1/devices/1826M0056` 注入（主机测试已覆盖，且共享 `parseJson` + `Requests::tokens_`） |

结论：`kLink`（1,312 B）与 `kNet`（704 B）实测栈水位均与合入前持平且远高于 512 B 门限，堆余量与预算吻合，批准合入 `main`。
