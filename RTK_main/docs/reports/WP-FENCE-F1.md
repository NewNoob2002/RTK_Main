# WP-FENCE F1 实施前核验

状态 **BLOCKED**。已将干净工作树同步到 Architect 变基后的 `feat/wp-fence` 基线 `e35f2f7`，原报告提交保留为 `c72056c`。R1 已裁决旧线格式，R3 的冻结校验已恢复。R2 的全套验收需要协调通用帧上限、冻结测试和冻结链路接口，产品代码尚未改动。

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

## R1 旧线格式

- R1 指定以旧 P2 固件及配套协议附录为准。`mqtt_fence_protocol.md` §4.1 定义记录为 `24 + 16 × point_num` B，并把字节 22 从保留位改为 `fence_type`。MQTT 与蓝牙线格式的差异由 F4 处理。[任务卡 §7](../tasks/WP-FENCE.md#L174) · [mqtt_fence_protocol.md:75](../protocol/mqtt_fence_protocol.md#L75)
- 只读核对同级目录 `P2_V3.1_IDF/main/user_src/user_bt_message.c:712–768`：0x61 `QUERY` 用载荷中的 16 字节名称查找。应答字节 21 写 `vertex_count - 1`，应答长度却用 `24 + 16 × vertex_count`，因此帧头长度还包含一个点的 16 B。手工建区的 0x62 `Set_Code=3` 明确追加首点并递增 `vertex_count`（804–809 行）。例如三点闭环查询的字节 21 为 `03`，旧固件应答载荷为 88 B，MQTT 草案同计数为 72 B。
- 同级目录旧协议 `P2 手持式GNSS接收机项目/文档类/P2本地电子围栏专用协议指令-20260707.docx` 的附录把 22–23 都列为保留位，0x60 定义为区块数加每区 16 字节名称。旧固件 687–707 行与之吻合。旧 App 流程用 0x61 `SET` 导入，并用 0x62 `Set_Code=5` 删除（旧固件 827–839 行）。R1 采用这些线格式，并指定同名导入替换现有记录。
- 0x43 查询和设置继续回失败，0x40 保留现有状态字段，围栏能力位由后续任务处理。[phone_protocol.md:74](../protocol/phone_protocol.md#L74)

从旧固件和协议字段生成的字节样例采用名称 `A` 和三角形 `(0,0) (0,1) (1,0)`，顺序为纬度、经度。下表的 `N` 为 `41` 加 15 个 `00`，`Z` 为 `00 00 00 00 00 00 00 00`，`O` 为 `00 00 00 00 00 00 F0 3F`，`H` 为 `N 01 01 01 00 01 03 00 00`。CRC 按手机协议的 20 B 帧头与 payload 计算，小端列出。[phone_protocol.md:7](../protocol/phone_protocol.md#L7)

| 消息 | 载荷长度 | 载荷字节 | CRC |
|---|---:|---|---|
| 0x60 查询应答 | 17 | `01 N` | `DA 6F 91 C1` |
| 0x61 查询 | 16 | `N` | `E4 8C 1C 60` |
| 0x61 查询应答 | 88 | `H Z Z Z O O Z Z Z` | `B3 FA 82 8B` |
| 0x61 设置 | 72 | `H Z Z Z O O Z` | `9C 41 EC 49` |
| 0x62 删除 | 48 | `N 00 05` 加 30 个 `00` | `20 EA 5E B2` |

## R2 冻结契约冲突

- 冻结的 C/C++ 帧测试都要求默认解析器从 `0x01` 的 Nav 查询头提前拒绝 257 B 载荷，又分别要求同一默认解析器用 `DEV_PROTO_MAX_PAYLOAD` / `kMaxPayload` 解析最大载荷。只改两份获批头文件的上限时，1024 B 验收通过，两处 257 B 断言均为 `Expected 1 Was 0`。实验使用 `builds/WP-FENCE-limit-probe/` 下的头文件副本和原版测试，未改冻结输入。[TestProtoFrameC.c:226](../../test/host/TestProtoFrameC.c#L226) · [TestProtoFrameC.c:240](../../test/host/TestProtoFrameC.c#L240) · [TestFrame.cpp:152](../../test/host/TestFrame.cpp#L152) · [TestFrame.cpp:162](../../test/host/TestFrame.cpp#L162)
- `LinkService` 的冻结槽类型把同一种 `FrameParser` 内嵌到两个会话，`Reply` 冻结类型内嵌 `proto::kMaxFrame`。直接扩上限会把两套解析器和普通应答一并扩大。已有的 Nav 0x0A 长应答缓冲和按长度预留接口可复用。保留短会话缓冲需要修改相关冻结接口或由 Architect 批准等效分层调整。[LinkService.hpp:131](../../components/link_core/include/core/LinkService.hpp#L131) · [Reply.hpp:114](../../components/link_core/include/core/Reply.hpp#L114) · [BtLinkModule.cpp:224](../../main/modules/bt_link/BtLinkModule.cpp#L224)
- D2 的接口返回 `fw::Status`，D3 要 `kVersionConflict`，冻结的 `fw::Status` 目前无此值。需要批准新增枚举值，或明确冲突由 `FenceResult` 表达。[任务卡 D2–D3](../tasks/WP-FENCE.md#3-决策) · [Status.hpp:10](../../components/app_fw/include/fw/Status.hpp#L10)

## Flash 与 RAM

基线固件镜像 1,624,448 B，OTA 槽容量 1,966,080 B，剩余 341,632 B（17.38%）。`idf.py size` 报告 Flash Code 1,145,276 B、Flash Data 308,968 B、DRAM 99,833 B（`.data` 54,649 B、`.bss` 45,184 B）、IRAM 115,399 B。F1 未产生实现镜像，Flash/DRAM 实现增量均待测。

N3b 的蓝牙模式 HIL 实测空闲堆 47,356 B、最低 43,612 B。R2 要求估算最低堆达到 40,960 B 加 1 KiB，即 41,984 B。按 N3b 同类负载，新增静态资源与运行时分配的合计预算为 1,628 B。[N3b 报告:35](N3b-server-warning.md#L35) · [HB 报告:10](HB.md#L10)

直接扩大现有通用帧会引起以下原始字节增量，未计结构对齐。表中十槽坐标为 R2 已替换的早期布局估算。

| 缓冲区 | 基线 → 计划 | 原始字节增量 |
|---|---:|---:|
| `LinkService` 的两个 `FrameParser` | 每会话 280 → 1048 B | 1536 B |
| `LinkService::reply_` | 280 → 1048 B | 768 B |
| 两个蓝牙 `SessionDemux`，取产品帧与 RTCM3 的最大值 | 每会话 1029 → 1048 B | 38 B |
| SPP 两个启动应答环 | 每会话已有 1312 B。当前普通预留为 280 B，发送 1048 B 需要调整额度契约 | 环容量已有余量 |
| 十槽 RAM 快照中的 40 对 `double` 坐标 | 0 → 6400 B | 6400 B |

仅两套内嵌解析器与普通应答就会增加 2,304 B，高于 R2 总预算。改为仅 Nav 长帧后，需要用实测链接增量核对包围盒、共用暂存区、改动环、命令队列与 NVS 运行期开销。按 `kMaxPayload` 定长的 0x04 等服务临时数组也要继续限制在原服务的 256 B 契约内。最终 BT 最低堆及栈 HWM 留给 HIL。[LinkService.hpp:193](../../components/link_core/include/core/LinkService.hpp#L193) · [BtLinkModule.hpp:235](../../main/modules/bt_link/BtLinkModule.hpp#L235) · [StaticDemux.hpp:20](../../components/stream_demux/include/demux/StaticDemux.hpp#L20) · [SppServer.h:98](../../components/spp_server/include/SppServer.h#L98) · [SppServerStorage.h:20](../../components/spp_server/boot_include/SppServerStorage.h#L20)

## 验证

| 检查 | 结果 |
|---|---|
| 基线普通主机检查 `cmake -S tools/main_host_check -B builds/WP-FENCE-host -G Ninja`、`cmake --build builds/WP-FENCE-host`、`ctest --test-dir builds/WP-FENCE-host --output-on-failure` | **PASS**，239/239。 |
| 基线 ASan/UBSan 主机检查 `builds/WP-FENCE-host-asan` | **PASS**，239/239。按 `AGENTS.md` 的 sanitizer 参数构建。沙箱内首轮 LeakSanitizer 附加线程失败（`errno 1`），经授权在沙箱外以原参数复跑 `ctest --test-dir builds/WP-FENCE-host-asan --output-on-failure`，保留泄漏检查。 |
| 基线固件 `IDF_COMPONENT_MANAGER=0 idf.py -B builds/WP-FENCE -DSDKCONFIG=builds/WP-FENCE/sdkconfig build`，同目录执行 `size` | **PASS**。使用 `~/esp/esp-idf/export.sh`；另在 `builds/WP-FENCE-baseline/` 从默认配置新建基线构建。Flash 和 RAM 见上节。 |
| 冻结校验 `sha256sum -c docs/frozen.sha256` | **PASS**。变基后 161/161。`aaab640` 已修正原报告记录的两项基线差异。 |
| `test/host`、`test/stream_demux` 基线 | **PASS**，7/7、4/4。 |
| 1024 B 独立帧实验 | **FAIL**。C 和 C++ 的最大载荷用例通过，各有一个旧 257 B 断言失败。 |
| `clang-format --style=file --dry-run --Werror` | **NOT_RUN**。本次交付只有报告，没有改动 C/C++ 文件。 |
| 基线 `python3 -I tools/g7b_check/g7b_check.py --build builds/WP-FENCE-baseline` | **FAIL**。未改动的基线 ELF 已含白名单外的 `libstdc++` 异常/RTTI 符号，`bad_alloc.o` 的拉入链也与白名单不符。 |
| F1 功能验证，含蓝牙 1024 B 帧 | **BLOCKED**。没有 F1 固件供验证。 |
| HIL | **NOT_RUN**。由 Architect 执行。 |

## Architect 的 HIL 清单

- 建三个围栏，重启后核对记录与档案。写槽与写 `meta` 之间断电，核对记录、CRC 与版本恢复。
- 用 `fence test` 验证内外点。用实际定位走入、走出小围栏，记录报警延迟是否 ≤ 1 s，以及声、光、振动的组合。无定位时验证 0x40 为 NoFix。
- 用 Nav App 列表、读取、同名替换、0x62 删除，对照控制台和 `src=bt` 日志。测试满长帧以及存在 ALARM 第二会话时的行为。
- 用十槽最大记录和连续高频定位验证包围盒过滤。记录 NVS 读取速率与最大用时，确认每秒 ≤ 10 次以及迟滞后的报警时延。
- 记录蓝牙模式 heap free/min 和相关任务栈 HWM，按 N3b 同类负载核对最低堆 ≥ 40,960 B、相关任务栈余量 ≥ 512 B。
