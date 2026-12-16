// 暂存事务状态机与共享无锁 BUSY 门实现。
#include "modules/net/StagedApply.hpp"

#include <atomic>

namespace app::mqtt {
namespace {

constexpr uint32_t kKindShift = 30U;
constexpr uint32_t kTagNone = 0U;
constexpr uint32_t kTagMqttCa = 1U;
constexpr uint32_t kTagBearer = 2U;
constexpr uint32_t kTagCaMutate = 3U;
constexpr uint32_t kCaMutateToken = (kTagCaMutate << kKindShift) | 1U;

// 单原子词打包高 2 位归属标签与低 30 位代次，实现承载组暂存与 MQTT CA 写删的无锁互斥。
constinit std::atomic<uint32_t> s_state{0U};

static_assert(std::atomic<uint32_t>::is_always_lock_free);

/** @brief 检查回绕安全的截止时刻。 @param now: 当前毫秒。 @param at: 截止毫秒。 @retval 到期。 @note 纯函数。 */
bool reached(uint32_t now, uint32_t at) noexcept
{
    return static_cast<int32_t>(now - at) >= 0;
}

/** @brief 把暂存类别映射为标签。 @param kind: 类别。 @retval 标签，非法返回 0。 */
constexpr uint32_t tagFor(StagedKind kind) noexcept
{
    switch (kind) {
    case StagedKind::kMqttCa:
        return kTagMqttCa;
    case StagedKind::kBearer:
        return kTagBearer;
    case StagedKind::kNone:
    default:
        return kTagNone;
    }
}

/** @brief 打包类别标签与代次。 @param kind: 类别。 @param generation: 非零代次。 @retval 打包值，非法返回 0。 */
constexpr uint32_t encodeState(StagedKind kind, uint32_t generation) noexcept
{
    const uint32_t tag = tagFor(kind);
    const uint32_t gen = generation & staged::kGenerationMask;
    if (tag == kTagNone || gen == 0U) {
        return 0U;
    }
    return (tag << kKindShift) | gen;
}

} // namespace

void StagedApply::begin(StagedKind kind, uint32_t generation) noexcept
{
    if (kind == StagedKind::kNone || generation == 0U) {
        return;
    }
    kind_ = kind;
    generation_ = generation;
    deadline_ = 0U;
    reason_ = nullptr;
    phase_ = StagedPhase::kReply;
    active_ = true;
    resetRequired_ = false;
    staged::activate(kind, generation);
}

bool StagedApply::ack(uint32_t generation, bool success, uint32_t now) noexcept
{
    if (!matches(generation) || phase_ != StagedPhase::kReply) {
        return false;
    }
    if (success) {
        deadline_ = now + kStagedTimeoutMs;
        phase_ = StagedPhase::kTrial;
        return true;
    }
    phase_ = StagedPhase::kAbort;
    reason_ = "mqtt";
    resetRequired_ = false;
    return false;
}

bool StagedApply::apply(uint32_t generation) noexcept
{
    if (!matches(generation) || phase_ != StagedPhase::kTrial) {
        return false;
    }
    phase_ = StagedPhase::kApply;
    return true;
}

bool StagedApply::abort(uint32_t generation, const char *reason, bool reset) noexcept
{
    if (!matches(generation) || phase_ == StagedPhase::kIdle) {
        return false;
    }
    if (reason_ == nullptr) {
        reason_ = reason;
    }
    resetRequired_ = resetRequired_ || reset;
    if (phase_ != StagedPhase::kDiscard) {
        phase_ = StagedPhase::kAbort;
    }
    return true;
}

bool StagedApply::discard(uint32_t generation) noexcept
{
    if (!matches(generation)) {
        return false;
    }
    phase_ = StagedPhase::kDiscard;
    return true;
}

bool StagedApply::expired(uint32_t now) const noexcept
{
    return active_ && phase_ == StagedPhase::kTrial && reached(now, deadline_);
}

void StagedApply::finish() noexcept
{
    if (active_) {
        staged::deactivate(kind_, generation_);
    }
    kind_ = StagedKind::kNone;
    generation_ = 0U;
    deadline_ = 0U;
    phase_ = StagedPhase::kIdle;
    active_ = false;
    resetRequired_ = false;
}

namespace staged {

bool busy(StagedKind kind) noexcept
{
    const uint32_t tag = tagFor(kind);
    if (tag == kTagNone) {
        return false;
    }
    const uint32_t state = s_state.load(std::memory_order_acquire);
    return (state >> kKindShift) == tag && (state & kGenerationMask) != 0U;
}

bool anyBusy() noexcept
{
    return s_state.load(std::memory_order_acquire) != 0U;
}

bool tryClaim(StagedKind kind, uint32_t generation) noexcept
{
    const uint32_t desired = encodeState(kind, generation);
    if (desired == 0U) {
        return false;
    }
    uint32_t expected = 0U;
    return s_state.compare_exchange_strong(expected, desired, std::memory_order_acq_rel,
                                           std::memory_order_acquire);
}

bool tryClaimCaMutate() noexcept
{
    uint32_t expected = 0U;
    return s_state.compare_exchange_strong(expected, kCaMutateToken, std::memory_order_acq_rel,
                                           std::memory_order_acquire);
}

void releaseCaMutate() noexcept
{
    uint32_t expected = kCaMutateToken;
    static_cast<void>(s_state.compare_exchange_strong(expected, 0U, std::memory_order_acq_rel));
}

void activate(StagedKind kind, uint32_t generation) noexcept
{
    if (const uint32_t desired = encodeState(kind, generation); desired != 0U) {
        s_state.store(desired, std::memory_order_release);
    }
}

void deactivate(StagedKind kind, uint32_t generation) noexcept
{
    if (uint32_t expected = encodeState(kind, generation); expected != 0U) {
        static_cast<void>(s_state.compare_exchange_strong(expected, 0U, std::memory_order_acq_rel));
    }
}

void reset() noexcept
{
    s_state.store(0U, std::memory_order_release);
}

} // namespace staged

} // namespace app::mqtt
