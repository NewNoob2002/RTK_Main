# N2e Nav 0x0A 卫星视图

## 线路格式与实现

旧 P2_V3.1_IDF 的 `main/user_src/user_gnss.c:333–356` 在两次 GGA 之间汇集 GSV 原文。其 `main/user_src/user_bt_message.c:281–296、858–875` 把接近 3 KiB 的 GSV 作为单个 Nav 0x0A 应答发送。头长为 20 B，负载长度在偏移 12–13 按小端编码，CRC32 覆盖头和负载并按小端追加。当前 `DevProtoFrame.c` 与 [手机协议](../protocol/phone_protocol.md#n2e-nav-卫星查询0x0a) 使用同一套字段布局。任务卡记录了旧 Nav 的长应答兼容性。

- `NavGsv.cpp` 将 `gnssSats` 的一致快照编码为 GP、GL、GA、GB、GQ、GI 六类 GSV，保留星座内的快照顺序。每颗已合并卫星输出一次，每句最多四颗，未跟踪的 SNR 留空。缺快照回 `02 02`，已发布的空历元回零颗卫星句。
- 当前分组的下一颗卫星装不进 1024 B 负载时，保留最后一个可装入星座的卫星前缀，重算该组的句数、序号、可见数和校验和，并省略后续星座。可容纳的卫星数取决于字段宽度与星座分布。主机用例中，63 颗三位 PRN 的卫星保留 54 颗。
- `GnssModule` 在 I/O 任务发布快照，链路任务按 ADR-0018 读取槽副本。移除了单句 `gnssLatestGsv` 缓存，保留原有 GSV 流式转发。
- `LinkService` 为 Nav 0x0A 查询申请 1048 B SPP credit，复用现有应答环与发送任务。等待空间时保留原会话的请求。专用编码器与通用编码器共用头字段写入和 CRC32。通用收发路径仍为 256 B。
- `docs/protocol/phone_protocol.md` 仅追加 N2e 小节，调度方负责重算 `docs/frozen.sha256`。

## 尺寸

使用 `~/esp/esp-idf` 的 ESP-IDF 6.1 与同一份默认 ESP32 `sdkconfig`，通过 `python -m esp_idf_size --format json2` 比较基线 `a0c1739` 和本次默认固件的链接 map。实施期间同分支新增的 `10b1a04` 也单独构建，尺寸与基线相同。

| 指标 | 基线 B | 本次 B | 增量 B |
| --- | ---: | ---: | ---: |
| Flash Code + Flash Data | 1,494,776 | 1,496,516 | +1,740 |
| 固件镜像 | 1,666,176 | 1,667,616 | +1,440 |
| DRAM（.data + .bss） | 100,691 | 101,467 | +776 |
| IRAM | 116,139 | 116,139 | 0 |

专用静态帧缓冲占 1048 B，装配状态占 20 B。回收单句缓存后，DRAM 净增 776 B，低于任务卡的 1.2 KB 上限。每会话复用现有 2 KiB SPP 应答环。

## 验证

使用 `tools/ci/run_gates.sh --base 60b2218 --prefix n2e` 验证，44 项通过、1 项预期差异。日志见 `builds/n2e-logs/`。

| 检查 | 结果 |
| --- | --- |
| G1 冻结校验 | 仅 `docs/protocol/phone_protocol.md` 的哈希因授权追加而不同。逐字节比对确认追加前的内容与冻结哈希相符。 |
| G2/G2b 主机测试 | PASS。所有普通和 ASan/UBSan 构建通过，包含 LeakSanitizer。主机组合根的两套构建各通过 228 项。 |
| G3/G3b 目标构建 | PASS。七种 ESP32 固件配置与纯组件 ESP32、ESP32-C3 构建通过。 |
| G5/G5b 格式与静态检查 | PASS。clang-tidy 173 个文件、0 条发现。 |
| G6 函数文档 | PASS。 |
| G7b/G7c 运行时资源与 CLI 依赖 | PASS。 |

新增 `nav_gsv` 覆盖空表、单星座、六种 talker、超过四星的分句、校验和与截断边界。扩展的 `gnss_output` 验证 CM680 历元末尾的零星 `GBGSV` 不影响 GGA 边界发布的 GPS 卫星。扩展的 `gnss_stream` 验证缺快照、已发布空历元、超过 256 B 的长度字段和 CRC、SPP credit 耗尽后恢复，以及普通命令的 280 B 整帧预留。

## HIL 验收步骤

1. 在已连接 CM680 的 P2 上运行本次 ESP32 构建，让接收机在稳定环境输出 GGA、GSV 和 GSA。用 `gnss status` 确认 GNSS 正常运行，并用 `gnss sats` 记录当时星座、PRN、仰角、方位角、SNR 和 used 标记。
2. 从 Nav 连入蓝牙并打开卫星页。观察数次约 1.5 s 的轮询，确认 Overview 和 List 能持续显示各星座与卫星详情。选择可见表超过 256 B 的历元，确认 Nav 仍能读取并显示长应答。保留一次 0x0A 应答记录，核对两字节长度、帧 CRC32 和各 GSV 语句校验和。
3. 在相近历元对照 Overview 的可见数、List 的 PRN、Sky plot 的方位角与仰角以及 SNR 视图的信号强度。用 `gnss sats` 的 used 标记核对已使用数，并检查 Nav 收到对应的 GSA（0x23）。GSV 提供可见卫星详情，已使用数取决于 Nav 对 GSA 的处理。
4. 若该历元发生容量截断，按应答中的星座和卫星前缀核对 Nav 的可见数和详情。覆盖 CM680 在历元末尾发出零星 `GBGSV` 的场景，确认此前星座的详情仍能显示。设备尚无快照时核对 `02 02`。

实机 HIL 为 NOT_RUN。

N2e-FINISHED
