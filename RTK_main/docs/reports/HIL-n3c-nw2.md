# N3c + NW2 合并验证与 P2 HIL

- 日期 2026-12-04。分支 `hil/n3c-nw2`，验证提交 `b124593`，合入 `main@ab09d7d`、`feat/n3c-nav-iot@8a6668a`、`feat/nw2-mqtt-diag@6eb468d`。
- 台架 P2 v1.41，SN `1826M0056`，EC600U 4G MQTT TLS 1.2，VPS `34.150.68.236:8883`。控制台 `/dev/ttyACM0`（2 Mbaud），OTA 经 `wlan1` 连接 P2 SoftAP。Nav 测试经蓝牙 Classic SPP 通道 1 发送原始 PHONE 帧。
- 日志根目录 `/tmp/opencode/hil-n3c-nw2-omp/`，以下文件名均相对此目录。发送的 `QMTCONN` 参数、MQTT 口令和 CA 内容在采集时脱敏。

## 合并门禁

| 检查 | 结果 | 证据 |
| --- | --- | --- |
| 全部项目主机测试，常规及 ASan/UBSan | PASS。15 组，每种模式 385 个 CTest。覆盖默认 GNSS 和全驱动 GNSS。`UBSAN_OPTIONS=halt_on_error=1`，LeakSanitizer 保持启用 | `host-summary.log`、`host-*-normal.log`、`host-*-asan.log` |
| `idf.py build` 默认版 | PASS。ESP-IDF v6.1（`fff9895c`），编译和链接 0 告警，首次配置 10 条 CMake 告警 | `idf-default.log` |
| `idf.py build` trace-off | PASS。确认 `CONFIG_RTK_TRACE_ENABLE` 未设置，编译和链接 0 告警，首次配置 10 条 CMake 告警 | `idf-trace-off.log` |
| 冻结文件 SHA-256 | PASS，168/168 | `frozen.log` |
| C/C++ 格式、`git diff --check` | PASS。相对 `ab09d7d` 的 21 个 C/C++ 文件通过 `clang-format --style=file --dry-run --Werror` | `format.log`，`git diff --check ab09d7d HEAD` 退出码 0 |

配置告警为 CMake 4.5.1 的 CMP0225 和 ESP-IDF 组件私有 include 校验，与 NW2 基线相同。合并门禁未发现需修改的源码问题。

## NW2 诊断

| 场景 | 结果 | 实测 |
| --- | --- | --- |
| 正常上线 | PASS | 内嵌 VPS CA 的未插桩合并镜像，`state=online`、`last_step=none`、`last_error=0`、`last_error_ms=0`、`fails=0`、`backoff_ms=0`、`tls_error=n/a`、`rx_dropped=0`。`mqtt status` 同时显示链路配置、发布及接收计数。kNet HWM 752 B。`nw2-online.log` |
| 错误 CA | PASS | 内嵌仓库 `test-ca.pem`，原 broker 和凭证保持不变。EC600U 回 `+QMTOPEN: 2,5`。控制台 `last_step=open`、`last_error=open:5 network/TLS`。从 1 到 6 全部观测到，之后继续失败仍为 6。同次失败的 `backoff_ms` 样例 31664 → 1462、58010 → 51。kNet HWM 824 B。`nw2-wrong-ca.log`、`nw2-wrong-ca-validation.log`、`wrong-ca-final-console.log` |
| 错误密码和恢复 | PASS | 换回 VPS CA 后，用 0x33 写入临时错误口令。EC600U 依次回 `+QMTOPEN: 2,0` 和 `+QMTCONN: 2,0,5`，控制台 `conn:5 not authorized`，kNet HWM 608 B。恢复原口令后收到 `+QMTCONN: 2,0,0` 并上线，错误、失败次数、退避均清零。`nw2-wrong-password.log`、`nw2-at-handshake.log` |
| NW1 历史故障 | PASS（复现候选机制），NOT_RUN（验证原镜像） | 当前错误 CA 的真实 URC 证明 CA 不匹配可产生 `open:5`。NW1 原镜像只有 `last_error=5`，更换内嵌 VPS CA 的镜像后恢复。缺少历史镜像标识与 AT 转录，历史根因无法确证。`/tmp/opencode/nw1-hil/hil-method.md` |

两份临时采集镜像仅在独立源码副本加入 MQTT OPEN/CONN 的 AT/URC 转录。VPS CA 采集镜像额外提供本机串口 NVS 读取，保留的日志只包含非敏感字段与比对结果。原始串口 `console.log`，握手摘录 `nw2-at-handshake.log`。OTA 的 HTTP 返回、设备槽位及镜像信息见 `*-ota.log`、`*-ota-response.json` 和对应控制台日志。

未插桩 VPS CA 应用镜像 SHA-256 `53cfcc07424f9d1f37ab1d639237ce23ba6b5f8706bcd57d66a3be521b1365af`。错误 CA 转录版 SHA-256 `45ff3fdaa0c0faec6792943f547a16e5e78a60cd49ff80d357adaccfa12737aa`。VPS CA 转录及 NVS 读取版 SHA-256 `ef653224096532dd543eea2dbc8c297610fe1eea436ea8f40b77b932ba2994c4`。

## 围栏 MQTT 回归

PASS。未插桩镜像上由现有 `fence-svc` 发起 `fence.list`、`fence.get`、`fence.patch` 各 10 次。VPS MQTT 观察者逐 ID 匹配首发请求和响应，30 次均首发成功且 `code=0`，无 schema 错误。串口 uptime 从 65 s 连续至 146 s，`rx_dropped=0`，kNet HWM 752 B。

槽 1 的 `led_warn` 交替写入，第十次写回原值。8 条有效围栏记录的 CRC 和 SHA-256 前后一致，`set_ver` 从 117 增至 127，槽 1 版本从 43 增至 53。版本记录测试中的成功写入。逐次证据见 `fence.jsonl`，按操作聚合见 `fence-summary.json`，串口见 `nw2-online.log` 和 `fence-after-console.log`。

## N3c Nav 0x33 蓝牙协议

以下用例在未插桩 VPS CA 合并镜像上通过。应答与控制台采样见 `n3c-stock-suite.log`。

| 用例 | 结果 | 实测 |
| --- | --- | --- |
| 86 B 查询、89 B 扩展查询 | PASS | 无载荷返回 86 B，首字节为 1 返回 89 B。设备在线，Client ID、Username 等于 SN，密码字段全 0，扩展为 `01 00 00` |
| 86 B 设置 | PASS | 主机、端口、密码、启用位通过一次设置变更，收到 `01 01` 后读回预期配置。先停用，再恢复正确密码并经 0x33 写回主机、端口、启用位，MQTT 重新上线。原密码超过 0x33 的 15 B 上限，经控制台恢复，输出在采集时脱敏 |
| 全 0 主机和密码 | PASS | 写入全 0 后仍读回原主机，停用再启用后原 broker 鉴权成功 |
| 88 B、89 B 设置 | PASS | 两种长度均返回 `01 01`，分别停用、启用，恢复在线。89 B 请求中的 `ca_state=2` 被忽略 |
| CA 前置条件 | PASS | 实际 `ca_state=0`，即使请求填写 `ca_state=1`，`ca_custom=1` 仍返回 `02 02`，原配置保持在线 |
| 非法帧 | PASS | 启用值 2、端口 0 或 65536、含斜线主机、85 B 长度、错误扩展版本或未知标志位均返回 `02 02`。CRC 错误的帧无应答，随后合法查询成功，配置保持 |

## N3c 软件重启持久性

PASS。0x33 设置将主机改为 `192.0.2.1`，端口改为 `8884`，并禁用 MQTT。0x33 查询、`mqtt status` 与 `rtk/mqtt_v1` 读回一致。`sys reboot` 后观察到 `reset_reason=software` 和 1 s uptime，三处读回仍一致，NVS 验证 TLS、间隔和原密码字节保持一致。证据 `n3c-persist.log`、`nvs-before-reboot.log`、`n3c-software-reboot.log`、`n3c-after-reboot.log`、`nvs-after-reboot.log`。

物理断电重启 NOT_RUN。板上电池供电，当前只有串口和无线接口，台架未提供可远程控制的 P2 供电或开机按键。

## 台架恢复

PASS。原 `rtk/mqtt_v1` 134 B 记录逐字节比对一致，原 MQTT 主机、端口、启用位、TLS、发布间隔和口令均已恢复。最终两个 OTA 槽均写入未插桩 VPS CA 合并镜像，运行槽 `app0`，无线模式恢复为 `bt`，配对窗口关闭。最终 MQTT 在线且有成功发布，`rx_dropped=0`，kNet HWM 752 B。经 MQTT 再次只读核对围栏，8 条 CRC 和 SHA-256 与测试前一致，`set_ver=127`。

恢复证据见 `nvs-final.log`、`final-clean-slot-ota.log`、`final-clean-slot-boot.log`、`final-console.log`、`final-confirmed-console.log`、`fence-final-readback.jsonl`。
