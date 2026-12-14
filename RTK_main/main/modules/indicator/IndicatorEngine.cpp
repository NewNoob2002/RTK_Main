// 定义预置节奏并按绝对时间计算各路输出。
// 纯 C++，无平台调用或堆分配；调用方串行化引擎访问。
#include "modules/indicator/IndicatorEngine.hpp"

#include "def/OledAlarm.hpp"

namespace app::indicator {
namespace {

constexpr uint16_t kShortMs = 100U;
constexpr uint16_t kFenceFastMs = 100U;
constexpr uint16_t kFenceSlowMs = 500U;
constexpr uint16_t kPrecisionPeriodMs = 3000U;
constexpr uint16_t kLowBatteryPeriodMs = 30000U;
constexpr uint16_t kShutdownMs = 800U;
constexpr uint16_t kLocateStepMs = 200U;
constexpr uint32_t kLocateDurationMs = 6U * kLocateStepMs;
constexpr uint8_t kNetLostPriority = 1U;
constexpr uint8_t kBatteryPriority = 2U;
constexpr uint8_t kPrecisionPriority = 3U;
// 服务器报警低于本地围栏、高于精度丢失与低电（2026-12-01 用户决定）。
constexpr uint8_t kServerWarningPriority = 4U;
constexpr uint8_t kExitPriority = 5U;
constexpr uint8_t kEnterPriority = 6U;
constexpr uint8_t kShutdownPriority = 7U;

constexpr TrackSpec kFast{kFenceFastMs, kFenceFastMs, 0U, 1U, true};
constexpr TrackSpec kSlow{kFenceSlowMs, kFenceSlowMs, 0U, 1U, true};
constexpr TrackSpec kSteady{kShortMs, 0U, 0U, 1U, true};
constexpr TrackSpec kLocate{kLocateStepMs, kLocateStepMs, 0U, 1U, true};
constexpr std::array kDefaults{
    PatternSpec{kFast, kFast, kFast, oled::kAlarmFlashDurationMs, kEnterPriority},
    PatternSpec{kSlow, kSlow, kSlow, oled::kAlarmFlashDurationMs, kExitPriority},
    PatternSpec{.led = kSteady,
                .beep = {kShortMs, kShortMs, kPrecisionPeriodMs - 4U * kShortMs, 2U, true},
                .priority = kPrecisionPriority},
    PatternSpec{.beep = {kShortMs, kShortMs, kLowBatteryPeriodMs - 2U * kShortMs, 1U, true},
                .priority = kBatteryPriority},
    PatternSpec{.beep = kSteady, .durationMs = kShortMs, .priority = kDiagnosticPriority},
    PatternSpec{.beep = {kShutdownMs, 0U, 0U, 1U, true},
                .durationMs = kShutdownMs,
                .priority = kShutdownPriority},
    PatternSpec{kLocate, kLocate, kLocate, kLocateDurationMs, kDiagnosticPriority},
    // 与旧版 P2_V3.1 一致：三路同步 500 ms 交替，直到收到 "2"；另加 10 min 安全超时（kMaxDurationMs）。
    PatternSpec{kSlow, kSlow, kSlow, kMaxDurationMs, kServerWarningPriority},
    PatternSpec{.led = {1000U, 1000U, 0U, 1U, true},
                .beep = {kShortMs, kShortMs, 5000U - 4U * kShortMs, 2U, true},
                .durationMs = 0U,
                .priority = kNetLostPriority},
};
// 预置 PatternId 与表顺序一致，底层值拓宽为 size_t。
static_assert(kDefaults.size() == static_cast<size_t>(PatternId::kCustom));

/**
 * @brief 将更早的截止时刻合并进当前帧
 * @param deadlineMs: 非零的绝对截止时刻
 * @param[in,out] frame: 累计的输出及截止时刻
 */
void schedule(uint64_t deadlineMs, Frame &frame) noexcept
{
    if (frame.nextMs == 0U || deadlineMs < frame.nextMs) {
        frame.nextMs = deadlineMs;
    }
}

/**
 * @brief 判断脉冲时间是否取允许的离散范围
 * @param ms: 待校验的毫秒数
 * @retval true 取 0 或处于有效区间
 * @retval false 落在无效区间
 */
bool validPulse(uint16_t ms) noexcept
{
    return ms == 0U || (ms >= kMinPulseMs && ms <= kMaxPulseMs);
}

} // namespace

const PatternSpec *defaultPattern(PatternId id) noexcept
{
    // 底层值可无损拓宽，越界和诊断编号均不读取表。
    const auto index = static_cast<size_t>(id);
    return index < kDefaults.size() ? &kDefaults[index] : nullptr;
}

PatternError validate(const PatternSpec &spec) noexcept
{
    if (spec.durationMs > kMaxDurationMs) {
        return PatternError::kDurationMs;
    }
    for (size_t i = 0U; i < kTracks.size(); ++i) {
        const auto &track = spec.*kTracks[i];
        if (!validPulse(track.onMs)) {
            return PatternError::kOnMs;
        }
        if (!validPulse(track.offMs)) {
            return PatternError::kOffMs;
        }
        if (track.burst == 0U || track.burst > kMaxBurst) {
            return PatternError::kBurst;
        }
        if (track.gapMs > kMaxGapMs) {
            return PatternError::kGapMs;
        }
        const uint16_t capMs = kOnLimitMs[i];
        if (track.enabled && track.onMs != 0U && track.offMs == 0U && capMs != 0U &&
            (spec.durationMs == 0U || spec.durationMs > capMs)) {
            return PatternError::kSteadyLimit;
        }
    }
    return PatternError::kOk;
}

void IndicatorEngine::configure(Mask available) noexcept
{
    available_ = available & kAll;
}

fw::Status IndicatorEngine::enqueue(uint64_t nowMs, Source source, const PatternSpec &spec,
                                    PatternId label) noexcept
{
    if (validate(spec) != PatternError::kOk) {
        return fw::Status::kInvalidArg;
    }
    Mask mask = 0U;
    for (size_t i = 0U; i < kTracks.size(); ++i) {
        if ((spec.*kTracks[i]).enabled) {
            mask |= bit(kOutputs[i]);
        }
    }
    expire(nowMs);
    stop(source);
    mask &= available_;
    if (mask == 0U) {
        return fw::Status::kOk;
    }
    if (count_ == requests_.size()) {
        ++rejected_;
        return fw::Status::kNoSpace;
    }
    requests_[count_] = {nowMs, spec, {source, label, spec.priority, mask}};
    ++count_;
    return fw::Status::kOk;
}

void IndicatorEngine::stop(Source source) noexcept
{
    auto kept = size_t{0U};
    for (size_t i = 0U; i < count_; ++i) {
        if (requests_[i].info.source != source) {
            requests_[kept] = requests_[i];
            ++kept;
        }
    }
    count_ = kept;
}

void IndicatorEngine::clearRequests() noexcept
{
    count_ = 0U;
}

void IndicatorEngine::stopAll() noexcept
{
    clearRequests();
    on_ = 0U;
    onLimitMs_.fill(0U);
    offUntilMs_.fill(0U);
}

void IndicatorEngine::expire(uint64_t nowMs) noexcept
{
    auto kept = size_t{0U};
    for (size_t i = 0U; i < count_; ++i) {
        const Request &request = requests_[i];
        if (request.spec.durationMs == 0U || nowMs - request.startMs < request.spec.durationMs) {
            requests_[kept] = request;
            ++kept;
        }
    }
    count_ = kept;
}

const IndicatorEngine::Request *IndicatorEngine::winner(Mask mask) const noexcept
{
    const Request *selected = nullptr;
    for (size_t i = 0U; i < count_; ++i) {
        const Request &request = requests_[i];
        if ((request.info.mask & mask) != 0U &&
            (selected == nullptr || request.info.priority >= selected->info.priority)) {
            selected = &request;
        }
    }
    return selected;
}

bool IndicatorEngine::requestedOn(const Request &request, size_t channel, uint64_t nowMs,
                                  Frame &frame) noexcept
{
    const auto &track = request.spec.*kTracks[channel];
    if (track.onMs == 0U || track.offMs == 0U) {
        return track.onMs != 0U; // 常灭和常亮只由仲裁、总时长和导通保护改变。
    }
    const uint32_t pulseMs = uint32_t{track.onMs} + track.offMs;
    const uint32_t groupMs = pulseMs * track.burst;
    const uint32_t cycleMs = groupMs + track.gapMs;
    // 余数小于已校验的单组周期（最多 140000 ms），窄化安全。
    const auto phaseMs = static_cast<uint32_t>((nowMs - request.startMs) % cycleMs);
    const uint32_t inPulseMs = phaseMs % pulseMs;
    if (phaseMs < groupMs && inPulseMs < track.onMs) {
        schedule(nowMs + track.onMs - inPulseMs, frame);
        return true;
    }
    const uint32_t nextPulseMs = phaseMs - inPulseMs + pulseMs;
    const uint32_t nextMs = nextPulseMs < groupMs ? nextPulseMs : cycleMs;
    schedule(nowMs + nextMs - phaseMs, frame);
    return false;
}

void IndicatorEngine::updateChannel(size_t channel, uint64_t nowMs, Frame &frame) noexcept
{
    const Mask mask = bit(kOutputs[channel]);
    const auto *request = winner(mask);
    const bool wanted = request != nullptr && requestedOn(*request, channel, nowMs, frame);
    const uint16_t limitMs = kOnLimitMs[channel];
    if (limitMs != 0U) {
        const bool wasOn = (on_ & mask) != 0U;
        const uint64_t deadlineMs = onLimitMs_[channel];
        // 换来源、提高优先级或错过节奏边沿都不能重置已实际导通的计时。
        if (wasOn && (nowMs > deadlineMs || (wanted && nowMs == deadlineMs))) {
            ++capHits_;
            offUntilMs_[channel] = nowMs + kCapOffMs;
        }
        if (wanted && nowMs < offUntilMs_[channel]) {
            schedule(offUntilMs_[channel], frame);
            return;
        }
        if (wanted) {
            if (!wasOn) {
                onLimitMs_[channel] = nowMs + limitMs;
            }
            schedule(onLimitMs_[channel], frame);
        }
    }
    if (wanted) {
        frame.on |= mask;
    }
}

Frame IndicatorEngine::update(uint64_t nowMs) noexcept
{
    expire(nowMs);
    Frame frame{};
    for (size_t i = 0U; i < count_; ++i) {
        const auto &request = requests_[i];
        if (request.spec.durationMs != 0U) {
            schedule(request.startMs + request.spec.durationMs, frame);
        }
    }
    for (size_t i = 0U; i < kOutputs.size(); ++i) {
        updateChannel(i, nowMs, frame);
    }
    on_ = frame.on;
    return frame;
}

Snapshot IndicatorEngine::snapshot() const noexcept
{
    Snapshot result{.count = count_,
                    .available = available_,
                    .on = on_,
                    .capHits = capHits_,
                    .rejected = rejected_};
    for (size_t i = 0U; i < count_; ++i) {
        result.requests[i] = requests_[i].info;
    }
    return result;
}

} // namespace app::indicator
