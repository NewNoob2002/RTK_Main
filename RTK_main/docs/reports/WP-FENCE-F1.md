# WP-FENCE F1 实现与验证

实现基线为 `feat/wp-fence` 的 `3608018`。原核验报告保存在 `c72056c` 和 `73d90b6`。实施采用任务卡 §7、§8 裁决。硬件验收由 Architect 执行。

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

## 实现

- `main/modules/fence/` 新增 10 槽存储索引、持久化、按名称的 Nav 编解码、包围盒和偶奇判定、时间基准及围栏控制台。kLink 复用 `StorageModule` 的启停和轮询，直接读取已有 GNSS 快照，与蓝牙应答及 `AlarmSource` 串行。围栏写入统一经深度 4 的 FIFO 执行，队列满直接回 `fw::Status::kBusy`；提交结果含 `FenceResult.code`，槽或档案版本冲突进入日志。控制台与蓝牙共用同一写路径。
- cfg NVS 使用现有 `fence` 命名空间。每槽 blob 以版本、来源和 CRC 开头，`meta` 持久化全局版本、各槽累计版本、16 项输出掩码和 `profile_rev`。额外的单键 `pending` 记录本次操作意图，随后写槽或擦除，再写 `meta`。开机仅在槽与意图相符时恢复缺失提交，补写 `meta` 后才接受下一次变更；按累计槽版本计算全局版本的保守下界。槽 CRC 或格式错误时视为空，开机警告并记录 `src=boot`。槽或元数据写失败时保留原 RAM 索引并暂停写入，重启恢复后继续。
- RAM 中仅保留 16 B 定点包围盒与每槽元数据。Flash 存放原始小端 binary64 坐标，保证旧 Nav 精度与回读字节；每个点在计算时转换为 `int32` 的 1e-7°。以首点为原点，使用局部米制 double 平面；经向比例用八阶余弦近似，最大绝对系数误差小于 2.6e-5。边界判内，自交按偶奇判定并在写入时告警，跨 180° 经线返回 `unsupported`。已启用槽先过包围盒，命中才读 NVS，一秒滑窗最多 10 次，并记录次数和最大耗时。限额下轮换首槽，状态由连续两次可判定的定位确认。
- 内区报警优先于外区报警，并列取较小槽号。指示器使用既有 100/500 ms 节奏，输出位与相应档案掩码取交集。持续报警按预置时长刷新，恢复正常或失去定位时停止。无有效定位时 `AlarmSource` 发布 NoFix。
- `TimeBase` 优先级为 GNSS > server > host > uptime，预留 cell。记录环常驻 16×12 B，重启清空。UTC 记录 Unix 秒，uptime 记录开机毫秒，日志带来源。server/host setter 与纯逻辑测试可用，F3/F4 接入留给相应任务。
- Nav 0x60 按槽顺序返回计数和名称。0x61 用名称查找或替换，查询应答补首点作闭合点，设置保留旧固件按点数读入、忽略尾部填充的行为。0x62 实现按名删除 `Set_Code=5`。0x43 保留占位，0x40 仍按现有格式发状态。手机协议附四种操作及 CRC 字节样例，MQTT §4.1 的保留字段和闭合点差异由 F4 裁决。
- 2026-11-25 用户批准的 256→1024 B 扩容落地。最多一个 PHONE，会话接收池只增加一段 768 B；ALARM 和普通应答保持原容量。Nav 0x61 与 0x0A 共用 1048 B 应答工作区及既有 SPP 按长度预留接口，由 kLink 同步串行用完即交给驱动。定位和写入短暂借用同一工作区末端的 676 B，长回读使用重叠安全搬移。通用解析器 1025 B 拒绝 fixture、流分流回归与冻结摘要已同步。
- 控制台新增 `fence list/get/add/del/enable/log/status/test/profile`。沿用现有 REPL 行长和参数限制，40 点最大记录通过蓝牙路径验收。`fence test` 单独计算测试点，无指示器副作用。

## Flash 与 RAM

| 项目 | 基线 | F1 | 增量 |
|---|---:|---:|---:|
| Flash Code | 1,145,276 B | 1,159,364 B | +14,088 B |
| Flash Data | 308,968 B | 310,472 B | +1,504 B |
| OTA 镜像 | 1,624,448 B | 1,641,616 B | +17,168 B |
| OTA 槽剩余（容量 1,966,080 B） | 341,632 B（17.38%） | 324,464 B（16.50%） | |
| DRAM `.data` | 54,649 B | 56,217 B | +1,568 B |
| DRAM `.bss` | 45,184 B | 45,192 B | +8 B |
| IRAM | 115,399 B | 115,399 B | +0 B |

| BT 帧与围栏资源 | 链接或布局增量 |
|---|---:|
| 两个解析槽的共享字节区，280 + 280 → 1048 + 280 B | +768 B |
| 两个 SPP demux，原始缓冲每个 1029 → 1048 B | +32 B（对象对齐后合计） |
| 普通 `Reply` 帧区 280 B，0x0A/0x61 帧区 1048 B，SPP 两个 1312 B 应答环和 RX ring | 0 B |
| `FenceModule` 1,816 B，扣除迁入的 1048 B 工作区 | +768 B（40 B × 10 槽，192 B 日志，档案与队列等控制状态） |
| Nav 路由回调及上下文 | +8 B |
| 静态 DRAM 合计 | +1,576 B |

N3b 蓝牙模式 HIL 最低空闲堆为 43,612 B。减去本次链接 DRAM 增量后，估算为 **42,036 B**，高于 R2 的 41,984 B 静态验收线 52 B。NVS 运行期分配、栈 HWM 和实际最低堆仍需在相同蓝牙负载下实测。[N3b 报告](N3b-server-warning.md#L35)

## 验证

| 检查 | 结果 |
|---|---|
| `tools/main_host_check` 普通和 ASan/UBSan（含 LeakSanitizer） | **PASS**，各 240/240。新用例覆盖 CRUD、槽上限、无效坐标、CRC 损坏、掉电恢复、档案版本前提、日志、时间来源、几何、旧线格式与 Nav/ALARM 两会话并存时的 1024 B 收发。 |
| `tools/ci/run_gates.sh --skip-idf --base 3608018 --prefix WP-FENCE-gates` | **PASS**，33 项。包括全部主机 CTest 普通/ASan 构建、GNSS 全驱动、冻结摘要、clang-format 和 Doxygen 检查。日志见 `builds/WP-FENCE-gates-logs/`。 |
| `. ~/esp/esp-idf/export.sh && IDF_COMPONENT_MANAGER=0 idf.py -B builds/WP-FENCE -DSDKCONFIG=builds/WP-FENCE/sdkconfig build`、`size` | **PASS**。Trace-off 构建同样通过。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/WP-FENCE` | **FAIL（R7 基线遗留）**。与基线输出相比，唯一差异是自有目标文件从 171 增至 177。白名单外堆、RTTI 与异常符号差集为空。 |
| HIL | **NOT_RUN**。由 Architect 执行。 |

## Architect 的 HIL 清单

- 控制台建三个围栏，重启检查记录、属性、档案与来源。分别在 put 和 delete 写槽后、写 `meta` 前断电，核对快照与版本恢复。
- 用 `fence test` 检查内外。实际定位走入、走出小围栏，记录第二个一致定位至报警的时延、指示器掩码、恢复与失去定位后的输出。无定位时检查 0x40 NoFix。
- 用现有 Nav App 列表、读取、导入、同名替换、0x62 删除，对照控制台和 `src=bt` 日志。与第二 ALARM 会话并存，验证满长传输与 0x0A/0x61 长应答切换。
- 按 N3b 蓝牙、4G 和 TLS 负载运行十个最大记录。记录 heap free/min、kLink/kIo 等任务栈 HWM、NVS 读取次数和最大耗时。确认最低堆 ≥40,960 B、相关任务栈余量 ≥512 B、围栏定位读取 ≤10 次/秒。
