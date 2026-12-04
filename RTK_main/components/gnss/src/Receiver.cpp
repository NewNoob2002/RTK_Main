// Receiver 基类的默认实现（ADR-0012 §2.2）：输出掩码、输出配置、帧归类、帧标签、配置读回。
// 线程安全：是（全部纯函数，无全局可变状态）。ISR 安全：是（不阻塞、不分配）。
// 堆与阻塞：不使用堆、不使用浮点、不阻塞。
#include "gnss/Receiver.hpp"

#include <cstring>
#include <string_view>

#include "FrameTag.hpp"
#include "CatalogEntries.hpp"

namespace gnss {

std::span<const uint8_t> Receiver::navRatesHz(Model /*model*/) const noexcept
{
    return {};
}

/** @brief 返回 App 报文的周期域。 @param msg: 报文。 @param model: 型号。 @retval 静态周期域。 */
std::span<const uint16_t> Receiver::outputPeriodsMs(OutputMsg msg, Model model) const noexcept
{
    const auto *desc = findMsg(catalog(model), outputMsgId(msg));
    return desc == nullptr ? std::span<const uint16_t>{} : desc->periodsMs;
}

std::span<const MsgDesc> Receiver::catalog(Model /*model*/) const noexcept
{
    return {};
}

fw::Status Receiver::buildCatalogOutput(const MsgDesc &desc, uint32_t periodMs, Model model,
                                        const OutputPlan &plan, CmdBuf &out) const noexcept
{
    const auto msg = outputMsgForId(desc.id);
    if (msg == OutputMsg::kNone) {
        return fw::Status::kNotSupported;
    }
    return buildOutput(msg, periodMs, model, plan, out);
}

std::span<const MsgDesc> lg290pCatalog() noexcept
{
    using detail::nmeaMsg;
    static constexpr std::array kCatalog{
        nmeaMsg(outputMsgId(OutputMsg::kGga), "GGA", 1000U, {}),
        nmeaMsg(outputMsgId(OutputMsg::kGst), "GST", 1000U, {}),
        nmeaMsg(outputMsgId(OutputMsg::kRmc), "RMC", 1000U, {}),
        nmeaMsg(outputMsgId(OutputMsg::kGsa), "GSA", 1000U, {}),
        nmeaMsg(outputMsgId(OutputMsg::kGsv), "GSV", 1000U, {}),
        detail::kRtcm1005,
        detail::kRtcm1033,
        detail::kRtcm1074,
        detail::kRtcm1084,
        detail::kRtcm1094,
        detail::kRtcm1124,
    };
    return kCatalog;
}

namespace {

// NMEA 语句结构：'$' + 两位 talker + 3 位语句名 + ','。
constexpr size_t kNmeaTalkerEnd = 3U; // "$xx"
constexpr size_t kNmeaTagLen = 3U;    // "GGA"/"GSV"…
constexpr size_t kNmeaCommaPos = 6U;
constexpr size_t kNmeaHeaderLen = 7U;

/**
 * @brief  判断 NMEA 帧的语句名是否等于 tag
 * @param  frame: 已按 '$' 分流的帧，长度须 ≥ kNmeaHeaderLen（由调用方保证）
 * @param  tag: 3 字节语句名（"GGA"/"GST"…），不在内部做长度检查
 * @retval true: 第 3..5 字节与 tag 相同（大小写敏感）
 * @retval false: 不同
 */
bool tagIs(std::span<const uint8_t> frame, const char *tag) noexcept
{
    return std::memcmp(frame.subspan(kNmeaTalkerEnd, kNmeaTagLen).data(), tag, kNmeaTagLen) == 0;
}

} // namespace

/** @brief 从目录导出 App 报文能力掩码。 @param model: 型号。 @retval OutputMsg 位图。 */
uint32_t Receiver::outputMask(Model model) const noexcept
{
    uint32_t mask = 0U;
    for (const auto &desc : catalog(model)) {
        const auto msg = outputMsgForId(desc.id);
        if (msg != OutputMsg::kNone) {
            mask |= 1U << static_cast<uint8_t>(msg);
        }
    }
    return mask;
}

const Receiver &Receiver::forModel(Model) const noexcept
{
    // 没有型号子类的驱动：型号就是自身（ADR-0012 §2.8）。
    return *this;
}

fw::Status Receiver::buildOutput(OutputMsg, uint32_t, Model, const OutputPlan &,
                                 CmdBuf &) const noexcept
{
    return fw::Status::kNotSupported; // 由具体驱动覆盖（ADR-0012 §2.4）
}

OutputMsg Receiver::classifyFrame(const demux::Decoder &,
                                  std::span<const uint8_t> frame) const noexcept
{
    // 通用 NMEA：忽略 talker（GP/GN/BD…），只按 3 位语句名归类。
    // 厂家私有帧（#SATSINFOA 等）由此处返回 kNone，由对应驱动覆盖后追加。
    if (frame.size() < kNmeaHeaderLen || frame[0] != static_cast<uint8_t>('$') ||
        frame[kNmeaCommaPos] != static_cast<uint8_t>(',')) {
        return OutputMsg::kNone;
    }
    if (tagIs(frame, "GGA")) {
        return OutputMsg::kGga;
    }
    if (tagIs(frame, "GST")) {
        return OutputMsg::kGst;
    }
    if (tagIs(frame, "RMC")) {
        return OutputMsg::kRmc;
    }
    if (tagIs(frame, "GSA")) {
        return OutputMsg::kGsa;
    }
    if (tagIs(frame, "GSV")) {
        return OutputMsg::kGsv;
    }
    return OutputMsg::kNone;
}

size_t Receiver::frameTag(const demux::Decoder &dec, std::span<const uint8_t> frame,
                          std::span<char> out) const noexcept
{
    // 与 main 原 describe_frame() 文本一致：驱动接入后日志不变。
    const std::string_view name{dec.name};
    if (name == "NMEA" && frame.size() > detail::kNmeaTagLen) {
        return detail::tagWithWord(out, "NMEA ", frame, detail::kNmeaTagOffset);
    }
    if (name == "RTCM3" && frame.size() > detail::kRtcmTagOffset + 1U) {
        const uint32_t msg =
            (static_cast<uint32_t>(frame[detail::kRtcmTagOffset]) << detail::kRtcmMsgShift) |
            (static_cast<uint32_t>(frame[detail::kRtcmTagOffset + 1U]) >> detail::kRtcmMsgShift);
        const size_t pos = detail::appendText(out, 0U, "RTCM3 ");
        return detail::appendUint(out, pos, msg & detail::kRtcmMsgMask);
    }
    if (name == "UBX" && frame.size() > detail::kUbxClassOffset + 1U) {
        size_t pos = detail::appendText(out, 0U, "UBX 0x");
        pos = detail::appendHex2(out, pos, frame[detail::kUbxClassOffset]);
        pos = detail::appendText(out, pos, "/0x");
        return detail::appendHex2(out, pos, frame[detail::kUbxClassOffset + 1U]);
    }
    return detail::appendText(out, 0U, name);
}

bool Receiver::saveStep(ConfigStep &out) const noexcept
{
    static_cast<void>(out);
    return false;
}

bool Receiver::factoryResetStep(uint8_t port, const ProbeResult &, ConfigStep &out) const noexcept
{
    static_cast<void>(port);
    static_cast<void>(out);
    return false;
}

bool Receiver::buildFactoryResetProbe(uint8_t, CmdBuf &out) const noexcept
{
    return buildProbe(out);
}

bool Receiver::baudStep(uint8_t port, uint32_t baud, ConfigStep &out) const noexcept
{
    static_cast<void>(port);
    static_cast<void>(baud);
    static_cast<void>(out);
    return false;
}

bool Receiver::modeStep(const ModeRequest &req, uint8_t idx, ConfigStep &out) const noexcept
{
    static_cast<void>(req);
    static_cast<void>(idx);
    static_cast<void>(out);
    return false;
}

bool Receiver::buildReadback(CmdBuf &) const noexcept
{
    return false; // 由具体驱动覆盖（ADR-0012 §2.7）
}

size_t Receiver::matchReadback(const demux::Decoder &, std::span<const uint8_t>,
                               std::span<char>) const noexcept
{
    return 0U; // 由具体驱动覆盖（ADR-0012 §2.7）
}

} // namespace gnss
