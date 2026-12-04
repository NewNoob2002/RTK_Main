// GNSS 接收机驱动接口（ADR-0012 §2.2）：按厂家派生的驱动类，替代 ADR-0010 的函数指针方言表；含 OutputPlan.rateHz/buildOutput()（§2.4）与 forModel()（§2.8）。
// 线程安全：是（纯函数；实例为 constinit 静态对象，构造后只读）。ISR 安全：是（不阻塞、不分配）。
// 堆与阻塞：不使用堆、不阻塞；成员函数全部 const noexcept、无可变状态（同输入同字节）。冻结接口（ADR-0012 §3）实现方不得修改；变更须先修订 ADR-0012。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "demux/Decoder.hpp"
#include "fw/Status.hpp"
#include "gnss/Types.hpp"
#include "gnss/Catalog.hpp"

namespace gnss {

inline constexpr size_t kMaxCommand = 160; // 单条命令最大字节（UBX CFG-VALSET 多键约 100 B）

/** 定长命令缓冲；append 失败时不改变内容并返回 false。 */
struct CmdBuf {
    std::array<uint8_t, kMaxCommand> data{};
    size_t len = 0;

    /**
     * @brief  清空缓冲（长度置 0）
     * @note   data 内容不变，只是不再有效
     */
    void clear() noexcept
    {
        len = 0;
    }
    /**
     * @brief  追加一段字节
     * @param  bytes: 追加内容
     * @retval true: 追加成功
     * @retval false: 剩余空间不足，缓冲内容不变
     */
    [[nodiscard]] bool append(std::span<const uint8_t> bytes) noexcept
    {
        if (bytes.size() > (data.size() - len)) {
            return false;
        }
        for (const uint8_t b : bytes) {
            data[len] = b;
            ++len;
        }
        return true;
    }
    /**
     * @brief  追加一段文本（按字节原样写入）
     * @param  text: 追加内容，不要求 NUL 结尾
     * @retval true: 追加成功
     * @retval false: 剩余空间不足，缓冲内容不变
     */
    [[nodiscard]] bool append(std::string_view text) noexcept
    {
        if (text.size() > (data.size() - len)) {
            return false;
        }
        for (const char c : text) {
            data[len] = static_cast<uint8_t>(c);
            ++len;
        }
        return true;
    }
    /**
     * @brief  当前缓冲内容
     * @retval 指向 data[0..len) 的只读视图，len=0 时为空 span
     */
    [[nodiscard]] std::span<const uint8_t> view() const noexcept
    {
        return {data.data(), len};
    }
};

inline constexpr size_t kVersionLen = 40;

/** 探测结果：型号与固件版本文本（NUL 结尾，截断）。 */
struct ProbeResult {
    Model model = Model::kUnknown;
    std::array<char, kVersionLen> fwVersion{};
};

/** 流动站配置参数（ADR-0010 §2.4）。 */
struct RoverConfig {
    uint8_t rateHz = 1;             // 定位输出频率：1/2/5/10/20（驱动把不支持的值向下取到支持值）
    bool gsv = true;                // 是否输出 GSV（卫星表），GSV 与 GGA 同频率或 1 Hz 取较小者
    uint8_t port = 2;               // 模块上连接 ESP32 的串口编号（UM980 COM2；F9P UART1=1）
    uint32_t portBaud = 0;          // 0 = 不改波特率；否则配置末尾切换到此波特率
    bool useConfiguredPort = false; // u-blox 默认保留旧 UART1 脚本，板级调用方显式选择接线口
};

/** 配置步骤默认等待应答时限。 */
inline constexpr uint16_t kStepTimeoutMs = 500;

/** 配置脚本中的一步。 */
struct ConfigStep {
    CmdBuf cmd{};
    bool expectReply = true;             // false：发送后不等待应答，直接进入下一步
    uint16_t timeoutMs = kStepTimeoutMs; // 等待应答时限
    uint32_t switchBaud = 0; // 非 0：本步确认（或无需确认时发送）后，主机 UART 改到此波特率
};

/** 应答判定（原 gnss::Reply；按 CODING-STYLE 规则 4 改名，避免与 core::Reply 重名）。 */
enum class Ack : uint8_t {
    kNone, // 与本步无关的帧
    kAck,  // 本步成功
    kNack, // 本步被模块拒绝
};

/** 基站可配置的 RTCM3 报文编号表（顺序固定，下标用于 ModeRequest::rtcmPeriodMs）。 */
inline constexpr std::array<uint16_t, 12U> kBaseRtcmIds = {
    1005U, 1006U, 1033U, 1230U, 1074U, 1084U, 1094U, 1124U, 1077U, 1087U, 1097U, 1127U,
};
inline constexpr size_t kBaseRtcmCount = kBaseRtcmIds.size();

inline constexpr size_t kCatalogSlotCount = kCatalogNonRtcmCount + kBaseRtcmCount;
inline constexpr size_t kCatalogExtraCount = kCatalogSlotCount - kOutputMsgCount;
static_assert(kCatalogSlotCount <= 32U);

/**
 * 一次输出计划：每类报文的期望周期，0 = 关闭。下标即 OutputMsg 数值。
 * 由 main 根据 NVS gnss/rate、gnss/gsv、gnss/out 生成（ADR-0012 §2.4）。
 */
struct OutputPlan {
    std::array<uint32_t, kOutputMsgCount> periodMs{};
    uint8_t port = 2;               // 模块上接 ESP32 的口号（UM980 COM2；F9P UART1=1）
    uint8_t rateHz = 1;             // 导航频率（u-blox 需要把周期换算成每历元次数）
    bool useConfiguredPort = false; // u-blox 消息键跟随 port

    std::array<uint32_t, kCatalogExtraCount> extraPeriodMs{};
    uint16_t rtcmSlots = 0U;     // 运行中基站需要重配的 RTCM 槽位
    bool catalogManaged = false; // 旧调用者仍可直接构造兼容计划
    bool unlogBestPos = false;   // Controller 在此前请求过 BESTPOSB 时启用显式关闭。
};

/** @brief 把稳定 ID 映射到输出计划与应答掩码位置。 @param id: 报文 ID。 @retval 槽位或 kCatalogSlotCount。 @note 线程/ISR 安全。 */
[[nodiscard]] constexpr size_t catalogSlot(uint16_t id) noexcept
{
    if (id != 0U && id <= kCatalogNonRtcmCount) {
        return id - 1U;
    }
    for (size_t i = 0U; i < kBaseRtcmIds.size(); ++i) {
        if (kBaseRtcmIds[i] == id) {
            return kCatalogNonRtcmCount + i;
        }
    }
    return kCatalogSlotCount;
}

/** @brief 取得输出计划槽位的报文 ID。 @param slot: 槽位。 @retval 稳定 ID，越界返回 0。 @note 线程/ISR 安全。 */
[[nodiscard]] constexpr uint16_t catalogIdAt(size_t slot) noexcept
{
    if (slot < kCatalogNonRtcmCount) {
        return static_cast<uint16_t>(slot + 1U); // 槽位上界为 kCatalogNonRtcmCount。
    }
    return slot < kCatalogSlotCount ? kBaseRtcmIds[slot - kCatalogNonRtcmCount] : 0U;
}

/** @brief 读取计划中报文周期。 @param plan: 输出计划。 @param slot: 槽位。 @retval 毫秒，越界返回 0。 @note 线程/ISR 安全。 */
[[nodiscard]] constexpr uint32_t catalogPlanPeriod(const OutputPlan &plan, size_t slot) noexcept
{
    const auto msg = outputMsgForId(catalogIdAt(slot));
    if (msg != OutputMsg::kNone) {
        return plan.periodMs[static_cast<size_t>(msg)];
    }
    if (slot >= kCatalogSlotCount) {
        return 0U;
    }
    // 保留 8..11 的槽位，跳过 App 类型占用的 12..13，再接 RTCM。
    const size_t appSlots = slot < kCatalogNonRtcmCount ? kLegacyOutputMsgCount : kOutputMsgCount;
    return plan.extraPeriodMs[slot - appSlots];
}

/** 工作模式切换子动作（由上层 WorkMode 状态机分阶段请求）。 */
enum class ModeAction : uint8_t {
    kRover = 0,      // 切到流动站模式并关闭基站 RTCM 输出
    kBasePrep = 1,   // 基站准备：重置旧模式（回 rover）并下发基站 RTCM 报文周期
    kBaseSurvey = 2, // 启动自测平均（survey-in）
    kBaseFixed = 3,  // 固定坐标基站（下发基站 RTCM 报文周期与固定坐标）
};

inline constexpr uint16_t kDefaultSurveySeconds = 20U;
inline constexpr uint16_t kDefaultSurveyAccCm = 150U;

/** 工作模式切换参数（纯数据，由 main 的 WorkMode 生成并交给 Controller::requestMode）。 */
struct ModeRequest {
    ModeAction action = ModeAction::kRover;
    uint8_t port = 2U;
    uint8_t navRateHz = 1U;
    bool useConfiguredPort = true;
    uint16_t surveySeconds = kDefaultSurveySeconds;
    uint16_t surveyAccCm = kDefaultSurveyAccCm;
    int64_t fixLatE9 = 0;
    int64_t fixLonE9 = 0;
    int32_t fixHeightMm = 0;
    std::array<uint32_t, kBaseRtcmCount> rtcmPeriodMs{};
};

/**
 * 接收机驱动基类。实例定义在驱动的 .cpp 内（`constinit` 文件作用域静态对象），地址即身份；
 * 用 receiverFor() 按家族取基准驱动；探测命中后用 forModel() 选对应型号的驱动。
 *
 * 默认实现：outputMask = GGA|RMC|GSA|GSV；buildOutput = kNotSupported；
 * classifyFrame = 通用 NMEA（忽略 talker）；frameTag = 通用 NMEA/RTCM3 标签；
 * buildReadback = false；matchReadback = 0。
 *
 * @note   驱动只负责“字节怎么写、应答怎么认、帧是哪一类”；不做 IO、不计时，时序与重试集中在 gnss::Controller。
 */
class Receiver {
public:
    // ---- 身份 ----
    [[nodiscard]] virtual Family family() const noexcept = 0;
    [[nodiscard]] virtual std::string_view name() const noexcept = 0; // "unicore" 等，诊断用
    /** 本驱动需要额外挂到 UART 分流器上的解码器（NMEA、RTCM3 由 main 固定挂载，按地址去重）。 */
    [[nodiscard]] virtual std::span<const demux::Decoder *const> decoders() const noexcept = 0;
    [[nodiscard]] virtual uint32_t caps(Model model) const noexcept = 0;

    /** @brief 查询手册确认的定位频率。 @param model: 已识别型号。 @retval 静态频率集合，空表示待确认。 @note 线程/ISR 安全。 */
    [[nodiscard]] virtual std::span<const uint8_t> navRatesHz(Model model) const noexcept;

    /** @brief 查询硬件已确认的输出周期。 @param msg: 输出语句。 @param model: 已识别型号。 @retval 静态毫秒集合，0 表示关闭，空表示待确认。 @note 线程/ISR 安全。 */
    [[nodiscard]] virtual std::span<const uint16_t> outputPeriodsMs(OutputMsg msg,
                                                                    Model model) const noexcept;
    /**
     * @brief  探测得到型号后取该型号的驱动（ADR-0012 §2.8）
     * @param  model: matchProbe 给出的型号
     * @retval 型号子类实例；该型号无专门子类时为 *this（默认实现）
     * @note   Controller 在 matchProbe 命中后调用一次，此后一切操作经返回的驱动。
     */
    [[nodiscard]] virtual const Receiver &forModel(Model model) const noexcept;

    // ---- 探测 ----
    /** 生成版本查询命令；返回 false 表示本驱动无法生成（控制器跳过该候选）。 */
    [[nodiscard]] virtual bool buildProbe(CmdBuf &out) const noexcept = 0;
    /** frame 是否为版本查询的应答；是则填 out 并返回 true。dec 为分流器识别出的解码器。 */
    [[nodiscard]] virtual bool matchProbe(const demux::Decoder &dec, std::span<const uint8_t> frame,
                                          ProbeResult &out) const noexcept = 0;

    // ---- 基础配置脚本（流动站模式、RTCM 输入口、波特率） ----
    /**
     * 配置脚本第 index 步（从 0 开始）。index 超出脚本长度返回 false（脚本结束）。
     * 必须是纯函数：同样参数生成同样字节，便于重试与主机测试。
     */
    [[nodiscard]] virtual bool roverStep(size_t index, Model model, const RoverConfig &cfg,
                                         ConfigStep &out) const noexcept = 0;
    /** 判定 frame 是否为 sent（本步已发送的命令）的应答。 */
    [[nodiscard]] virtual Ack classifyReply(const demux::Decoder &dec,
                                            std::span<const uint8_t> frame,
                                            std::span<const uint8_t> sent) const noexcept = 0;

    // ---- 报文输出（ADR-0012 §2.4；基类只给默认与掩码，具体命令由驱动覆盖） ----
    /** @brief 返回型号的静态报文目录。 @param model: 已探测型号。 @retval 可支持的目录项。 @note 线程/ISR 安全。 */
    [[nodiscard]] virtual std::span<const MsgDesc> catalog(Model model) const noexcept;

    /** @brief 生成目录项的模块配置命令。 @param desc: 目录项。 @param periodMs: 周期，0 关闭。 @param model: 型号。 @param plan: 当前端口和导航频率。 @param[out] out: 命令缓冲。 @retval 构建结果。 @note 线程/ISR 安全。 */
    [[nodiscard]] virtual fw::Status buildCatalogOutput(const MsgDesc &desc, uint32_t periodMs,
                                                        Model model, const OutputPlan &plan,
                                                        CmdBuf &out) const noexcept;

    /** 本型号能输出的报文（位 = OutputMsg）。App 订阅与控制台据此拒绝不支持的报文。 */
    [[nodiscard]] virtual uint32_t outputMask(Model model) const noexcept;
    /** 生成“把 msg 设为 periodMs（0 = 关闭）”的一条命令。不支持返回 kNotSupported。 */
    [[nodiscard]] virtual fw::Status buildOutput(OutputMsg msg, uint32_t periodMs, Model model,
                                                 const OutputPlan &plan,
                                                 CmdBuf &out) const noexcept;
    /** 把分流器给出的一帧归类为 OutputMsg；非 App 报文返回 OutputMsg::kNone。 */
    [[nodiscard]] virtual OutputMsg classifyFrame(const demux::Decoder &dec,
                                                  std::span<const uint8_t> frame) const noexcept;
    /** 日志用的短标签（"NMEA GNGGA"、"RTCM3 1005"），写入 out，返回长度（不含 NUL）。 */
    virtual size_t frameTag(const demux::Decoder &dec, std::span<const uint8_t> frame,
                            std::span<char> out) const noexcept;

    /**
     * @brief 生成保存当前配置的步骤。
     * @param out: 命令与应答策略。
     * @retval true 已生成；false 不支持。
     * @note 只读驱动，不阻塞。
     */
    [[nodiscard]] virtual bool saveStep(ConfigStep &out) const noexcept;
    /**
     * @brief 生成恢复出厂的步骤。
     * @param port: 当前连接的接收机端口。
     * @param detected: 接收机当前型号与固件版本。
     * @param out: 命令与复位后波特率。
     * @retval true 已生成；false 不支持。
     * @note 只读驱动，不阻塞。
     */
    [[nodiscard]] virtual bool factoryResetStep(uint8_t port, const ProbeResult &detected,
                                                ConfigStep &out) const noexcept;
    /**
     * @brief 生成复位后的版本探测，必要时先恢复接线口的应答协议。
     * @param port: 当前连接的接收机端口。
     * @param out: 写出的指令。
     * @retval true 已生成；false 不支持。
     * @note 只读驱动，不阻塞。
     */
    [[nodiscard]] virtual bool buildFactoryResetProbe(uint8_t port, CmdBuf &out) const noexcept;
    /**
     * @brief 生成改串口波特率的步骤。
     * @param port: 当前连接的接收机端口。
     * @param baud: 目标波特率。
     * @param out: 命令与切换参数。
     * @retval true 已生成；false 不支持。
     * @note 只读驱动，不阻塞。
     */
    [[nodiscard]] virtual bool baudStep(uint8_t port, uint32_t baud,
                                        ConfigStep &out) const noexcept;
    /**
     * @brief 生成工作模式切换及基站 RTCM 开关的第 idx 步（C5a）。
     * @param req: 模式切换请求与参数。
     * @param idx: 步骤序号（从 0 开始）。
     * @param[out] out: 本步命令与应答策略。
     * @retval true 已生成本步；false idx==0 表示驱动不支持，idx>0 表示脚本结束。
     * @note 只读纯函数，不阻塞，ISR 安全。
     */
    [[nodiscard]] virtual bool modeStep(const ModeRequest &req, uint8_t idx,
                                        ConfigStep &out) const noexcept;

    // ---- 配置读回（ADR-0012 §2.7；基类不支持，由驱动覆盖） ----
    /** 生成查询模块当前配置的命令；不支持返回 false。 */
    [[nodiscard]] virtual bool buildReadback(CmdBuf &out) const noexcept;
    /** frame 是否属于读回结果；是则把一行可读文本写入 out 并返回长度，否则 0。 */
    virtual size_t matchReadback(const demux::Decoder &dec, std::span<const uint8_t> frame,
                                 std::span<char> out) const noexcept;

    // 身份即地址（驱动以 constinit 静态对象存活），与 demux::Decoder 同约定：拷贝/移动一律删除。
    // 删除声明放在 public 段是 clang-tidy modernize-use-equals-delete 的要求（放在任何段行为相同）。
    Receiver(const Receiver &) = delete;
    Receiver &operator=(const Receiver &) = delete;
    Receiver(Receiver &&) = delete;
    Receiver &operator=(Receiver &&) = delete;

protected:
    constexpr Receiver() = default;
    // 非虚、protected：多态只经基类释放是不允许的，驱动对象不会在堆上创建或删除。
    ~Receiver() = default;
};

/**
 * @brief  本次构建启用的驱动表，顺序即探测优先级（Registry.cpp 的 kReceivers 表序）
 * @retval 常量初始化数组的 span；未编译进来的驱动不出现在表中，至少为空 span
 * @note   线程/ISR 安全：是（静态常量表，无运行期状态）；不阻塞
 */
[[nodiscard]] std::span<const Receiver *const> enabledReceivers() noexcept;

/**
 * @brief  按家族取启用的驱动
 * @param  family: 命令方言家族
 * @retval 驱动指针；未启用或未知返回 nullptr，调用方应回落 nullReceiver()
 * @note   线程/ISR 安全：是（只读常量表）；不阻塞
 */
[[nodiscard]] const Receiver *receiverFor(Family family) noexcept;

} // namespace gnss
