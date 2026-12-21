// 外置报警器状态快照的纯函数：手机 0x45 定长编码、生效参数选择与快照比较（SPK1，docs/protocol/phone_protocol.md“SPK1 外置报警器状态（0x45）”）。
// 无堆、无阻塞、无全局状态，线程/ISR 安全；由 kLink（0x45）、存储与设置后端（生效参数）共用，主机可测。
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <tuple>

#include "def/LinkDef.hpp"
#include "DevProtoAlarmV2.h"

namespace app::speaker_status {

inline constexpr uint16_t kPhoneMsgId = 0x45U;
inline constexpr size_t kPhoneBytes = 64U;
inline constexpr size_t kPhoneV2Bytes = 96U;
inline constexpr uint8_t kPhoneVersion = 1U;
inline constexpr uint8_t kPhoneV2Version = 2U;
inline constexpr size_t kIdentBytes = 16U;
inline constexpr size_t kHelloExtVerOfs = SPK_HELLO_LEN;
inline constexpr size_t kHelloExtFlagsOfs = SPK_HELLO_LEN + 1U;
inline constexpr size_t kHelloExtPnOfs = SPK_HELLO_LEN + 2U;
inline constexpr size_t kHelloExtHwOfs = SPK_HELLO_LEN + 18U;
inline constexpr size_t kHelloExtBytes = SPK_HELLO_LEN + 34U;
inline constexpr uint8_t kHelloExtVer = 1U;
inline constexpr uint8_t kIdentFlagProvisioned = 1U << 0U;
inline constexpr uint16_t kAgeUnknown = 0xFFFFU;
inline constexpr uint16_t kAgeMax = 0xFFFEU;
inline constexpr uint32_t kMsPerSecond = 1000U;
inline constexpr uint16_t kByteMask = 0xFFU;
inline constexpr unsigned kByteBits = 8U;

// 0x45 应答字段偏移（与 phone_protocol.md 0x45 表一致）。
inline constexpr size_t kOfsVersion = 0U;
inline constexpr size_t kOfsLink = 1U;
inline constexpr size_t kOfsBattery = 2U;
inline constexpr size_t kOfsLocalState = 3U;
inline constexpr size_t kOfsPowerFlags = 4U;
inline constexpr size_t kOfsProto = 5U;
inline constexpr size_t kOfsCaps = 6U;
inline constexpr size_t kOfsTones = 8U;
inline constexpr size_t kOfsParamsSrc = 9U;
inline constexpr size_t kOfsMac = 10U;
inline constexpr size_t kOfsFw = 16U;
inline constexpr size_t kOfsSerial = 28U;
inline constexpr size_t kOfsParams = 44U;
inline constexpr size_t kOfsIdentFlags = 59U; // v2：复用 0xB3 保留末字节，bit0 = provisioned
inline constexpr size_t kOfsLevel = 60U;
inline constexpr size_t kOfsSound = 61U;
inline constexpr size_t kOfsHeartbeatAge = 62U;
inline constexpr size_t kOfsPn = 64U;
inline constexpr size_t kOfsHw = 80U;

inline constexpr size_t kParamsReservedOfs = 11U;
inline constexpr size_t kHelloExtTotalBytes = 70U;
static_assert(kOfsMac + core::kAddrLen == kOfsFw);
static_assert(kOfsFw + SPK_FW_LEN == kOfsSerial);
static_assert(kOfsSerial + std::tuple_size_v<decltype(SpeakerSnapshot::serial)> == kOfsParams);
static_assert(kOfsParams + SPK_PARAMS_LEN == kOfsLevel);
static_assert(kOfsIdentFlags >= kOfsParams + kParamsReservedOfs &&
              kOfsIdentFlags < kOfsParams + SPK_PARAMS_LEN);
static_assert(kOfsHeartbeatAge + sizeof(uint16_t) == kPhoneBytes);
static_assert(kPhoneBytes == kOfsPn);
static_assert(kOfsPn + kIdentBytes == kOfsHw);
static_assert(kOfsHw + kIdentBytes == kPhoneV2Bytes);
static_assert(kHelloExtBytes == kHelloExtTotalBytes);

using PhoneReply = std::array<uint8_t, kPhoneBytes>;
using PhoneReplyV2 = std::array<uint8_t, kPhoneV2Bytes>;

/** @brief 0xB1 HELLO 70 B 尾部扩展解析结果（SPK3）。 */
struct HelloExt {
    bool provisioned = false;
    std::array<char, kIdentBytes> pn{};
    std::array<char, kIdentBytes> hw{};
};

/**
 * @brief 从 0xB1 HELLO 原始载荷解析 SPK3 尾部扩展（不修改冻结的 DevProtoAlarmV2.h）。
 * @param payload: 原始帧载荷（兼容 36 B 旧帧及 >70 B 后续扩展）。
 * @param[out] out: 成功时写入扩展字段，失败时清零。
 * @retval true 载荷 ≥70 B 且 ext_ver ≥1；false 旧格式、版本为 0 或长度不足。
 */
[[nodiscard]] inline bool decodeHelloExt(std::span<const uint8_t> payload, HelloExt &out) noexcept
{
    out = {};
    if (payload.size() < kHelloExtBytes || payload[kHelloExtVerOfs] < kHelloExtVer) {
        return false;
    }
    out.provisioned = (payload[kHelloExtFlagsOfs] & kIdentFlagProvisioned) != 0U;
    for (size_t i = 0; i < kIdentBytes; ++i) {
        out.pn[i] = static_cast<char>(payload[kHelloExtPnOfs + i]);
        out.hw[i] = static_cast<char>(payload[kHelloExtHwOfs + i]);
    }
    return true;
}

/** @brief 小端写入 u16。 @param out: 应答。 @param offset: 字段偏移（编译期常量，已由 static_assert 校验在界内）。 @param value: 值。 */
inline void putU16(PhoneReply &out, size_t offset, uint16_t value) noexcept
{
    out[offset] = static_cast<uint8_t>(value & kByteMask);                     // 低字节，0..255。
    out[offset + 1U] = static_cast<uint8_t>((value >> kByteBits) & kByteMask); // 高字节，0..255。
}

/**
 * @brief 最近一次心跳距今秒数。
 * @param snap: 喇叭快照。
 * @param nowMs: 当前单调毫秒（与 heartbeatMs 同一时基，回绕按无符号差处理）。
 * @retval 秒数，封顶 kAgeMax；离线或本次在线未收到心跳为 kAgeUnknown。
 */
[[nodiscard]] inline uint16_t heartbeatAgeS(const SpeakerSnapshot &snap, uint32_t nowMs) noexcept
{
    const bool online = snap.link == SpeakerLink::kOnlineV1 || snap.link == SpeakerLink::kOnlineV2;
    if (!online || !snap.heartbeatValid) {
        return kAgeUnknown;
    }
    const uint32_t seconds = (nowMs - snap.heartbeatMs) / kMsPerSecond;
    // 已封顶到 kAgeMax（0xFFFE），转 uint16_t 不丢值。
    return static_cast<uint16_t>(std::min<uint32_t>(seconds, kAgeMax));
}

/**
 * @brief 按 phone_protocol.md 0x45 布局编码 64 B 查询应答（小端）。
 * @param snap: 喇叭快照。
 * @param nowMs: 当前单调毫秒，用于 @62 心跳间隔。
 * @retval 64 B 应答载荷。
 */
[[nodiscard]] inline PhoneReply encodePhone(const SpeakerSnapshot &snap, uint32_t nowMs) noexcept
{
    PhoneReply out{};
    out[kOfsVersion] = kPhoneVersion;
    out[kOfsLink] = static_cast<uint8_t>(snap.link); // 枚举底层类型即 uint8_t。
    out[kOfsBattery] = snap.battery;
    out[kOfsLocalState] = snap.localState;
    out[kOfsPowerFlags] = snap.powerFlags;
    out[kOfsProto] = snap.proto;
    putU16(out, kOfsCaps, snap.caps);
    out[kOfsTones] = snap.tones;
    out[kOfsParamsSrc] = static_cast<uint8_t>(snap.paramsSrc); // 枚举底层类型即 uint8_t。
    std::ranges::copy(snap.mac.bytes, std::span{out}.subspan(kOfsMac).begin());
    for (size_t i = 0; i < SPK_FW_LEN; ++i) {
        out[kOfsFw + i] = static_cast<uint8_t>(snap.fw[i]); // char 按位转为字节，不改值。
    }
    for (size_t i = 0; i < snap.serial.size(); ++i) {
        out[kOfsSerial + i] = static_cast<uint8_t>(snap.serial[i]); // char 按位转为字节，不改值。
    }
    std::array<uint8_t, SPK_PARAMS_LEN> params{};
    if (spk_encode_params(&snap.params, params.data(), params.size()) == SPK_PARAMS_LEN) {
        std::ranges::copy(params, std::span{out}.subspan(kOfsParams).begin());
    }
    out[kOfsLevel] = snap.level;
    out[kOfsSound] = snap.sound;
    putU16(out, kOfsHeartbeatAge, heartbeatAgeS(snap, nowMs));
    return out;
}

/**
 * @brief 按 phone_protocol.md 0x45 v2 布局编码 96 B 查询应答（SPK3）。
 * @param snap: 喇叭快照。
 * @param nowMs: 当前单调毫秒，用于 @62 心跳间隔。
 * @retval 96 B 应答载荷（@0 = 2，@59 bit0 = provisioned，@64 PN[16]，@80 HW[16]）。
 */
[[nodiscard]] inline PhoneReplyV2 encodePhoneV2(const SpeakerSnapshot &snap,
                                                uint32_t nowMs) noexcept
{
    PhoneReplyV2 out{};
    const PhoneReply v1 = encodePhone(snap, nowMs);
    std::ranges::copy(v1, out.begin());
    out[kOfsVersion] = kPhoneV2Version;
    out[kOfsIdentFlags] = (snap.identValid && snap.provisioned) ? kIdentFlagProvisioned : 0U;
    for (size_t i = 0; i < kIdentBytes; ++i) {
        out[kOfsPn + i] = static_cast<uint8_t>(snap.pn[i]); // char 按位转为字节，不改值。
        out[kOfsHw + i] = static_cast<uint8_t>(snap.hw[i]); // char 按位转为字节，不改值。
    }
    return out;
}

/**
 * @brief 选出当前生效的 0xB3 参数（参数权威见 alarm_protocol.md §4.5）。
 * @param explicitSet: P2 是否显式设置过（NVS alarm/spk 记录存在）。
 * @param p2: P2 保存的参数（未显式设置时为协议默认值）。
 * @param snap: 喇叭快照（回读值在 paramsSrc == kSpeaker 时有效）。
 * @retval 显式设置时为 P2 值；否则有回读用回读值，没有则用 P2 值（协议默认）。
 */
[[nodiscard]] inline spk_params_t effectiveParams(bool explicitSet, const spk_params_t &p2,
                                                  const SpeakerSnapshot &snap) noexcept
{
    if (!explicitSet && snap.paramsSrc == SpeakerParamsSrc::kSpeaker) {
        return snap.params;
    }
    return p2;
}

/**
 * @brief 两份 0xB3 参数逐字段是否相同（C 结构体含填充，不能整体比较内存）。
 * @param a: 参数 a。 @param b: 参数 b。
 * @retval true 编码后 16 B 完全相同。
 */
[[nodiscard]] inline bool sameParams(const spk_params_t &a, const spk_params_t &b) noexcept
{
    std::array<uint8_t, SPK_PARAMS_LEN> x{};
    std::array<uint8_t, SPK_PARAMS_LEN> y{};
    return spk_encode_params(&a, x.data(), x.size()) == SPK_PARAMS_LEN &&
           spk_encode_params(&b, y.data(), y.size()) == SPK_PARAMS_LEN && x == y;
}

/**
 * @brief 两份快照是否相同，用于只在变化时写数据中心。
 * @param a: 快照 a。 @param b: 快照 b。
 * @retval true 全部字段相同。
 */
[[nodiscard]] inline bool sameSnapshot(const SpeakerSnapshot &a, const SpeakerSnapshot &b) noexcept
{
    return a.link == b.link && a.mac == b.mac && a.proto == b.proto && a.caps == b.caps &&
           a.tones == b.tones && a.fw == b.fw && a.serial == b.serial && a.pn == b.pn &&
           a.hw == b.hw && a.identValid == b.identValid && a.provisioned == b.provisioned &&
           a.battery == b.battery && a.localState == b.localState && a.powerFlags == b.powerFlags &&
           a.heartbeatValid == b.heartbeatValid && a.heartbeatMs == b.heartbeatMs &&
           a.paramsSrc == b.paramsSrc && a.level == b.level && a.sound == b.sound &&
           sameParams(a.params, b.params);
}

} // namespace app::speaker_status
