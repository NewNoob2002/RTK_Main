// 暂存事务状态机与共享无锁 BUSY 门实现。
#include "modules/net/StagedApply.hpp"

#include <atomic>

namespace app::mqtt {
namespace {

constinit std::atomic<uint32_t> s_mqtt_ca_generation{0U};
constinit std::atomic<uint32_t> s_bearer_generation{0U};

static_assert(std::atomic<uint32_t>::is_always_lock_free);

/** @brief 检查回绕安全的截止时刻。 @param now: 当前毫秒。 @param at: 截止毫秒。 @retval 到期。 @note 纯函数。 */
bool reached(uint32_t now, uint32_t at) noexcept
{
    return static_cast<int32_t>(now - at) >= 0;
}

/** @brief 选择类别对应的活动代次槽。 @param kind: 类别。 @retval 槽指针，非法类别为空。 */
std::atomic<uint32_t> *slotFor(StagedKind kind) noexcept
{
    switch (kind) {
    case StagedKind::kMqttCa:
        return &s_mqtt_ca_generation;
    case StagedKind::kBearer:
        return &s_bearer_generation;
    case StagedKind::kNone:
    default:
        return nullptr;
    }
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
    const auto *slot = slotFor(kind);
    return slot != nullptr && slot->load(std::memory_order_acquire) != 0U;
}

bool anyBusy() noexcept
{
    return s_mqtt_ca_generation.load(std::memory_order_acquire) != 0U ||
           s_bearer_generation.load(std::memory_order_acquire) != 0U;
}

void activate(StagedKind kind, uint32_t generation) noexcept
{
    if (auto *slot = slotFor(kind); slot != nullptr && generation != 0U) {
        slot->store(generation, std::memory_order_release);
    }
}

void deactivate(StagedKind kind, uint32_t generation) noexcept
{
    if (auto *slot = slotFor(kind); slot != nullptr && generation != 0U) {
        uint32_t expected = generation;
        static_cast<void>(slot->compare_exchange_strong(expected, 0U, std::memory_order_acq_rel));
    }
}

void reset() noexcept
{
    s_mqtt_ca_generation.store(0U, std::memory_order_release);
    s_bearer_generation.store(0U, std::memory_order_release);
}

} // namespace staged

} // namespace app::mqtt
