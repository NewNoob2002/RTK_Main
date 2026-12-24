# 任务卡 PN1 — PN 解析与统一组件状态

状态：实施中（2026-12-24）
整合分支：`feat/part-number`；ADR-0032 实施拆分第 2 项

| 子任务 | 分支 | 实施 |
| --- | --- | --- |
| 0 接口与读取入口 | `feat/part-number` | Claude |
| A 解析与判定 | `feat/pn1a-logic` | agy Helium medium |
| B 固件接入 | `feat/pn1b-firmware` | agy Neon high |
| C 网页 | `feat/pn1c-web` | agy Helium medium |
| D 整合与验收 | `feat/part-number` | Claude |

## 目标

固件解析 PN 并与实物比对，在控制台、手机与网页上报。**只上报，不停用任何组件**；PN 为空或填错时启动与功能不变。

## 授权

- A、B、C：只在各自分支本地 commit；不推送、不开 PR、不上板、不打开串口
- D：可推送 `feat/part-number` 并开 PR；可经 Wi-Fi OTA 刷写测试设备 `1825L0001`，并临时改写其 PN 做 HIL，测完恢复（用户 2026-12-24 授权）。合入 `main` 须用户再确认
- 冻结文件、依赖表、预算阈值、白名单、版本号、第三方依赖：均未授权

## A 解析与判定

接口已定在 `main/board/PartNumber.hpp` 与 `main/board/HardwareReport.hpp`，**不得修改**。新增 `main/board/PartNumber.cpp`、`main/board/HardwareReport.cpp`、`tools/main_host_check/PartNumberCheck.cpp`；在 `main/CMakeLists.txt` 的 `board/BoardProfile.cpp` 之后登记两个源文件；在 `tools/main_host_check/CMakeLists.txt` 的 `board_resource_check` 段之后追加目标 `board_part_number_check`。其他文件不动。

解析：首字节为 0 即 `kEmpty`；前 13 字节均为 `'0'`–`'9'` 且后 3 字节均为 0 才是 `kValid`；其余 `kMalformed`。

`flags` 恒含 `kReported`。PN 为空或格式错误时只再置对应一位，不做比对。PN 合法时：

| 位 | 置位条件 |
| --- | --- |
| `kProductMismatch` | 板型 P2 而主型号不是 3；板型 E1 而主型号不是 7 或 8。板型 `kUnknown` 不比对 |
| `kGnssMismatch` | 已探测到型号，且与 PN 对应型号不同。对应：13 K803、15 ZED-F9P、16 UM980、17 UM982、18 UM981、19 CM680。14（K823）与 20（UM960）固件没有对应型号，不比对；**其他代码置 `kUnsupported`，不置本位** |
| `kCellularMismatch` | PN 为 1：板型不支持 4G。PN 为 0 或 2：观测为 `kPresent` |
| `kDisplayMismatch` | PN 为 2：板型不支持 OLED。其他：OLED 观测为 `kPresent` |
| `kUnsupported` | 倾斜或电台非 0；4G 大于 1；显示大于 2；GNSS 代码未定义 |

组件状态：

| 组件 | 规则（自上而下，先匹配先用） |
| --- | --- |
| 4G、OLED | PN 合法且 4G 为 2 以上且未观测到实物 → `kNotBuilt`（仅 4G）；板型不支持 → `kNotInstalled`；`kPresent` → `kRunning`；PN 合法且标明未装 → `kNotInstalled`；`kAbsent` → `kFault`；`kUnknown` → `kRunning` |
| 电台、倾斜 | PN 合法：0 → `kNotInstalled`，否则 `kNotBuilt`。PN 空或格式错误：板型有 `kRadio` / `kImu` → `kNotBuilt`，否则 `kNotInstalled` |

OLED “标明未装”指显示位不是 2。

测试：每一行规则至少一个正例和一个反例；解析覆盖空、12 位、14 位、含字母、末尾非 0、全 `0xFF`、示例 `1221160211131`；用 `byId()` 取真实 P2 与 E1 `Profile`。

## B 固件接入

读取入口 `main/app/HardwareStatus.hpp` 由子任务 0 提供，直接使用，不得另存副本。

1. **日志**：在 `SystemModule` 的 kLink 路径，结论变化时记录一次。`needsWarning()` 为真打 W，PN 为空打 I，相符不打。内容含 PN 原文（不可见字符替换）、结论位的可读名称。GNSS 型号晚于启动才得到，须在得到后重新判定；周期性调用不得反复打印，每次判定间隔不小于 1 s。
2. **控制台**：`status sys` 增加 `pn` 与 `hw` 两行（PN 原文或 `--`、结论可读名称、四个组件的状态）。`status all` 随之包含。
3. **手机 `0x08`**：查询应答第 32 字节为 `HardwareReport::flags`，第 33–47 字节保持 0，长度仍为 48 B，前 32 字节不变。SET 请求中这些字节继续忽略。通过 `PhoneCompatService` 的 ops 增加一个只读回调，未注册时回 0；`link_core` 不得依赖 `main`。
4. **测试**：`MainHostCheck.cpp` 或相邻用例覆盖 `0x08` 查询的整个 48 B、SET 尾部被忽略、回调缺失、日志只在变化时打印一次。
5. **文档**：`docs/protocol/phone_protocol.md` 补 `0x08` 条目（目前缺失，含 SET 行为）；`README.md` 或控制台文档按 doc-map 同步；`tools/hil/spp_sv3_phone.py` 如依赖尾部全 0 则同步。

不改网页与 `main/modules/web`。

## C 网页

1. **协议**：`status` 新增分组 `hw`：`{"pn":"1221160311112","flags":128,"cellular":"running","oled":"running","radio":"not_installed","tilt":"not_installed"}`。`pn` 为空时省略；含不可打印字符时替换为 `?`。状态名取自 `componentStateName()`，数据取自 `main/app/HardwareStatus.hpp`。沿用“只带有变化的组”机制，并核对最长状态帧仍装得进现有缓冲。
2. **页面**：系统页增加“硬件信息”卡片：PN、比对结论（相符 / 未写入 / 格式错误 / 与硬件不符并列出项目 / 含不支持的选配）、四个组件状态。中英文文案齐全。旧固件没有 `hw` 时不显示卡片。故障不得显示为未安装。
3. **配套**：`src/core/protocol.ts` 解码、`tools/web_mock` 样例、单元测试、`docs/web/ws-protocol.md`、固件侧 `WebLogic` 主机测试。
4. 不改固件的手机协议、`SystemModule` 与控制台。

## 验证（A、B、C 共用）

只跑相关检查，不跑全量门禁。每完成一小步就提交一次。

```sh
cd RTK_main
cmake -S tools/main_host_check -B builds/<a|b|c>-host -G Ninja
cmake --build builds/<a|b|c>-host && ctest --test-dir builds/<a|b|c>-host --output-on-failure -j8
python3 -I tools/ci/arch_lint.py --base origin/main
python3 tools/doc_check/doc_check.py --base origin/main
```

- 改动的 C/C++ 文件先 `clang-format`，再按 `tools/tidy_check` 的用法跑 clang-tidy，须 0 告警。禁止用 `NOLINT`、白名单或删测试绕过。
- C 另在 `main/web/app` 跑 `npm run typecheck`、`lint`、`lint:css`、`check:cycles`、`check:contrast`、`check:dist`、`npm test`。
- 注释用中文说明原因；公共与内部函数均须有 Doxygen `@brief`、`@param`、`@retval`。
- 提交说明用英文 `type(scope): summary`。

## D 验收

- 变异测试：A 的每条规则被改动时测试须失败。
- 全量门禁 0 failed；镜像与 DRAM 增量记入报告。
- HIL（`1825L0001`）：相符、不符、格式错误三种 PN 下核对控制台或网页、`0x08` 与功能不受影响；恢复原 PN 并重启核对。
- 同步 ADR-0032、ADR-0022 §2.7 与实施报告。
