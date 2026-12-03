# JSON1 — `components/web_proto` 统一零分配 JSON 解析器

状态：**已批准待实施**（2026-12-03，Architect 起草）。分支 `feat/json1-parser`，worktree `RTK_Main-json1`。
上游：[WP-FENCE-SRV.md](WP-FENCE-SRV.md) §7（用户 2026-12-02 同意）、[mqtt_fence_protocol.md](../protocol/mqtt_fence_protocol.md) v1.0（已冻结 §3）、[ws-protocol.md](../web/ws-protocol.md)、[AGENTS.md](../../AGENTS.md)。
下游：F4 设备端 MQTT `fence.*` / `alarm.profile.*`、F3 网页围栏 WS 扩展。

## 1. 目标

在 `components/web_proto` 引入统一的零分配 JSON 解析器（jsmn 风格：单遍扫描写入调用方提供的固定容量 token 数组 + 按路径取值与严格类型/范围校验 API），并将现有两处手写 JSON 扫描器迁移到该解析器：
1. `components/web_proto/src/Request.cpp`（浏览器 WS 请求解析）；
2. `main/modules/net/MqttProto.cpp`（MQTT 请求信封与旧版 `warning` 解码）。

完成后，F4/F3 只需声明字段路径与范围即可解析嵌套 JSON，无需再手写词法扫描。

## 2. 授权与边界

- **显式授权新增公共头**：`components/web_proto/include/web_proto/JsonParser.hpp`（命名空间 `web`）。
- **保持既有契约不变**：`components/web_proto/include/web_proto/{Request,Writer,Error}.hpp` 的既有公开接口、错误码语义和视图寿命约束保持 100% 向后兼容；不修改任何已在 `docs/frozen.sha256` 中的文件。
- **零堆分配、无异常、无 RTTI**：`web_proto` 为纯 C++20 组件（仅依赖 `app_fw`，禁 IDF/FreeRTOS、禁 `new`/`malloc`/`std::string`/`std::vector`、禁可能引入 `__throw_out_of_range_fmt` 的 `std::string_view::substr` 风格越界路径，必须过 G7b 堆与异常白名单检查）。
- **构建与代码规范**：遵守 `AGENTS.md` §2/§3（`.clang-format`、`rtk_strict_warnings`、每个函数含中文 Doxygen 注释、`PascalCase` 文件名）。

## 3. 设计要求

### 3.1 Token 与解析器（`web::JsonToken` / `web::JsonDoc` / `web::parseJson`）

1. **数据结构紧凑**：
   - `JsonType : uint8_t { kObject, kArray, kString, kNumber, kBool, kNull }`；
   - `JsonToken` 建议 ≤ 12 B（含 `type`、`start`/`end` 偏移、`parent` 索引、`childCount` 或 `nextSibling` 索引以支持 O(1) 跳过子树），支持最大 65,535 B 输入（覆盖 S0 1,500 B 乃至 8 KB 报文）；
   - token 数组由调用方以 `std::span<JsonToken>` 传入，解析器自身不持有大缓冲、不在栈上递归（用有界显式栈数组，支持可配置或固定安全深度上限 `kMaxJsonDepth >= 8`）。
2. **严格 RFC 8259 + RFC 3629 + S0 §3 校验**：
   - 拒绝 UTF-8 非法字节序列（过长编码、代理项 `U+D800..U+DFFF`、超 `U+10FFFF`、截断）、BOM、裸控制字符 `< 0x20`、尾随非空白字符；
   - 字符串转义支持 `\" \\ \/ \b \f \n \r \t` 与 `\uXXXX`（含 UTF-16 代理对，拒绝孤立高/低代理项）；通过选项开关（如 `JsonOptions { bool allowUnicodeEscape = true; bool rejectDuplicateKeys = true; uint8_t maxDepth = 8; }`）支持 WS `Request.cpp` 保持拒绝 `\uXXXX` 的既有规则；
   - **对象重复键拒绝**：同一对象内禁止重复键（含转义解码后等价的键，例如 `"id"` 与 `"\u0069d"`），覆盖所有层级对象；
   - 数字文法严格遵守 RFC 8259（无前导零、小数点后必有数字、指数后必有数字）；
   - `JsonParseStatus` 区分 `kOk`、`kSyntaxError`、`kDuplicateKey`、`kDepthExceeded`、`kTokenOverflow`、`kInvalidUtf8`。
3. **容错顶层 `id` 预提取（对齐 S0 §3 与 `MqttProto` 既有行为）**：
   - S0 §3 规定：坏请求若能可靠提取唯一合法 `id`（u32），设备回 `code=1 BAD_REQUEST`，否则丢弃。
   - 提供轻量辅助或容错模式，使 `MqttProto::Requests::handle` 在整包 JSON 损坏、类型错或非 `id` 字段重复时，仍能保持现有回归测试的全部行为（若 `id` 自身重复或不可靠则丢弃）。

### 3.2 按路径访问与类型/范围读取 API

在 `JsonDoc` 上提供零分配查询接口（支持点分路径，如 `"args.slot"`、`"params.warning"`，以及基于节点索引的子对象遍历）：
- `find(std::string_view path)` / `findChild(int32_t objIdx, std::string_view key)`：返回 token 索引（无效返回 `-1` 或 `std::optional<size_t>`）；键比较支持转义等价；
- `decodeString(size_t idx, std::span<char> scratch, std::string_view &out)`：无转义时零拷贝返回指向输入原文的 `string_view`，有转义时解码写入 `scratch`（缓冲不足返回失败）；
- `readUInt32(idx, uint32_t &out, min, max)`、`readInt32(idx, int32_t &out, min, max)`、`readUInt64(idx, uint64_t &out, min, max)`（覆盖 S0 `utc_ms` 0..`2^53-1`）：严格十进制整数，拒绝引号、小数点、指数与溢出；
- `readBool(idx, bool &out)`、`isNull(idx)`、`isObject(idx)`、`isArray(idx)`、`raw(idx)`；
- `getString(path, scratch, out)` / `getUInt32(path, out, ...)` / `getInt32(path, out, ...)` / `getUInt64(path, out, ...)` / `getBool(path, out)` 便捷路径封装。

### 3.3 迁移现有调用方

1. **`components/web_proto/src/Request.cpp`**：
   - 改用 `web::parseJson` + `JsonDoc`；
   - 保持 `test/web_proto` 全部既有断言 100% 通过（`kTooLong`、`kBadJson`、`kBadValue`、`id` 范围 1..65535、成员名字符集、拒绝嵌套/浮点/null/`\uXXXX`、重复键、解码缓冲复用与失败清零）。
2. **`main/modules/net/MqttProto.cpp`**：
   - 删除内部手写 `class Json` 扫描器与重复的 `utf8Tail`/`equals`，改用 `web::JsonParser`；
   - 保持 `decodeWarning`、`Requests::handle` 与 `test/cellular/TestMqtt.cpp`、`tools/main_host_check` 全部既有行为 100% 不变；
   - 注意任务栈开销：`kNetStackBytes` 为 3,072 B（HIL HWM 704 B），`kLinkStackBytes` 蓝牙 3,584 B / Wi-Fi 4,096 B，解析器局部 token 数组尺寸须合理估算并在报告中写明单次调用栈占用（建议 MQTT 200 B 阶段用小容量 token 数组如 32 槽，WS 1,024 B 用合适容量并核对栈帧不膨胀）。

## 4. 验收标准

1. **新增单测**：`test/web_proto/test_web_proto_json.cpp`（接入 `test/web_proto/CMakeLists.txt`），覆盖：
   - 全类型解析、嵌套对象/数组、多级路径取值（含 S0 `fence.put`/`fence.patch`/`fence.sync.begin`/`alarm.profile.set` 真实向量样式）；
   - UTF-8 合法/非法序列、标准转义与 `\uXXXX`（含 BMP 与 UTF-16 代理对、孤立代理项拒绝）、`allowUnicodeEscape=false`；
   - 重复键检测（顶层与嵌套对象、转义等价键）；
   - 严格整数边界（`0`、`-0`、`INT32_MIN/MAX`、`UINT32_MAX`、`2^53-1`、前导零、小数、指数、溢出）；
   - 深度超限、token 溢出、空缓冲、超长字符串解码缓冲不足；
   - 容错顶层 `id` 提取边界（合法 `id` + 后续坏字段、重复 `id`、嵌套同名 `"id"` 不误认）。
2. **主机测试（普通 + ASan/UBSan 全过）**：
   - `test/web_proto`
   - `test/cellular`
   - `tools/main_host_check`
3. **固件与静态门禁全过**：
   - `idf.py -B builds/json1 build`（0 warning）及 `idf.py -B builds/json1 size`（报告记录 DRAM/IRAM/Flash 增量与解析栈帧估算）；
   - `python3 -I tools/g7b_check/g7b_check.py --build builds/json1`；
   - `clang-format --style=file --dry-run --Werror <所有新增/改动 C/C++ 文件>`；
   - `python3 -I tools/doc_check/doc_check.py --base <分支基线>`；
   - `sha256sum --quiet -c docs/frozen.sha256`。
4. **交付报告**：撰写 `RTK_main/docs/reports/JSON1-zero-alloc-json.md`（改动文件、栈/RAM/Flash 评估、实际执行的全部门禁命令与结果、遗留事项）。不执行 `git commit/push`，交由 Architect 复审验收。
