# N3a 实现报告

分支 `feat/n3a-mqtt`，任务基线 `5850fac`。目标 ESP32，工具链使用 `~/esp/esp-idf` 的 ESP-IDF v6.1。固件实现提交为 `03ad100`，Web 设置单独提交为 `dfeeb35`。

## Quectel 依据

| 来源 | 核对项 |
|---|---|
| [Quectel ECx00U & EGx00U Series MQTT Application Note v1.0](https://forums.quectel.com/uploads/short-url/pFu3B4ppHu5l64j2RNJ37EKCjnY.pdf)，2021-05-24，明确包含 EC600U | §3.3.1 的 `willex`、PDP、缓存接收和 hex 格式。§3.3.2–9 的 QMT 命令、定长发布提示符和结果、1500 B 发布上限、`QMTRECV=<client_idx>,<recv_id>` 与 5 个接收槽。§4 的 `QMTSTAT`/接收 URC。 |
| [Quectel EC200U & EG800G & EG91xU & EG915G Series AT Commands Manual v1.2](https://www.quectel.com/download/quectel_ec200ueg800geg91xueg915g_series_at_commands_manual_v1-2/)，2024-07-29 | 通用命令（包括 `AT+QGMR`）及 AT 响应结构。MQTT 子系统参数采用上述包含 EC600U 的应用笔记。 |
| [Quectel EC200U & EG91xU Series SSL Application Note v1.2](https://www.quectel.com/content/uploads/2024/02/Quectel_EC200UEG91xU_Series_SSL_Application_Note_V1.2.pdf) | `QSSLCFG` 的 TLS 1.2 选择值 3、服务器认证级别 1、CA 路径、SNI、证书有效期和检查项。 |
| [Quectel EC200U & EG91xU Series FILE Application Note v1.4](https://quectel.com/content/uploads/2024/02/Quectel_EC200UEG91xU_Series_FILE_Application_Note_V1.4.pdf) | `QFLST` 文件大小、`QFUPL` 整行 `CONNECT`、定长载荷、ACK 模式和返回的 16 位 XOR 校验。 |

N1 的 P2 v1.41 HIL 记录显示 EC600U 版本 `EC600UEUABR02A12M08_01.200.01.200`。当前设备的 `AT+QGMR` 未读取，模块命令兼容性以本次 HIL 为准。参见 [N1 蜂窝链路报告](N1-cellular-link.md)。

## 实现

| 改动 | 位置与行为 |
|---|---|
| MQTT 会话 | `main/modules/net/MqttClient.{cpp,hpp}`、`NetModule.*`、`components/cellular/src/AtEngine.cpp`。使用 MQTT 3.1.1、client_idx 2、SSL context 2、PDP context 1，保留 NTRIP 的 QIOPEN 0/1。收到 AT 终结行后独立等待 QMT 异步结果，LTE/NTRIP 在每轮优先调度。QMT 失败按 1/2/4/8/16/32/60 s 退避，PDP 恢复仍由 LinkFsm 处理。 |
| 保留消息与数据 | `MqttProto.{hpp,cpp}`。上线与遗嘱、门控 GGA 遥测、报警状态镜像、旧版 warning 只读快照、首连 boot 与中断 ≥60 s 的恢复事件。实现 `dev.caps`、`dev.status`、FIFO 8 条应答缓存、写请求串行与 BUSY 测试入口。其它操作返回 UNSUPPORTED。 |
| TLS 与 CA | `main/CMakeLists.txt`、`main/Kconfig.projbuild`、`main/modules/net/certs/test-ca.pem`。默认 TLS 1.2 和服务器证书检查。配置 `RTK_MQTT_CA_PEM` 可替换固件内固定 PEM，允许 1–4096 B。UFS 名含编入 PEM 的 SHA-256 前 16 个十六进制字符，大小匹配即复用。首次上传校验模块报告的字节数与 XOR。仓库中的 1151 B 证书仅为测试夹具，实际 broker 联调需要选择对应 CA。 |
| 配置、存储、控制台 | `settings/Types.hpp`、设置注册表和服务、`SettingsBackend.cpp`、DataCenter、`StorageModule`、`MqttSettings.cpp`、`NetCmds.cpp`、`ConfigCmds.cpp`。六个键通过 `rtk/mqtt_v1` 独立 134 B NVS 记录提交，改动合并 1000 ms 后重连。读回密码只提供设置标记。MQTT 调用方写 `mqtt.*`、`net.*`、`ntrip.*` 均锁定。所有档位提供 `mqtt status`，DEV 提供 `mqtt connect\|disconnect` 和现有配置写入入口。 |
| Web 与文档 | `main/web/app` 及生成的 `main/web/ui/app.js`。网络页仅对具备相应 caps 的设备显示 MQTT 设置及明文提示。协议 v0.2、ADR-0021 §2.8 与 WebSocket v1 的新增键修订已记录。 |
| 关闭 | PW1 的绝对 2 s 截止不变，预留至多 400 ms 给 MQTT。在预算内优先发送保留离线消息和 `QMTDISC`，失败时尝试 `QMTCLOSE`，然后进入既有 `QICLOSE → QPOWD` 与按时硬切路径。 |

MQTT 协议代码留在 `main/modules/net`，可直接复用 Web JSON Writer，并与主机测试共享源码。QMT 的 AT 提示符与队列协作复用现有蜂窝引擎。MQTT 运行态位于已有启动期预留的 NetBlock，没有新增运行期堆分配。

## 验证

| 命令或门禁 | 结果 | 证据 |
|---|---|---|
| `. ~/esp/esp-idf/export.sh` 后在 `builds/N3a` 运行 `idf.py build size` | PASS | `builds/N3a/build.log`，自有源编译无告警。建置禁用 IDF 组件管理器下载。 |
| `builds/N3a-trace-off` 固件构建，`CONFIG_RTK_TRACE_ENABLE=n` 及 `-fstack-usage` | PASS | `builds/N3a-trace-off/rebuild.log` 及该构建的 `.su` 文件。 |
| `idf.py reconfigure`，PRODUCTION 配置使用默认 CA | PASS | `builds/N3a-production/configure.log` 产生预期的测试 CA 构建配置警告。 |
| 蜂窝 CMake/Ninja/CTest，normal 与 ASan/UBSan | PASS | 两种配置各 6 个目标通过。N3a 转录覆盖 TLS 上传与复用、OPEN/CONN/SUB/PUB/RECV/STAT/DISC、QMTSTAT 1–8、退避封顶、PDP 重建、共享 AT 上的 QISEND/QIRD、离线前置预算。JSON 用例覆盖有无定位、转义、畸形/超长/截断、缺少 ID、版本和操作不支持、缓存命中/淘汰及 BUSY。 |
| 设置和主程序 CMake/Ninja/CTest，normal 与 ASan/UBSan | PASS | 两种配置各 2 个设置目标和 238 个主程序用例通过。覆盖 MQTT 键注册及权限、设置写失败回滚、重启读回、密码掩码。蜂窝、设置、主程序另在解除 ptrace 限制后以默认 LeakSanitizer 设置复跑通过。 |
| 工程规定的其余主机回归 | PASS | `builds/N3a/host-regression.log`，20 次配置通过。含 host、app_fw、services、stream_demux、bt_reconnect、cli、gnss 默认及全驱动、nvs_store、t13_host_check，均含 normal 和 ASan/UBSan。其余回归在沙箱内仅关闭 LeakSanitizer。 |
| `npm run typecheck`、`npm test`、`npm run build:ui` | PASS | 18 个 Web 测试文件、161 个用例。WebSocket 集成测试仅使用本机回环模拟服务。固件内网页 gzip 63,492 B，预算 65,536 B。 |
| `tools/g7b_check/g7b_check.py --build` | PASS | 默认与 trace-off 各通过，没有新增堆符号、异常或 RTTI 依赖。 |
| `clang-format --style=file --dry-run --Werror`、`git diff --check`、`tools/doc_check/doc_check.py --base 5850fac` | PASS | 改动 C/C++ 文件格式及 87 个改动函数注释通过。注释工具使用本机已缓存的 lizard。 |
| `tools/tidy_check/tidy_check.py`（仓库 G5b） | FAIL | 177 个文件中，28 条诊断均位于未改动的 `main/modules/web/WebLogic.cpp`（24）和 `WebModule.cpp`（4）。N3a 变更涉及的生产翻译单元零诊断。完整输出为 `builds/N3a/tidy-gate.log`。 |
| `sha256sum -c docs/frozen.sha256` | FAIL（任务批准变更） | 唯一不匹配为 `components/settings/include/settings/Types.hpp`，新旧值见下节。 |
| MQTT broker、设备串口、实时 HWM 和 HIL | NOT_RUN | 实现任务禁止连接测试 broker、烧录或访问设备。本次仅做文档核对、主机仿真及编译测量。 |

## 体积与内存

| 构建 | `rtk_main.bin` | 最小应用分区 1,966,080 B 剩余 |
|---|---:|---:|
| 从 `5850fac` 独立归档构建的基线 | 1,740,128 B | 225,952 B |
| `builds/N3a` | 1,765,952 B | 200,128 B |
| `builds/N3a-trace-off` | 1,744,592 B | 221,488 B |

默认固件增加 25,824 B。相对同配置基线，静态 DRAM `.data` 增加 400 B，`.bss` 增量为 0 B。ELF/DWARF 的 DataCenter 从 10,408 B 增至 10,800 B，已有启动期分配的 NetBlock 从 3,876 B 增至 7,588 B。MQTT Client 占 3,696 B，包含 200 B RX、1024 B TX、1024 B JSON 编码暂存和 8 条应答缓存。QMT 定长发布的数据上限采用 Quectel 的 1500 B，协议发包限制为 1024 B。下行 200 B 以 hex 表示，含主题和字段仍可放入 512 B AT 行。超限拒收并计数。

kNet 栈配置为 3,584 B。GCC `.su` 报告的单帧用量为 `NetModule::pollMqtt` 640 B、`Client::poll` 64 B、`Client::issue` 288 B、`Requests::handle` 208 B、JSON 容器递归 48 B/层，最多 6 层。本次测量为编译器静态数据，实机 HWM 由 Architect HIL 测量。

## 冻结输入与验收缺口

- 任务批准的设置注册表扩展落在 `components/settings/include/settings/Types.hpp`。保持已有 KeyId 编号，后接六个 MQTT KeyId。旧 SHA-256 为 `00c50cecd2265b335fe1656f965b7472ad3d1ce32dbe83adab64300fcf92169b`，本次重算值为 `f10a9c8ca836231dfa9938927aa2431742b81832943b5d095b1b026cdec82aa3`。按 AGENTS.md §4，由 Architect 验收后写入 `docs/frozen.sha256`。
- 任务点名的文档改动为 `docs/protocol/mqtt_fence_protocol.md`、`docs/adr/ADR-0021-cellular-ec600u.md` 和 `docs/web/ws-protocol.md`。WebSocket 修订待 Architect 签字。
- 手机 0x33 Nav ThingsBoard 在现有协议代码中为不透明 86 B 记录。查阅 `reference/c-v1`、旧 E1-5.4 消息实现及本仓库协议/存储代码，未找到可信的成员布局。保留占位与 NVS 格式。旧 warning 驱动报警输出和围栏写操作留给 N3b/WP-FENCE。
- HIL 尚需核对当前 `AT+QGMR`、EC600U 缓存 hex 的长度单位与输出、TLS 证书及主机名校验、broker ACL、上线/遗嘱、重启恢复、NTRIP 与 MQTT 并发、运行时堆和 kNet 栈高水位。生产 CA 来源仍待确定。
