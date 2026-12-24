// 承载组与 MQTT CA 共用的两段提交状态机：暂存 → 旧链路 QoS1 应答 → 60 s 试连 → 提交/回滚。
// 纯状态与无锁 BUSY 门，不等待持久化、不分配堆。
#pragma once

#include <cstdint>

#if defined(ESP_PLATFORM)
#include "AppConfig.hpp"
#endif

namespace app::mqtt {

inline constexpr uint32_t kStagedTimeoutMs = 60000U;

enum class StagedKind : uint8_t { kNone, kMqttCa, kBearer };
enum class StagedPhase : uint8_t { kIdle, kReply, kTrial, kApply, kAbort, kDiscard };

/** @brief 单次暂存事务的阶段、代次、截止时刻与回滚原因。 @note 仅 kNet 单线程使用。 */
class StagedApply final {
public:
    StagedApply() noexcept = default;

    /** @brief 开始一次暂存事务并立即置 BUSY。 @param kind: 事务类别。 @param generation: 非零代次。 */
    void begin(StagedKind kind, uint32_t generation) noexcept;
    /** @brief 处理旧链路 QoS1 应答完成。 @param generation: 当前代次。 @param success: 发布成功。 @param now: 单调毫秒。 @retval 已进入 60 s 试连窗口。 */
    [[nodiscard]] bool ack(uint32_t generation, bool success, uint32_t now) noexcept;
    /** @brief 试连验证成功，进入正式提交等待。 @param generation: 当前代次。 @retval 已进入 kApply。 */
    [[nodiscard]] bool apply(uint32_t generation) noexcept;
    /** @brief 进入回滚流程并保留首个失败原因。 @param generation: 当前代次。 @param reason: 线路原因。 @param reset: 需复位模组隔离迟到结果。 @retval 已受理。 */
    [[nodiscard]] bool abort(uint32_t generation, const char *reason, bool reset = false) noexcept;
    /** @brief 进入丢弃候选并结算流程。 @param generation: 当前代次。 @retval 已进入 kDiscard。 */
    [[nodiscard]] bool discard(uint32_t generation) noexcept;
    /** @brief 检查 60 s 试连窗口是否到期。 @param now: 单调毫秒。 @retval 到期。 */
    [[nodiscard]] bool expired(uint32_t now) const noexcept;
    /** @brief 结束当前事务并清除 BUSY 门（仅清除相同代次）。 */
    void finish() noexcept;

    /** @brief 核对类别与代次是否匹配活动事务。 @param kind: 事务类别。 @param generation: 代次。 @retval 匹配。 */
    [[nodiscard]] bool matches(StagedKind kind, uint32_t generation) const noexcept
    {
        return active_ && kind_ == kind && generation_ == generation;
    }
    /** @brief 核对代次是否匹配活动事务。 @param generation: 代次。 @retval 匹配。 */
    [[nodiscard]] bool matches(uint32_t generation) const noexcept
    {
        return active_ && generation_ == generation;
    }
    /** @brief 是否有活动事务。 @retval 活跃。 */
    [[nodiscard]] bool active() const noexcept
    {
        return active_;
    }
    /** @brief 是否处于试连或提交等待阶段。 @retval 试连中。 */
    [[nodiscard]] bool trialActive() const noexcept
    {
        return active_ && (phase_ == StagedPhase::kTrial || phase_ == StagedPhase::kApply);
    }
    /** @brief 当前事务类别。 @retval 类别。 */
    [[nodiscard]] StagedKind kind() const noexcept
    {
        return kind_;
    }
    /** @brief 当前阶段。 @retval 阶段。 */
    [[nodiscard]] StagedPhase phase() const noexcept
    {
        return phase_;
    }
    /** @brief 当前事务代次。 @retval 代次。 */
    [[nodiscard]] uint32_t generation() const noexcept
    {
        return generation_;
    }
    /** @brief 保留的首个失败原因。 @retval 原因文本或空指针。 */
    [[nodiscard]] const char *reason() const noexcept
    {
        return reason_;
    }
    /** @brief 是否需要复位模组以隔离迟到结果。 @retval 需复位。 */
    [[nodiscard]] bool resetRequired() const noexcept
    {
        return resetRequired_;
    }
    /** @brief 清除复位标记。 */
    void clearReset() noexcept
    {
        resetRequired_ = false;
    }

private:
    uint32_t generation_{};
    uint32_t deadline_{};
    const char *reason_{};
    StagedKind kind_{StagedKind::kNone};
    StagedPhase phase_{StagedPhase::kIdle};
    bool active_{};
    bool resetRequired_{};
};

/** @brief 共享无锁 BUSY 门：任意暂存事务或 MQTT CA 写删期间阻止并发冲突。 */
namespace staged {

/** @brief 活动代次有效位宽（高 2 位保留给归属类别）。 */
inline constexpr uint32_t kGenerationMask = 0x3FFFFFFFU;

#if !defined(RTK_CELLULAR_ENABLED) || RTK_CELLULAR_ENABLED
/** @brief 指定类别是否有活动事务。 @param kind: 事务类别。 @retval 活跃。 @note 任意任务，非 ISR。 */
[[nodiscard]] bool busy(StagedKind kind) noexcept;
/** @brief 是否有任一暂存事务或 MQTT CA 变更在途。 @retval 活跃。 @note 任意任务，非 ISR。 */
[[nodiscard]] bool anyBusy() noexcept;
/** @brief 原子非阻塞申请暂存槽位。 @param kind: 事务类别。 @param generation: 非零代次。 @retval true 申请成功。 @note 任意任务，非 ISR。 */
[[nodiscard]] bool tryClaim(StagedKind kind, uint32_t generation) noexcept;
/** @brief 原子非阻塞申请 MQTT CA 写入/删除互斥槽位。 @retval true 申请成功。 @note 任意任务，非 ISR。 */
[[nodiscard]] bool tryClaimCaMutate() noexcept;
/** @brief 释放 MQTT CA 写入/删除互斥槽位。 @note 任意任务，非 ISR。 */
void releaseCaMutate() noexcept;
/** @brief 登记活动代次。 @param kind: 事务类别。 @param generation: 非零代次。 @note 任意任务，非 ISR。 */
void activate(StagedKind kind, uint32_t generation) noexcept;
/** @brief 仅清除匹配代次的活动标记。 @param kind: 事务类别。 @param generation: 代次。 @note 任意任务，非 ISR。 */
void deactivate(StagedKind kind, uint32_t generation) noexcept;
/** @brief 启动期/掉电恢复清空门。 @note 启动任务，非 ISR。 */
void reset() noexcept;
#else
/** @brief 4G 未编入时的空实现：无活动暂存事务。 @param kind: 忽略的类别。 @retval 恒 false。 */
[[nodiscard]] inline bool busy([[maybe_unused]] StagedKind kind) noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现：无活动暂存事务。 @retval 恒 false。 */
[[nodiscard]] inline bool anyBusy() noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现：拒绝承载组暂存。 @param kind: 忽略的类别。 @param generation: 忽略的代次。 @retval 恒 false。 */
[[nodiscard]] inline bool tryClaim([[maybe_unused]] StagedKind kind,
                                   [[maybe_unused]] uint32_t generation) noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现：允许本地 CA 写入不被不存在的 MQTT 事务阻塞。 @retval 恒 true。 */
[[nodiscard]] inline bool tryClaimCaMutate() noexcept
{
    return true;
}
/** @brief 4G 未编入时的空实现。 */
inline void releaseCaMutate() noexcept {}
/** @brief 4G 未编入时的空实现。 @param kind: 忽略的类别。 @param generation: 忽略的代次。 */
inline void activate([[maybe_unused]] StagedKind kind,
                     [[maybe_unused]] uint32_t generation) noexcept
{}
/** @brief 4G 未编入时的空实现。 @param kind: 忽略的类别。 @param generation: 忽略的代次。 */
inline void deactivate([[maybe_unused]] StagedKind kind,
                       [[maybe_unused]] uint32_t generation) noexcept
{}
/** @brief 4G 未编入时的空实现。 */
inline void reset() noexcept {}
#endif

} // namespace staged

} // namespace app::mqtt
