# WP-FENCE F1 实现与验证

实现基线为 `feat/wp-fence` 的 `3608018`。原核验报告保存在 `c72056c` 和 `73d90b6`。实施采用任务卡 §7、§8 裁决。本轮修复以 `ac3a830` 为基线，逐项复核并处理 [Neon 的十项发现](WP-FENCE-F1-review-neon.md)。硬件验收由 Architect 执行。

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
- cfg NVS 使用现有 `fence` 命名空间。每槽 blob 以版本、来源和 CRC 开头，`meta` 持久化全局版本、各槽累计版本、16 项输出掩码和 `profile_rev`。额外的单键 `pending` 记录本次操作意图，随后写槽或擦除，再写 `meta`。开机仅在槽与意图相符时恢复缺失提交，补写 `meta` 后才接受下一次变更；按累计槽版本计算全局版本的保守下界。槽 CRC 或格式错误时视为空，开机警告并记录 `src=boot`。槽写入或擦除干净失败时保留 RAM 索引、版本和写入能力。槽变更成功而 `meta` 写失败时仅使受影响槽失效，并冻结写入至重启恢复，健康槽继续读取和判定。失败记录 E 级日志。
- RAM 中仅保留 16 B 定点包围盒与每槽元数据。Flash 存放原始小端 binary64 坐标，保证旧 Nav 精度与回读字节；每个点在计算时转换为 `int32` 的 1e-7°。以首点为原点，使用局部米制 double 平面；经向比例用八阶余弦近似，最大绝对系数误差小于 2.6e-5。边界判内，自交按偶奇判定并在写入时告警，跨 180° 经线返回 `unsupported`。已启用槽先过包围盒，命中才读 NVS，一秒滑窗最多 10 次，并记录次数和最大耗时。限额下轮换首槽，状态由连续两次可判定的定位确认。
- 内区报警优先于外区报警，并列取较小槽号。指示器使用既有 100/500 ms 节奏，输出位与相应档案掩码取交集。持续报警在 25 s 时刷新，播放失败后在下一轮重试。恢复正常或失去定位时停止。无有效定位时发布 NoFix，Wi-Fi 模式的有效报警等级为 2。
- `TimeBase` 优先级为 GNSS > server > host > uptime，预留 cell。记录环常驻 16×12 B，重启清空。UTC 记录 Unix 秒，uptime 记录开机毫秒，日志带来源。server/host setter 与纯逻辑测试可用，F3/F4 接入留给相应任务。
- Nav 0x60 按槽顺序返回计数和名称。0x61 用名称查找或替换，查询应答补首点作闭合点，设置保留旧固件按点数读入、忽略尾部填充的行为。0x62 实现按名删除 `Set_Code=5`。0x43 保留占位，0x40 仍按现有格式发状态。手机协议附四种操作及 CRC 字节样例，MQTT §4.1 的保留字段和闭合点差异由 F4 裁决。
- 2026-11-25 用户批准的 256→1024 B 扩容落地。最多一个 PHONE，会话接收池只增加一段 768 B；ALARM 和普通应答保持原容量。Nav 0x61 与 0x0A 共用 1048 B 应答工作区及既有 SPP 按长度预留接口，由 kLink 同步串行用完即交给驱动。定位和写入短暂借用同一工作区末端的 676 B，长回读使用重叠安全搬移。通用解析器 1025 B 拒绝 fixture、流分流回归与冻结摘要已同步。
- 控制台提供 `fence list/get/add/del/enable/log/status/test/profile`。`get` 分四点读取，检测跨批次槽版本变化。测试用的 `add` 接受 3–16 点，40 点记录可经蓝牙导入。`fence test` 单独计算测试点，无指示器副作用。

## 本轮评审修复

| 发现 | 修复与验证 |
|---|---|
| F1、F2、F6 | 区分干净失败与部分提交。每次读取以只读方式打开 cfg NVS，写入或擦除以读写方式打开，每次操作后关闭。不存在的命名空间视为空，首次写入创建。执行写入时在 kLink 持有 `store::WriteGuard`，与恢复出厂和关机保存门控一致。主机后端注入槽写、擦除和 meta 写失败，核对 RAM 数据、健康槽读和重启恢复。 |
| F3 | 控制台按批次或以 16 点上限分配局部缓冲。Nav 0x61 SET、0x62 DEL 保留先前预留的短回复容量，`DeferredHook` 暂停该 Nav 会话以借用解析器帧，不复制整帧。下一次 kLink 的延迟回复轮询执行同一写队列，结束后才回原有的 `01 01` 或 `02 02`。断连取消，名称删除在写队列内部解析目标，以免排在前面的改名或槽复用导致删错。 |
| F4 | GNSS 编译关闭时围栏发布 NoFix。Nav SPP 额度直接使用通用最大帧，RTCM 断言与网页后台 GNSS 遥测访问加编译守卫。保留 Wi-Fi 配置功能进行 GNSS-off 构建。 |
| F5、F8 | 播放成功与报警状态分别跟踪，输出失败立即在下一轮重试，提前刷新，Wi-Fi 报警等级为 2。模块测试验证瞬态失败重试、25 s 刷新、档案掩码、进入优先和 NoFix 恢复。 |
| F7、F9、F10 | 先验证闭合输入再去重，持久化仍最多 40 个点。仅在 16 B 字段末端截断有合法前缀的 UTF-8。增加真实 664/680 B 记录、MQTT 版本前提、删除后陈旧版本、45° 纬度、NVS 限速、Nav 0x0A/0x61 交替、拥塞恢复、Survey 拒绝和 HELLO 变更角色的用例。 |

## Flash 与 RAM

| 项目 | F1 前基线 | 评审前 F1 | 当前 | 相对 F1 前增量 |
|---|---:|---:|---:|---:|
| Flash Code | 1,145,276 B | 1,159,364 B | 1,160,000 B | +14,724 B |
| Flash Data | 308,968 B | 310,472 B | 310,552 B | +1,584 B |
| OTA 镜像 | 1,624,448 B | 1,641,616 B | 1,642,336 B | +17,888 B |
| OTA 槽剩余（容量 1,966,080 B） | 341,632 B（17.38%） | 324,464 B（16.50%） | 323,744 B（16.47%） | |
| DRAM `.data` | 54,649 B | 56,217 B | 56,233 B | +1,584 B |
| DRAM `.bss` | 45,184 B | 45,192 B | 45,192 B | +8 B |
| 静态 DRAM 合计 | 99,833 B | 101,409 B | 101,425 B | +1,592 B |
| IRAM | 115,399 B | 115,399 B | 115,399 B | 0 B |

相对评审前，静态 DRAM 增加 16 B，用于借用 Nav 载荷和播放状态等控制字段。两个解析槽的共享帧区仍为 1328 B，静态帧区仍为 1048 B，RF 应答环各 1312 B，控制台无新增全尺寸静态记录缓冲。用 N3b 实测 43,612 B 减去链接增量，估算最低堆为 **42,020 B**，比 41,984 B 静态目标多 36 B。[N3b 报告](N3b-server-warning.md#L35)

按需开关 NVS 会在操作返回时释放 SDK 的 `NVSHandleSimple` 和 `NVSHandleEntry`，空库的只读启动也不会创建围栏命名空间。填满后仍会常驻 namespace 与页索引，单次操作仍会临时分配句柄，低水位会计入这些分配。实际 BT 最低堆需用 10×40 点记录在 HIL 测量。

### Xtensa 栈帧

`builds/WP-FENCE` 使用 `-DCMAKE_CXX_FLAGS=-fstack-usage` 生成 `.su`。下表为编译器记录的单函数静态帧，评审前数字来自 Neon 的 ELF 检视。

| 路径 | 评审前 | 当前 |
|---|---:|---:|
| 控制台 `fence get` | 784 B | 224 B |
| 控制台 `fence add` | 752 B | 368 B |
| `FenceModule::nav` | 112 B | 80 B |
| `LinkService::pollDeferred` / 围栏完成回调 / `FenceModule::finishNavWrite` | | 64 / 32 / 128 B |
| `FenceModule::submit` / `access` / `drain` / 执行 lambda | 48 / 64 / 32 / 96 B | 48 / 64 / 32 / 96 B |
| `FenceStore::apply` / `writeMeta` | 256 / 128 B | 256 / 128 B |
| 打开、读写及关闭 NVS 的 `read` / `mutate` | | 64 / 64 B |

持久化现在从 kLink 的延迟回复轮询进入，与 `drainRx`、demux、帧解析和路由的深层调用解耦。NVS/Flash 驱动、ISR 和寄存器溢出仍需 HIL HWM 覆盖。

## 验证

| 检查 | 结果 |
|---|---|
| `tools/main_host_check` 普通和 ASan/UBSan（含 LeakSanitizer） | **PASS**，各 240/240，包含更新后的 `fence_check`。 |
| `tools/ci/run_gates.sh --skip-idf --base ac3a830 --prefix WP-FENCE-gates` | **PASS**，33 项。包括全部主机 CTest 普通/ASan 构建、GNSS 全驱动、冻结摘要、clang-format 和 Doxygen 检查。日志见 `builds/WP-FENCE-gates-logs/`。 |
| `. ~/esp/esp-idf/export.sh && IDF_COMPONENT_MANAGER=0 idf.py -B builds/WP-FENCE -DSDKCONFIG=builds/WP-FENCE/sdkconfig build`、`size` | **PASS**。Trace-off 构建也通过。 |
| `builds/WP-FENCE-nognss`，`CONFIG_RTK_GNSS_ENABLE=n`，Wi-Fi 配网开启 | **PASS**，镜像 1,494,112 B。 |
| `python3 -I tools/g7b_check/g7b_check.py --build builds/WP-FENCE` | **FAIL（R7 基线遗留）**。输出与评审前 F1 相同，仍有 11 条非白名单异常/RTTI 符号和 1 条拉入链不符。未引入 `fix/g7b-substr` 的 `844b0d2`。 |
| HIL | **NOT_RUN**。由 Architect 执行。 |

## Architect 的 HIL 清单

- 控制台建三个围栏，重启检查记录、属性、档案与来源。分别在 put 和 delete 写槽后、写 `meta` 前断电，核对快照与版本恢复。
- 用 `fence test` 检查内外。实际定位走入、走出小围栏，记录第二个一致定位至报警的时延、指示器掩码、恢复与失去定位后的输出。无定位时检查 0x40 NoFix。
- 用现有 Nav App 列表、读取、导入、同名替换、0x62 删除，对照控制台和 `src=bt` 日志。与第二 ALARM 会话并存，验证满长传输与 0x0A/0x61 长应答切换。
- 按 N3b 蓝牙、4G 和 TLS 负载运行十个最大记录。记录 heap free/min、kLink/kIo 等任务栈 HWM、NVS 读取次数和最大耗时。确认最低堆 ≥40,960 B、相关任务栈余量 ≥512 B、围栏定位读取 ≤10 次/秒。用 40 点 0x61 SET 跨 NVS 页验证 kLink 栈 HWM，并记录 Nav 应答与 RTCM 的延迟。
