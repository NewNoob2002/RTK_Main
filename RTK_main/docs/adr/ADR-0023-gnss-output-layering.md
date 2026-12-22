# ADR-0023：GNSS 输出分层（模块配速、报文目录、原帧多读者输出环、产品能力）

- 状态：**已实施**（O1–O3 已合入 `main`：`7131787`、`5b1eae1`；2026-11-30 v2 并入用户对 §7 Q1–Q4 的答复）
- 日期：2026-11-30
- 修订：ADR-0011 §2 D2/D4/D8、§3.2、§6.2（见 ADR-0011 §13 修订 R1）；ADR-0012 §2.2 `OutputMsg` 固定枚举、§2.4 默认周期来源；ADR-0015 §2.3 `features`；撤销 N2h 的 Nav GST 改写（`CONFIG_RTK_GNSS_REWRITE_NAV_GST`）。
- 不变：协议帧格式与线上字节（0x04/0x05/0x1F/0x21/0x22/0x23 订阅、`02 02` 不支持）；NVS 命名空间 `gnss/*`；ADR-0011 D1（报警器不登记 GNSS 读者）、D3（手机 RTCM 走 RtcmPipe）、D5/D6（reply 反压与 RX 契约）；ADR-0012 驱动类划分与 kOutput 阶段。
- 目标：后续兼容多产品（UM980/CM680/F9P/未来机型、有无 4G/电台/SD/PSRAM），做成类似 SparkFun RTK Everywhere 的可扩展固件；同时为 M1d 内存目标补足余量。

## 1. 背景与证据

### 1.1 用户决策（2026-11-30）

1. 报文速率应通过**配置 GNSS 模块**实现：固件只保存需求速率并下发；模块按设定输出；固件解码后放入缓冲区，有订阅者则通知，订阅者自行判断是否读取并推进各自读指针。产品使用中 NMEA/RTCM 速率偶尔修改，二进制观测在静态存储时修改，其余报文固定速率，因此需要为报文内置默认速率。
2. 撤销“用 BESTPOSB 改写 GST”：模块报文**原帧输出**；OLED 精度源改为 BESTPOSB；Nav App 的精度源由 App 侧按模块类型选择（用户负责与 App 开发对接）。
3. 本 ADR 与 ADR-0011 修订先审后派实现。
4. （v2）一生产多订阅环只有一个：GNSS 输出环，与 SparkFun 一致取 **4 KiB**，**不存二进制原始观测**；静态原始数据对完整性要求高，后续单开缓冲区。
5. （v2）读者上限 4；无电台时设备返回 `"NONE"`，App 如实显示；默认速率参考 SparkFun 各模块配置；控制台与 web 页面的配置同步修改。

### 1.2 SparkFun RTK Everywhere 对照（`Firmware/RTK_Everywhere`）

| 方面 | SparkFun | 本工程现状 |
| --- | --- | --- |
| 速率来源 | 每接收机一张报文表带默认速率（`GNSS_UM980.h:50` `umMessagesNMEA[] = {"GPGGA",0.5}, {"GPGSV",1}…`）；settings 持久（`um980MessageRatesNMEA[]` 首项 254 = 套默认）；开机/模式切换整表下发 | 驱动 `buildOutput()` + `OutputPlan.periodMs[]`（`components/gnss/include/gnss/Receiver.hpp:116`），由 NVS `gnss/rate/gsv/out` 生成；方向一致 |
| 报文集合 | 驱动侧表格，增删报文只改表 | `OutputMsg` 固定枚举 6+1 项（`components/gnss/include/gnss/Types.hpp:38`），加报文要改核心类型 |
| 固件限速 | 无。只在入环前丢 UM 二进制、未启用的流动站 RTCM、caster 模式非 RTCM | `GnssModule::publishAppFrame`（`main/modules/gnss/GnssModuleFrames.cpp:159`）在写侧按 0x04 interval 门控（`push_gates_`） |
| 输出环 | 单环 4 KB（`gnssHandlerBufferSize`），每消费者一个 tail，无订阅过滤；满时裁最慢 tail（`discardRingBufferBytes`） | `app_ring` 4 KB 单读者 + `spp.tx.stream.phone` 4 KB 二级拷贝 |
| 通知 | 任务轮询 | link 每 20 ms 轮询（`main/app/Executors.cpp:131` idleWaitMs=20），io 写环不通知 |
| 原帧 | 原帧 | Nav 订阅 GST 时用 BESTPOSB 改写（`main/modules/bt_link/BtLinkGnss.cpp:295` `rewriteNavGst`） |

SparkFun 的不足（本 ADR 不照搬）：观测二进制与 NMEA 抢同一个环，开日志只能整体放大环；无订阅掩码，所有消费者看到同一条流。

### 1.3 实测（M1d / M1d2，P2 整机，CM680）

- 解码负载取决于模块实际输出量：2 Hz NMEA + BESTPOSB 时 `uart.gnss` hwm 330/1536 B、demux 最大帧 157 B、`gnss.app_ring` hwm 668/4096。过滤放写侧还是读侧不改变解码量；读侧过滤只看记录头（类型 + 长度），O(1)。
- M1d2（`ca0ac15`）Nav 阶段（4G NTRIP 1624L0029 streaming + Nav 卫星页 + 0x11）：最低堆 **40,480 B**，低于 40,960 目标 480 B；`spp.tx.reply.0` hwm 1,048/1312、merge `max_submit` 268（0x11 回复正常发出，`no_space=0`）；`spp.tx.stream.phone` hwm 674/4096。去掉 `stream.phone` 可释放约 4 KB，因此 2B 由“可选”变为“需要”。

### 1.4 相关缺陷

- **电台型号默认值**：`components/link_core/services/DeviceService.cpp:220` `info_.radioType.assign("5002D")`；`setDeviceIdentity`（`main/modules/bt_link/BtLinkModule.cpp:61`）不覆盖电台字段；`main/board/BoardProfile.hpp:12` `Feature` 无电台位。P2 按 PN 无电台，但 App 显示电台型号。同理 `product "E1-Lite"`、`board "UM980"` 为模板默认（product 已被覆盖，board 需核对是否按探测型号覆盖）。
- **GST 改写**：违背“原帧输出”，且只对 Nav 生效，其他订阅者与即时查询看到原句，同一报文两种内容。

## 2. 决策

| ID | 决策 |
| --- | --- |
| G1 | **速率只靠配置模块。** 每条报文的期望周期 = 产品默认表 ⊕ 用户持久化覆盖；在开机、工作模式切换、用户修改时整表下发（ADR-0012 kOutput 阶段）。固件**不为会话订阅动态重配模块、不提高模块速率**。 |
| G2 | **驱动声明报文目录**，取代固定 `OutputMsg` 作为“可输出报文”的唯一来源；`OutputMsg` 保留为 App 协议 msgId 映射（只追加）。 |
| G3 | **原帧输出。** 固件不修改模块发出的任何帧；删除 Nav GST 改写；OLED 精度优先 BESTPOS，无新鲜 BESTPOS 时回退 GST。 |
| G4 | **一次解码、按类入环、写后通知。** kIo 解码后：内部消费者（定位/星表/精度/GGA 上传/质量门）读 Slot 快照；外发报文按类别写入对应输出环，写入后通知已登记读者。 |
| G5 | **唯一的多读者 GNSS 输出环**（4 KiB，与 SparkFun `gnssHandlerBufferSize` 一致；不承载二进制原始观测）：typed 记录、≤4 读者、每读者类型掩码 + 降采样状态；发送方直接从环取数（蓝牙 worker 拉取，去掉 `stream.phone`）。 |
| G6 | **读者侧降采样只服务会话订阅。** 0x04 类 interval 与模块周期相等→直通；更慢→读者按时间戳跳过；更快或模块未开启→见 §3.6。写侧门控 `push_gates_` 删除。 |
| G7 | **产品能力进 board profile**：新增电台、SD、PSRAM（运行时探测）等能力位与产品默认表引用；设备信息按能力填写，无电台时电台型号为 `"NONE"`（App 如实显示）。 |
| G8 | **静态原始观测单独缓冲区**（不进 GNSS 输出环），可复用环模板但语义为单读者、不丢数据； 仅带 SD 的产品分配；优先 PSRAM；满时写者丢弃并计数报警，不裁读者、不静默。 |

## 3. 设计

### 3.1 分层

```text
产品层   board::Profile（能力位、接收机型号候选、默认速率表引用、各环容量）
   │
驱动层   Receiver：报文目录 catalog(model) + buildOutput(desc, periodMs) + classifyFrame → MsgId
   │
计划层   OutputPlan = 目录默认 ⊕ 产品覆盖 ⊕ NVS 用户覆盖  →  kOutput 阶段下发（仅开机/模式/用户修改）
   │
解码层   kIo：UART → Demux → classifyFrame → 内部 Slot（定位、星表、精度、GGA）
   │                                   └→ 外发路由：按 MsgDesc.cls 写 OutRing 实例
输出层   GNSS 输出环[4 KiB，唯一多读者环]：读者 = PHONE 会话（worker 拉取）、未来 TCP/USB/SD-NMEA
         原始观测缓冲区[独立，未来]：唯一读者 SD 任务（仅 kSd 产品）
```

依赖方向自上而下；驱动层不含 IDF/FreeRTOS；OutRing 为 `components/` 下通用模板，不含产品头（沿用 ADR-0011 §2 边界）。

### 3.2 报文目录（G2）

```cpp
namespace gnss {
enum class MsgClass : uint8_t { kNmea, kAsciiLog, kBinary, kRtcm };
struct MsgDesc {
    uint16_t id;                 // 驱动内稳定编号（NVS 按此保存，只追加）
    std::string_view name;       // "GGA"、"SATSINFOA"、"BESTPOSB"、"RANGEB"…
    MsgClass cls;
    uint16_t defaultPeriodMs;    // 0 = 默认关闭；u-blox/LG290P 这类按历元计的驱动在 buildOutput 内换算
    std::span<const uint16_t> periodsMs; // 手册确认可用周期；空 = 待确认
    uint16_t maxFrame;           // 最大帧长，决定可进入的环（> 环容量的报文不得路由进该环）
    uint8_t appType;             // OutputMsg 值；kNone = 不进 App 订阅
    uint8_t sinks;               // 位：kSinkApp / kSinkLog / kSinkInternal
};
// Receiver 新增
[[nodiscard]] virtual std::span<const MsgDesc> catalog(Model model) const noexcept;
}
```

- `outputMask()`、`outputPeriodsMs()`、`navRatesHz()` 由目录派生，保留为兼容包装，逐步删除。
- 产品可覆盖默认周期，覆盖表放产品层，值必须属于 `periodsMs`。
- **默认速率初值参考 SparkFun**（`GNSS_UM980.h:50`、`GNSS_ZED.h:165-181`、`GNSS_LG290P.h:43`）：

| 报文 | UM980 / CM680（秒，Unicore 指令兼容） | ZED-F9P（每 N 历元） | LG290P（每 N 历元，未来） |
| --- | --- | --- | --- |
| GGA | 0.5 | 1 | 1 |
| RMC | 0.5 | 1 | 1 |
| GSA | 0.5 | 1 | 1 |
| GST | 0.5 | 1 | 1 |
| GSV | 1 | 4 | 1 |
| 其余 NMEA（GLL/VTG/ZDA…） | 0 | 0 | 0 |
| 基站 RTCM 1005 / MSM4 1074·1084·1094·1124 / 1033 | 1 / 1 / 10 | 同（按历元换算） | 同 |
| BESTPOSB（内部精度源，本工程特有） | 0.5 | — | — |

  与现状差异：GST 1 s → 0.5 s、GSA 3 s → 0.5 s（GnssOutConfig 当前 `{1, sats, 1, 1, 1, kDefaultGsaRate}`）。SparkFun 定位频率默认 4 Hz、我们 2 Hz（`gnss/rate` 不变）；Unicore 表以秒为单位，与定位频率无关。CM680 无 SATSINFOA/HEADINGA，目录不列。
- NVS `gnss/out` 改为版本化 `{id, periodMs}` 有界表（ADR-0011 §6.2 已定 blob 形式），未列项用默认；旧格式首次启动迁移。
- 目录与 `classifyFrame()` 由同一驱动维护：帧归类结果是 `MsgDesc::id`，App 类型经 `appType` 映射。CM680 的 SATSINFOA/HEADINGA 不在目录中，App 订阅照 ADR-0012 §2.5 回 `02 02`。

### 3.3 原帧输出与精度源（G3）

- 删除 `CONFIG_RTK_GNSS_REWRITE_NAV_GST`、`BtLinkModule::rewriteNavGst`、`nav_gst_subscription_`、`onGstRequest` 包装路由与 `gnss::bestpos::rewriteGst`（`components/gnss/src/BestPosGst.cpp`）；0x21 回到 GnssService 默认路由。
- BESTPOSB 只作内部精度源：`GnssModuleFrames.cpp:56` 已是 `best_pos_acc_mm_ ? best_pos_acc_mm_ : gst_acc_mm_`，OLED 与 `gnssGstAccuracy` Slot 保持；Slot 改名为中性的精度快照（`gnssAccuracy`，含 `source = kBestPos|kGst`），不再暗示来自 GST。
- BESTPOSB 是否外发给 App 由目录 `sinks` 决定（默认不外发；协议无对应 msgId）。

### 3.4 写后通知与读者（G4/G5）

- `OutRing::write()` 成功后，对掩码命中该类型的读者调用各自登记的 `notify(ctx)`；main 组合根把它绑定为 `xTaskNotifyGive(worker)` / 事件组位。通知在锁外执行，每次写最多 N 次，不分配。
- 读者登记：`attach(mask, notifyFn, ctx) → readerId`；会话关闭 `detach`。读者状态：`tail`、`mask`、`per-type lastMs/periodMs`（G6）、`lag/overwritten/skipped` 计数。
- 读取：`peek(readerId) → lease{type, span1, span2}` → 读者复制 → `commit(lease)`。租约只覆盖一次 memcpy，不跨阻塞调用（沿用 ADR-0011 §5 契约）。

### 3.5 满环策略（每实例可配置）

| 实例 | 策略 | 理由 |
| --- | --- | --- |
| GNSS 输出环（4 KiB） | **裁最慢读者**：写入空间不足时，把落后最多的读者 tail 推进到下一条记录边界并计 `overwritten`；不影响其他读者。现有“按优先级淘汰、GGA 最后”保留为同一裁剪步骤中的选择规则（跳过非 GGA 记录先行） | 实时数据，旧句无价值；一个慢读者（未来 SD-NMEA/TCP）不能拖住蓝牙 |
| 原始观测缓冲区（未来，独立） | **写者丢弃 + 计数 + 告警**，不移动读者 | 观测数据缺历元即数据缺口，必须可见 |

### 3.6 会话订阅 interval（G6）

**“订阅者”指设备内的环读者**：蓝牙 PHONE 会话（代表手机 App）、未来 SD-NMEA、TCP/USB 透传。4G NTRIP 的 GGA 上传、OLED、0x0A 星表是内部消费者，读 Slot 快照，不是环读者。只有蓝牙读者背后有协议订阅（App 用 0x04/0x21 等帧带 interval），所以下表中的 `01 01` / `02 02` 都是**设备经蓝牙回给手机 App** 的订阅应答；SD/TCP 等内部读者没有应答，只按掩码在模块速率下读取（需要更慢时同样读者侧跳帧）。

设模块周期 `Pm`（来自已应用的 OutputPlan），订阅周期 `Ps`：

| 情况 | 行为 |
| --- | --- |
| 报文不在目录或模块未开启（`Pm = 0`） | 回 `02 02`，不记订阅（ADR-0012 §2.5 不变） |
| `Ps == Pm` | 直通，读者不记时间 |
| `Ps > Pm` | 读者按 `lastMs + Ps - Pm/2` 到期判断，未到期 commit 跳过、计 `skipped`；半周期容差避免抖动漏帧 |
| `Ps < Pm` | 回 App `01 01`，按模块周期输出；不提高模块速率（用户 2026-11-30 同意） |

跳帧在读者侧、只读记录头，开销 O(1)。GGA 质量门（Q1 `ggaAllowed()`）同样在读者侧判断。

### 3.7 蓝牙 worker 直接拉取（去掉 `stream.phone`）

- `spp_server`（C）不依赖 C++：组合根为 PHONE 会话登记 C 回调 `size_t (*pull)(void *ctx, uint8_t *dst, size_t cap)`；worker 在 reply 队列空且在途未满时调用，回调在 C++ 侧完成 peek→过滤→memcpy 到 `merge_buf`（1024 B）→commit。
- 单条记录 > `merge_buf` 时（最长 GSV/GST 远小于 1024；SATSINFOA 4 KB 已在写侧因超环容量拒绝），回调分块：保持租约直到整条拷完，分块间不让出（同一 worker 任务内连续 `esp_spp_write`，受在途 ≤4 约束；不满足时 cancel 租约下一轮重来，不发半条）。
- link 任务不再 drain GNSS 流（`BtLinkModule::drainGnssStream` 删除），只负责订阅状态、协议与 RTCM；worker 由环通知唤醒。
- reply 优先级、在途上限、CLOSE 处理沿用 ADR-0011 §4。

### 3.8 产品能力与设备信息（G7）

- `Feature` 追加：`kRadio`、`kSd`；PSRAM 不进静态表，启动时 `esp_psram_is_initialized()` 探测后记入运行时能力。
- `Profile` 追加：`radioModel`（`std::string_view`，无电台为 `"NONE"`）、`gnssDefaults`（产品默认周期覆盖表）、`ringBytes{app, log}`。
- `DeviceService` 构造不再写任何产品默认值（删除 `DeviceService.cpp:217-220` 的 E1-Lite/UM980/5002D）；`setDeviceIdentity` 按 profile 与探测结果填写 product/hwVer/board/radioType；无电台 radioType = `"NONE"`、radioFw 空串。
- 0x0014（`ConfigService` `kIdRadio`）：无 `kRadio` 时回 `02 02`（不支持），不再返回占位配置；App 以 0x01 的 `"NONE"` 显示。

### 3.9 原始观测缓冲区（G8，未来 K6）

独立于 GNSS 输出环；可复用环模板代码，容量由产品层给出（建议 16–32 KiB，PSRAM 优先，无 PSRAM 时需重新评估内部堆门槛）；仅 `kSd` 产品、记录开始时分配，停止且读者静止后释放。目录中 `cls = kBinary, sinks = kSinkLog` 的报文（RANGEB/OBSVM/RAWX…）只路由到此缓冲区，GNSS 输出环永不承载二进制原始数据。只存 NMEA 的产品不建该缓冲区，SD 作为 GNSS 输出环读者。

### 3.10 控制台与 web 配置同步

所有入口共用同一校验与持久化（ADR-0018 设置服务 → `gnss/out` v2 → kOutput 下发）：

- **设置键**：现有 `gnss.rate`、`gnss.out.<msg>`（`main/app/SettingsBackend.cpp:379/420`，仅 6 类 App 报文）改为按目录生成：`gnss.out.<name>` 对目录每项一个键，值为周期（秒，或驱动声明的单位文本），`0` 关闭，`default` 恢复默认；不支持的报文不注册键。
- **控制台**：`gnss out` 列出目录（名称、类别、当前/默认周期、可选周期、是否已应用）；`gnss out <name> <period|0|default>`、`gnss out defaults`；`gnss rate` 不变。
- **web**（`main/web/ui/app.js` 当前写死 `gnss.rate`/`gnss.out.*`）：新增目录查询接口，页面按返回的报文表动态生成行与下拉选项，换模块无需改页面；保存走同一设置事务，返回“已应用/不支持/失败”逐项结果。
- 三个入口（控制台、web、手机 0x0D 未来扩展）写的都是持久默认；手机 0x04 类订阅仍是会话级，不写 NVS（ADR-0011 §6.2 不变）。

## 4. 内存影响（相对 `ca0ac15`）

| 项 | 变化 |
| --- | --- |
| `spp.tx.stream.phone` | −4096 B（boot arena） |
| OutRing 读者状态 | +≈64 B/读者 |
| 删除 GST 改写 scratch（`tx_frame_scratch_` 中 GST 用途） | 视复用情况 0～256 B |
| 预期 Nav 场景最低堆 | 40,480 → ≈44,500 B（待 HIL） |

## 5. 实施拆分（审过后逐张下卡）

| 卡 | 内容 | 依赖 |
| --- | --- | --- |
| O1 | G3 原帧 + G7 产品能力/电台字段（小卡，可先做） | 无 |
| O2 | G5/G6 + ADR-0011 R1：OutRing 多读者、写后通知、worker 拉取、删 `stream.phone` 与 `push_gates_`；HIL 复测 A–C + Nav 阶段，门槛最低堆 ≥ 40,960 B | O1 不强依赖 |
| O3 | G1/G2/§3.10：驱动报文目录、SparkFun 参考默认表、`gnss/out` v2 迁移；UM980/CM680/F9P 三驱动；控制台 + web 同步改为目录驱动 | O2 |
| O4 | G8 原始观测独立缓冲区 + SD（K6） | 硬件事实（SD 引脚、观测命令） |

## 6. 风险

- worker 拉取把 GNSS 过滤逻辑带进 spp_worker 任务上下文：回调必须无阻塞、无日志格式化（trace 走 `fw::trace`），worker 栈 2048 需复测（当前 hwm 余量 1568）。
- 裁最慢读者改变现有 `overwritten` 语义，host 测试需覆盖多读者裁剪 + GGA 优先保留。
- 报文目录迁移触及 NVS `gnss/out` 格式，必须有旧格式迁移与回滚测试。

## 7. 已决问题（用户 2026-11-30）

| Q | 决定 |
| --- | --- |
| Q1 | GNSS 输出环读者上限 4 |
| Q2 | 订阅周期快于模块周期：回 App `01 01`，按模块速率输出（§3.6 说明订阅者与应答对象） |
| Q3 | 无电台：设备返回 `"NONE"`，App 如实显示；0x0014 回 `02 02` |
| Q4 | 默认速率参考 SparkFun 各模块配置（§3.2 表）；控制台与 web 同步修改（§3.10） |
| Q5 | 一生产多订阅环只有 GNSS 输出环，4 KiB，不存二进制原始数据；静态原始数据后续独立缓冲区 |

## 8. 需要 Nav App 配合的改动（由用户转达）

1. 精度显示按接收机型号选源：CM680 机型读 BESTPOS 派生精度（如需由设备转发，需要协议新增 msgId，另议），UM980 读 GST。固件撤销 GST 改写后，CM680 上 0x21 返回的是模块原始 GST。
2. 无电台机型：0x01 电台型号返回 `"NONE"`，App 如实显示；0x0014 回 `02 02` 时电台设置页显示不支持或隐藏。
4. 默认速率变化后（GSA 3 s → 0.5 s、GST 1 s → 0.5 s），App 若以订阅 interval 自行节流不受影响；若依赖固定 3 s GSA 需知悉。
3. 订阅不支持的报文（CM680 的 0x05 SATSINFOA、0x1F HEADINGA）会收到 `02 02`，App 应据此隐藏对应界面而不是重试。

## 9. 修订记录

- 2026-12-22（栈与缓冲余量加固）：`CONFIG_RTK_GNSS_APP_RING_BYTES` 默认值由 3072 B 恢复至 4096 B（对齐 §2 G5 设计值），`GnssModule::kUartRxBufBytes` 由 1536 B 扩至 2048 B，`SPP_SERVER_BOOT_REPLY_CAPACITY` 由 1312 B 扩至 1536 B，`AppContext::kIoStackBytes` 由 3072 B 扩至 3584 B，提升 5 Hz 多星座与大包应答并发余量。
