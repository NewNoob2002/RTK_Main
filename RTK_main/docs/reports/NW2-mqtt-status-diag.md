# NW2 MQTT 失败诊断

任务基线 `ab09d7d`，分支 `feat/nw2-mqtt-diag`。目标为经典 ESP32，采用现有 ESP-IDF v6.1、Xtensa GCC 15.2 和 C++20 子集。

## 实现

- `MqttProto.hpp` 和 `MqttClient.*` 记录失败步骤、原始码、来源和单调毫秒。MQTT 结果码、代理返回的 CONNACK 码和 AT 错误码各有独立来源。`QMTDISC` 和 `QMTCLOSE` 失败时保留已记录的故障，包括停用或改配置缩短关闭预算的情况。同批 URC 先报告命令失败再报告断链时，优先保留已收到的具体命令结果。收到 CA 上传的 `OK` 后，长度或校验不符记为本地错误 `-103`。
- `Status::fails` 复用现有退避计数，按既有上限饱和于 6。清理期间计入当前失败，清理结束后沿用原退避时长。`backoffRemainingMs` 按单调时钟和现有截止时间计算，支持 32 位回绕。控制台读取 kNet 的周期快照，通常每 500 ms 发布一次。`kOnline` 发布成功后，故障步骤、错误码、错误时间和失败计数归零。
- `NetCmds.cpp` 输出 `last_step`、`last_error`、`last_error_ms`、`fails`、`backoff_ms` 和 `tls_error`。`last_error` 示例为 `open:5 network/TLS`、`conn:5 not authorized` 和 `ca_upload:-103 CA length/checksum mismatch`。步骤短名按枚举显式填入 `constexpr` 表，编译期检查每项非空。控制台直接格式化错误说明。`NetModule.cpp` 发布新故障时记录同一个步骤名和错误说明。若前次快照仍在关闭清理，本次已进入退避，则补记一次采样时的剩余退避时间。
- 转录用例逐条核对正常 TLS 建链、失败后的关闭和重试命令。状态转移、退避时长及 AT 序列沿用原实现。

## TLS 错误码

- 明确覆盖 EC600U 的 MQTT 手册 §3.3.2 将 `QMTOPEN` 结果 5 定义为网络连接错误。§3.3.4 单独定义 MQTT CONNACK，4 表示用户名或密码错误，5 表示未授权。§3.3、§4 和 TLS 示例 §5.2 均未给出查询 MQTT 内部握手错误的命令。[Quectel ECx00U & EGx00U MQTT Application Note v1.0](https://forums.quectel.com/uploads/short-url/pFu3B4ppHu5l64j2RNJ37EKCjnY.pdf)
- 仓库 N3a 报告引用的 SSL 手册 §5 说明 `AT+QIGETERROR` 查询最近一次 SSL AT 命令的错误，表中包括 SSL 握手失败 579。该手册适用于 EC200U 和 EG91xU，所述查询未覆盖 EC600U 的 MQTT `QMTOPEN`。包含 EC600U 的较新 U 系列 SSL 指南公开页面要求登录，正文未能核验。[Quectel EC200U & EG91xU SSL Application Note v1.2](https://www.quectel.com/content/uploads/2024/02/Quectel_EC200UEG91xU_Series_SSL_Application_Note_V1.2.pdf#page=35) · [Quectel LTE Standard(U) 系列 SSL 应用指导 v1.5](https://www.quectel.com.cn/download/quectel_lte_standardu%E7%B3%BB%E5%88%97_ssl_%E5%BA%94%E7%94%A8%E6%8C%87%E5%AF%BC_v1-5)
- 可核验资料未确认失败的 EC600U `QMTOPEN` 会更新可查询的 SSL 握手码。`tls_error` 显示 `n/a`，表示该诊断不可用。

## ESP32 资源

用同一 ESP-IDF v6.1（`fff9895c`）构建 `ab09d7d` 归档和 NW2 默认版，生成的 `sdkconfig` 逐字节一致。分段来自 `idf.py size`，镜像大小取 `.bin` 文件。

| 项目 | 基线（B） | NW2（B） | 增量（B） |
| --- | ---: | ---: | ---: |
| Flash Code | 1,186,556 | 1,187,120 | +564 |
| Flash Data | 315,856 | 317,072 | +1,216 |
| Flash Code + Data | 1,502,412 | 1,504,192 | +1,780 |
| 静态 DRAM | 100,457 | 100,457 | 0 |
| IRAM | 115,399 | 115,399 | 0 |
| 应用镜像 | 1,673,136 | 1,674,912 | +1,776 |

`objdump` 和 DWARF 复核显示，`mqtt::Status` 从 32 B 增至 40 B，`app::s_app` 从 28,280 B 增至 28,288 B。后者增加的 8 B 由 `.dram0.data` 内原有的链接对齐间隙吸收，因此静态 DRAM 分段总量增量为 0 B。蜂窝板启动时经 `boot_alloc` 分配的 `NetBlock` 从 9,976 B 增至 9,984 B（+8 B）。步骤表位于 Flash `.rodata`。

## 验证

| 检查 | 结果 |
| --- | --- |
| `test/cellular` 常规 + ASan/UBSan | PASS，6/6 CTest，覆盖 TLS `QMTOPEN` 结果 5 与 CME 5 消歧、CONN 模组结果 2 与 CONNACK 2 消歧、CONNACK 5、CA 上传校验和 CME 失败、停用后关闭失败保留原故障、退避计数饱和与跨回绕倒计时、上线清零、同批 CONNACK 与断链通知、全部步骤短名和越界回退 |
| `tools/main_host_check` 常规 + ASan/UBSan | PASS，244/244 CTest |
| 其余项目主机测试常规 + ASan/UBSan | PASS，`host`、`app_fw`、`services`、`stream_demux`、`bt_reconnect`、`cli`、`gnss`（默认及全驱动）、`nvs_store`、`t13_host_check`、`web_proto`、`settings`、`ota` |
| `idf.py build` 默认版和 trace-off 版 | PASS，审查修正后重新编译和链接，两个构建日志均 0 告警。首次配置各有 10 条与基线相同的 CMake 告警（CMP0225 和 ESP-IDF 组件私有 include 校验） |
| `sha256sum -c docs/frozen.sha256` | PASS，168/168 |
| `clang-format --style=file --dry-run --Werror` | PASS，所有改动的 C++ 文件 |
| `python3 -I tools/doc_check/doc_check.py --base ab09d7d` | PASS，12 个改动函数 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/nw2` | PASS，检查 180 个自有目标文件，堆白名单放行 0 个堆符号 |
| `git diff --check` | PASS |

普通沙箱限制 LeakSanitizer 的进程跟踪。ASan/UBSan 测试使用经审批的本地主机运行环境重跑并通过，保留 LeakSanitizer 检查，并设置 `UBSAN_OPTIONS=halt_on_error=1`。

## 待验

- NOT_RUN，按任务分工由用户安排错误 CA（`test-ca.pem`）和错误密码的整机 HIL，核对实际 EC600U URC、控制台输出及运行时栈水位。
- UNKNOWN，NW1 台架旧镜像的 `last_error=5` 只有数值记录。换用内嵌 VPS CA 的镜像后恢复上线，CA 不匹配仍是待验证的解释。需要台架复现和对应 AT 转录才能确认原始失败阶段。现有依据为 `/tmp/opencode/nw1-hil/hil-method.md:12` 和 `serial-preflight.log:13`。
