# N3c Nav 0x33 接通 MQTT 配置

实现范围为[任务卡 §2](../tasks/N3c-nav-iot-mqtt.md#2-第一部分0x33-接通-mqtt)。目标为经典 ESP32，使用仓库配置的 ESP-IDF v6.1 工具链。0x34、运行期 CA 存储和证书上传留在第二部分。

## Nav 0x33 协议补充

本节补充[手机 SPP 帧协议](../protocol/phone_protocol.md)。帧头、查询和设置的 `type` 沿用该协议。以下是 Nav 的负载定义，Survey 的同号报文仍用于 PPP。

| 偏移 | 字节数 | 字段 | QUERY_RES | SET |
| --- | ---: | --- | --- | --- |
| 0 | 1 | Thingsboard_enable | `mqtt.enable` | 接受 0 或 1 |
| 1 | 1 | Thingsboard_status | 实际 MQTT 状态，在线为 1，其余为 0 | 忽略 |
| 2 | 16 | Client_ID | 设备 SN，定宽补零 | 忽略 |
| 18 | 16 | Username | 设备 SN，定宽补零 | 忽略 |
| 34 | 16 | Pwd | 全零 | 最多 15 B，NUL 结尾，全零保留 `mqtt.pass` |
| 50 | 32 | Thingsboard_ip | `mqtt.host` 定宽补零，超过 31 B 时回全零 | 最多 31 B，NUL 结尾，全零保留 `mqtt.host` |
| 82 | 4 | Thingsboard_port | 小端 32 位整数 | 小端 32 位整数，范围 1–65535 |
| 86 | 1 | ext_ver | 1 | 88/89 B 设置必须为 1 |
| 87 | 1 | ca_flags | bit0 为 `ca_custom`，其余为 0 | bit0 选自定义 CA，其余位须为 0 |
| 88 | 1 | ca_state | 0 表示未导入，当前固定回 0 | 89 B 设置时忽略 |

QUERY 的载荷首字节为 `01` 时回 89 B。空载荷和其他版本回 86 B。SET 接受 86、88 或 89 B。86 B 设置保留 `ca_custom`，扩展设置中的 `ca_custom=0` 选内置 CA。`ca_custom=1` 要求设备实际 `ca_state=1`（证书已导入且有效），本阶段一律回 `02 02`，整组配置保持原值。地址或密码只有整栏全零才保留原值，首字节为 NUL 且后续含非零字节时拒绝整帧。字段非法、投递失败或 NVS 写入失败也回 `02 02`。NVS 提交成功后回 `01 01`。TLS 与上报间隔继续由 Web/控制台配置。

`Long int` 端口按旧 0x12 所用的四字节小端处理，例如 8883 编码为 `B3 22 00 00`。手机协议通用帧定义和 0x12 编解码一致，0x33 的 Nav 2.0.0 真机发包字节序仍待抓包确认。

## 实现

- `PhoneCompatService` 按请求版本选择应答长度，并复用延迟应答和断开取消机制。等待提交期间释放应答额度，同一会话的重复设置可立即收到 `02 02`。`BtLinkModule` 用 MQTT 配置、在线状态和 SN 快照组装应答，通过设置注册表校验字段。
- Nav、Web 和控制台经 `SettingsBackend::postNetGroup`、`StorageVerb::kSetMqttGroup` 共用一个组写事务。全零字段从补丁中省略，提交时合并最新配置。CA 选择加入 88/89 B 扩展请求的同一笔事务。
- `mqtt_v1` 保持 134 B。原 TLS 字节的 bit0 继续保存 TLS，bit1 保存 `ca_custom`，旧记录的 CA 选择自然为 0。证书状态集中由 `thingsboardCaState()` 提供。旧 `tb_cfg` 从运行时目录和去抖写盘中移除，NVS 中现有记录原样保留。
- `docs/protocol/phone_protocol.md` 受 `docs/frozen.sha256` 保护，0x33 说明收录在本报告，并从 [Nav App 需求清单](NAV-APP-requests.md) 链接至此。

## 资源增量

采用相同 `sdkconfig` 的 ESP32 默认构建，比较 `95551e9` 和本次实现的 `idf.py size` 数据。单位为字节。

| 区域 | 基线 | 本次 | 增量 |
| --- | ---: | ---: | ---: |
| Flash Code | 1,186,556 | 1,187,732 | +1,176 |
| Flash Data | 315,856 | 315,680 | −176 |
| Flash Code + Data | 1,502,412 | 1,503,412 | +1,000 |
| 静态 DRAM | 100,457 | 100,377 | −80 |
| IRAM | 115,399 | 115,399 | 0 |
| 镜像总量 | 1,673,012 | 1,673,932 | +920 |

静态 DRAM 的变化全部来自 `.data`，`.bss` 为 45,296 B。旧占位缓冲和去抖状态移除后，静态占用下降。协议编码使用栈上定长数组，固件堆分配门禁通过。

## 验证

| 检查 | 结果 | 证据 |
| --- | --- | --- |
| `tools/main_host_check` 常规构建和 CTest | PASS | 246 项，包含 concurrent/preempt 两种策略的 `phone_mqtt_config` |
| `tools/main_host_check` ASan/UBSan 构建和 CTest | PASS | 246 项，使用 `ASAN_OPTIONS=detect_leaks=0` 和 `UBSAN_OPTIONS=halt_on_error=1` |
| `test/services` 常规及 ASan/UBSan | PASS | 各 7 项，包含 Survey 0x33 PPP 回归 |
| `test/settings` 常规及 ASan/UBSan | PASS | 各 2 项，包含 MQTT 键的手机组写权限 |
| `idf.py -B builds/n3c build` | PASS | 默认配置，0 warning |
| `idf.py -B builds/n3c-trace-off build` | PASS | 额外设置 `CONFIG_RTK_TRACE_ENABLE=n`，0 warning |
| `sha256sum -c docs/frozen.sha256` | PASS | 168 项 |
| `clang-format` 变更区域、`git diff --check` | PASS | 使用仓库格式配置 |
| `tools/doc_check/doc_check.py --base 95551e9` | PASS | 17 个改动函数，使用本机缓存的 lizard |
| `tools/g7b_check/g7b_check.py --build builds/n3c` | PASS | 自有目标无新增堆分配引用 |
| Nav 2.0.0、实机 0x33 CA 扩展和 broker 联通 | NOT_RUN | HIL 由任务发起方安排 |

主机用例覆盖 86/89 B 查询、86/88/89 B 设置、非法字段、全零保留、超长地址掩码、CA 拒绝和清除、旧记录加载、未知标志位、NVS 写失败及断开取消。审查补充验证了同一会话在途重入、Web/控制台组写竞争及补丁保全、关机后拒绝入队、无 4G 板型拒绝和六个 `mqtt.*` 键的手机写权限。运行环境的 LeakSanitizer 无法附加线程，ASan/UBSan 保留地址与未定义行为检查，关闭泄漏扫描。HIL 待安排。
