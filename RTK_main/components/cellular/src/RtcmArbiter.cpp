// RTCM 来源仲裁实现（ADR-0021 §2.7）。
// 调用方持短锁访问仲裁器，已复制的快照可独立查询；不阻塞，非 ISR。
#include "cellular/RtcmArbiter.hpp"

namespace cellular {

std::optional<uint32_t> RtcmAcceptance::freshAgeMs(uint32_t nowMs) const noexcept
{
    if (!valid || !fresh) {
        return std::nullopt;
    }
    const uint32_t elapsed = nowMs - atMs;
    if (elapsed < kRtcmNtripFreshMs) {
        return elapsed;
    }
    // 跨核发布可能略晚于读任务本轮的取时，只容忍小幅负向偏差并视为 0 ms；
    // 更大的"负值"实为回绕后的陈旧记录，必须判过期。
    constexpr uint32_t kMaxClockSkewMs = 1000U;
    if (atMs - nowMs <= kMaxClockSkewMs) {
        return 0U;
    }
    return std::nullopt;
}

std::optional<RtcmCorrection> RtcmArbiterSnapshot::recentCorrection(uint32_t nowMs) const noexcept
{
    const auto phoneAge = lastPhoneAccepted.freshAgeMs(nowMs);
    const auto ntripAge = lastNtripAccepted.freshAgeMs(nowMs);
    if (ntripAge && (active == RtcmSource::kNtrip || !phoneAge)) {
        return RtcmCorrection{RtcmSource::kNtrip, *ntripAge};
    }
    if (phoneAge) {
        return RtcmCorrection{RtcmSource::kPhone, *phoneAge};
    }
    return std::nullopt;
}

void RtcmArbiter::setMode(RtcmSourceMode mode, uint32_t nowMs) noexcept
{
    mode_ = mode;
    hasPending_ = false;
    if (mode == RtcmSourceMode::kPhone) {
        active_ = RtcmSource::kPhone;
    } else if (mode == RtcmSourceMode::kNtrip) {
        active_ = RtcmSource::kNtrip;
    } else {
        // auto：保留当前来源，由 update() 按 3 s 去抖决定是否切换。
        static_cast<void>(nowMs);
    }
}

RtcmSource RtcmArbiter::desired(uint32_t nowMs) const noexcept
{
    if (mode_ == RtcmSourceMode::kPhone) {
        return RtcmSource::kPhone;
    }
    if (mode_ == RtcmSourceMode::kNtrip) {
        return RtcmSource::kNtrip;
    }
    const bool fresh = ntripEnabled_ && ntripSeen_ && ((nowMs - lastNtripMs_) < kRtcmNtripFreshMs);
    return fresh ? RtcmSource::kNtrip : RtcmSource::kPhone;
}

RtcmSource RtcmArbiter::update(uint32_t nowMs) noexcept
{
    if (mode_ != RtcmSourceMode::kAuto) {
        hasPending_ = false;
        return active_;
    }
    const RtcmSource want = desired(nowMs);
    if (want == active_) {
        hasPending_ = false;
        return active_;
    }
    if (!hasPending_ || (pending_ != want)) {
        pending_ = want;
        pendingSinceMs_ = nowMs;
        hasPending_ = true;
        return active_;
    }
    if ((nowMs - pendingSinceMs_) >= kRtcmSwitchDebounceMs) {
        active_ = want;
        hasPending_ = false;
    }
    return active_;
}

/** @brief 按来源和模式决定是否接收并累计计数。 @param source: 来源。 @param bytes: 长度。 @param baseMode: 基准站状态。 @param nowMs: 毫秒。 @retval 仲裁结果。 */
RtcmSubmitResult RtcmArbiter::submit(RtcmSource source, size_t bytes, bool baseMode,
                                     uint32_t nowMs) noexcept
{
    if (baseMode) {
        ++counters_.modeDrops;
        return RtcmSubmitResult::kMode;
    }
    static_cast<void>(update(nowMs));
    if (source != active_) {
        if (source == RtcmSource::kPhone) {
            ++counters_.phoneDrops;
        } else {
            ++counters_.ntripDrops;
        }
        return RtcmSubmitResult::kSource;
    }
    if (source == RtcmSource::kPhone) {
        ++counters_.phoneBlocks;
        // 单块长度受管道调用方约束，计数按 uint32_t 累加。
        counters_.phoneBytes += static_cast<uint32_t>(bytes);
        lastPhoneAccepted_ = {nowMs, true, true};
    } else {
        ++counters_.ntripBlocks;
        // 单块长度受管道调用方约束，计数按 uint32_t 累加。
        counters_.ntripBytes += static_cast<uint32_t>(bytes);
        lastNtripAccepted_ = {nowMs, true, true};
    }
    return RtcmSubmitResult::kAccept;
}

RtcmArbiterSnapshot RtcmArbiter::snapshot(uint32_t nowMs) noexcept
{
    RtcmArbiterSnapshot out{};
    out.mode = mode_;
    out.active = update(nowMs);
    out.ntripEnabled = ntripEnabled_;
    out.ntripFresh = ntripSeen_ && ((nowMs - lastNtripMs_) < kRtcmNtripFreshMs);
    out.counters = counters_;
    // 周期快照锁存过期状态，避免单调时钟完整回绕后旧帧再次成为新鲜数据。
    lastPhoneAccepted_.fresh = lastPhoneAccepted_.freshAgeMs(nowMs).has_value();
    lastNtripAccepted_.fresh = lastNtripAccepted_.freshAgeMs(nowMs).has_value();
    out.lastPhoneAccepted = lastPhoneAccepted_;
    out.lastNtripAccepted = lastNtripAccepted_;
    if (hasPending_ && (mode_ == RtcmSourceMode::kAuto)) {
        const uint32_t elapsed = nowMs - pendingSinceMs_;
        out.pendingRemainingMs =
            (elapsed >= kRtcmSwitchDebounceMs) ? 0U : (kRtcmSwitchDebounceMs - elapsed);
    }
    return out;
}

const char *rtcmSourceName(RtcmSource source) noexcept
{
    return (source == RtcmSource::kNtrip) ? "ntrip" : "phone";
}

const char *rtcmSourceModeName(RtcmSourceMode mode) noexcept
{
    switch (mode) {
    case RtcmSourceMode::kAuto:
        return "auto";
    case RtcmSourceMode::kPhone:
        return "phone";
    case RtcmSourceMode::kNtrip:
    default:
        return "ntrip";
    }
}

} // namespace cellular
