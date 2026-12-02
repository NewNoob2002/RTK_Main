# WP-FENCE F1 实施前核验

状态 **BLOCKED**。基线为 `feat/wp-fence` 的 `272849f`。按任务卡的 0x61 协议门槛，在改代码前停止。D1–D11、D10a 和 `TimeBase` 待协议裁决与 RAM 预算确认后实施。

## 任务卡事实复核

| 事项 | 结果与源码依据 |
|---|---|
| 0x60 / 0x61 / 0x62 | **PASS**。仅 Nav 路径，0x60 查询回单字节 `00`，0x61 和 0x62 查询或设置回 `02 02`。[PhoneCompatService.cpp:875](../../components/link_core/services/PhoneCompatService.cpp#L875) · [路由表:1020](../../components/link_core/services/PhoneCompatService.cpp#L1020) |
| 0x43 | **PASS**。`handleFence()` 调用 `replyFail()`。[AlarmService.cpp:202](../../components/link_core/services/AlarmService.cpp#L202) |
| `AlarmSource::setFence()` | **PASS**。冻结头已声明，固件无调用方。主机测试调用两次，分别覆盖正常和报警状态。[AlarmSource.hpp:33](../../components/link_core/include/core/AlarmSource.hpp#L33) · [TestAlarmCodec.cpp:100](../../test/host/TestAlarmCodec.cpp#L100) |
| cfg NVS | **PASS**。`spiffs` 大小 `0x20000`（128 KiB），cfg 初始化按这个标签取得分区指针并调用 `nvs_flash_init_partition_ptr()`。`NVS_STORE_FENCE_NAMESPACE` 已定义为 `fence`。[partitions.csv:7](../../partitions.csv#L7) · [NvsStore.c:361](../../components/nvs_store/NvsStore.c#L361) · [NvsStore.h:19](../../components/nvs_store/include/NvsStore.h#L19) |
| 帧上限 | **PASS**。通用载荷上限 256 B。Nav 0x0A 有单独的 1024 B 发送路径。[Frame.hpp:21](../../components/device_proto/include/proto/Frame.hpp#L21) · [DevProtoFrame.h:19](../../components/device_proto/include/DevProtoFrame.h#L19) · [phone_protocol.md:145](../protocol/phone_protocol.md#L145) |
| 定位输入 | **PASS**。`app::data::GnssFix` 包含 `gnss::Fix fix` 和 `uint32_t hAccMm`。[GnssFix.hpp:15](../../main/data/GnssFix.hpp#L15) |
| 指示器 | **PASS**。已有 `kFenceEnter`、`kFenceExit`，优先级分别为 6、5，对应 100/100 ms、500/500 ms 节奏。[IndicatorDef.hpp:13](../../main/def/IndicatorDef.hpp#L13) · [IndicatorEngine.cpp:11](../../main/modules/indicator/IndicatorEngine.cpp#L11) |
| 关机队列栅栏 | **PASS**。`StorageModule::kSaveFence` 空参回成功，电源模块用它确认此前命令已处理。`ShutdownMilestone::kSaveFence` 汇总关机保存阶段参与者的栅栏进度。[StorageModule.hpp:21](../../main/modules/storage/StorageModule.hpp#L21) · [StorageModule.cpp:1173](../../main/modules/storage/StorageModule.cpp#L1173) · [PowerModule.hpp:35](../../main/modules/power/PowerModule.hpp#L35) · [PowerModule.cpp:865](../../main/modules/power/PowerModule.cpp#L865) |

## 0x61 协议门槛

- `phone_protocol.md` §4 缺少 0x60、0x61 和 0x62 的线格式，也没有旧 0x61 字节样例。`mqtt_fence_protocol.md` §4.1 定义记录为 `24 + 16 × point_num` B，并把字节 22 从保留位改为 `fence_type`。任务卡要求的两份文档无法互证。[phone_protocol.md:42](../protocol/phone_protocol.md#L42) · [mqtt_fence_protocol.md:75](../protocol/mqtt_fence_protocol.md#L75)
- 只读核对同级目录 `P2_V3.1_IDF/main/user_src/user_bt_message.c:712–768`：0x61 `QUERY` 用载荷中的 16 字节名称查找。应答字节 21 写 `vertex_count - 1`，应答长度却用 `24 + 16 × vertex_count`，因此帧头长度还包含一个点的 16 B。手工建区的 0x62 `Set_Code=3` 明确追加首点并递增 `vertex_count`（804–809 行）。例如三点闭环查询的字节 21 为 `03`，旧固件应答载荷为 88 B，MQTT 草案同计数为 72 B。
- 同级目录旧协议 `P2 手持式GNSS接收机项目/文档类/P2本地电子围栏专用协议指令-20260707.docx` 的附录把 22–23 都列为保留位，0x60 定义为区块数加每区 16 字节名称。旧固件 687–707 行与之吻合。任务卡 D8 要 0x60 返回槽号、启用和点数。旧 App 流程用 0x61 `SET` 导入，并用 0x62 `Set_Code=5` 删除（旧固件 827–839 行）。D8 要在 0x61 支持整槽替换和空记录删除，同时保留 0x62 占位，缺少旧 App 可用的删除约定。
- D8 的 0x43 在手机协议中仍为预留、查询和设置均失败。D11 所引用的 0x40 `flags` 只定义手机在线与测试覆盖，缺少围栏能力位分配。[phone_protocol.md:74](../protocol/phone_protocol.md#L74)

复工所需协议证据为 Architect 确认的 0x60/0x61 查询和设置字节样例，明确闭合点是否随应答发送、槽与名称的寻址、替换和删除规则，以及 0x43 响应布局和 0x40 能力位。

## Flash 与 RAM

基线固件镜像 1,624,448 B，OTA 槽容量 1,966,080 B，剩余 341,632 B（17.38%）。`idf.py size` 报告 Flash Code 1,145,276 B、Flash Data 308,968 B、DRAM 99,833 B（`.data` 54,649 B、`.bss` 45,184 B）、IRAM 115,399 B。F1 未产生实现镜像，Flash/DRAM 实现增量均待测。

N3b 的蓝牙模式 HIL 实测空闲堆 47,356 B、最低 43,612 B。以工程使用的 40 KiB（40,960 B）门槛计算，基线余量 2,652 B。[N3b 报告:35](N3b-server-warning.md#L35) · [HB 报告:10](HB.md#L10)

按当前结构直接扩大通用帧并实现 ADR-0026 的 RAM 快照，源代码可数出的原始字节增量如下，未计结构对齐、版本元数据、队列与栈。

| 缓冲区 | 基线 → 计划 | 原始字节增量 |
|---|---:|---:|
| `LinkService` 的两个 `FrameParser` | 每会话 280 → 1048 B | 1536 B |
| `LinkService::reply_` | 280 → 1048 B | 768 B |
| 两个蓝牙 `SessionDemux`，取产品帧与 RTCM3 的最大值 | 每会话 1029 → 1048 B | 38 B |
| SPP 两个启动应答环 | 每会话已有 1312 B。当前普通预留为 280 B，发送 1048 B 需要调整额度契约 | 环容量已有余量 |
| 十槽 RAM 快照中的 40 对 `double` 坐标 | 0 → 6400 B | 6400 B |

帧数组合计增加 2342 B，只剩约 310 B 余量。加上坐标数组后的最低堆估算为 34,870 B，低于门槛 6090 B。这是沿用当前布局和 N3b 负载的静态估算，最终链接增量与运行时最低堆待合规方案并经 HIL 验证。0x04 等服务中按 `kMaxPayload` 定长的临时数组也会各增加 768 B 栈用量，需要结合实际调用栈复核。[LinkService.hpp:131](../../components/link_core/include/core/LinkService.hpp#L131) · [LinkService.hpp:193](../../components/link_core/include/core/LinkService.hpp#L193) · [BtLinkModule.hpp:235](../../main/modules/bt_link/BtLinkModule.hpp#L235) · [StaticDemux.hpp:20](../../components/stream_demux/include/demux/StaticDemux.hpp#L20) · [SppServer.h:98](../../components/spp_server/include/SppServer.h#L98) · [SppServerStorage.h:20](../../components/spp_server/boot_include/SppServerStorage.h#L20)

## 验证

| 检查 | 结果 |
|---|---|
| 基线普通主机检查 `cmake -S tools/main_host_check -B builds/WP-FENCE-host -G Ninja`、`cmake --build builds/WP-FENCE-host`、`ctest --test-dir builds/WP-FENCE-host --output-on-failure` | **PASS**，239/239。 |
| 基线 ASan/UBSan 主机检查 `builds/WP-FENCE-host-asan` | **PASS**，239/239。按 `AGENTS.md` 的 sanitizer 参数构建。沙箱内首轮 LeakSanitizer 附加线程失败（`errno 1`），经授权在沙箱外以原参数复跑 `ctest --test-dir builds/WP-FENCE-host-asan --output-on-failure`，保留泄漏检查。 |
| 基线固件 `IDF_COMPONENT_MANAGER=0 idf.py -B builds/WP-FENCE -DSDKCONFIG=builds/WP-FENCE/sdkconfig build`，同目录执行 `size` | **PASS**。使用 `~/esp/esp-idf/export.sh`；SDK 配置有 Kconfig 提示与 CMake CMP0225 开发者警告。Flash 和 RAM 见上节。 |
| 冻结校验 `sha256sum -c docs/frozen.sha256` | **FAIL（基线已有）**。161 项中 159 项通过，`components/stream_demux/CMakeLists.txt` 与 `sdkconfig.defaults` 校验不匹配，两份文件最后修改于 `29b8e13`，工作树中与 `HEAD` 相同。冻结头和校验表均未变更。 |
| `clang-format --style=file --dry-run --Werror` | **NOT_RUN**。本次交付只有报告，没有改动 C/C++ 文件。 |
| F1 功能验证，含蓝牙 1024 B 帧 | **BLOCKED**。没有 F1 固件供验证。 |
| HIL | **NOT_RUN**。由 Architect 执行。 |

## Architect 的 HIL 清单

- 建三个围栏，重启后核对记录与档案。写槽与写 `meta` 之间断电，核对记录、CRC 与版本恢复。
- 用 `fence test` 验证内外点。用实际定位走入、走出小围栏，记录报警延迟是否 ≤ 1 s，以及声、光、振动的组合。无定位时验证 0x40 为 NoFix。
- 用 Nav App 列表、读取、写入、删除，对照控制台和 `src=bt` 日志。测试满长帧以及存在 ALARM 第二会话时的行为。
- 记录蓝牙模式 heap free/min 和相关任务栈 HWM，按 N3b 同类负载核对最低堆 ≥ 40,960 B、相关任务栈余量 ≥ 512 B。
