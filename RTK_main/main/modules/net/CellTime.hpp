// EC600U UTC 响应解析和 AT+QLTS=1 采样调度。
// 解析无共享状态；调度与 AtEngine 回调由 kNet 串行执行，非 ISR。
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "def/TimeDef.hpp"

namespace cellular {
class AtEngine;
struct AtResponse;
} // namespace cellular

namespace app::net {

/**
 * @brief 解析 AT+QLTS=1 的 +QLTS 响应行并提取 UTC 时间。
 * @param line: 完整响应行。
 * @retval Unix UTC 毫秒；时间未知或格式非法时为 std::nullopt。
 * @note 只校验时区和 DST 后缀的格式及范围，UTC 字段无需偏移换算。线程及 ISR 安全。
 */
[[nodiscard]] std::optional<uint64_t> parseQltsUtcMs(std::string_view line) noexcept;

/** @brief 以固定存储维护 4G 网络 UTC 的查询、退避和刷新。 */
class CellTimeSync final {
public:
    static constexpr uint32_t kCommandTimeoutMs = 2000U;
    static constexpr uint32_t kRetryFastMs = 30000U;
    static constexpr uint32_t kRetrySlowMs = 120000U;
    static constexpr uint32_t kRefreshMs = 6U * 3600U * 1000U;
    static constexpr uint32_t kStarveMs = 120000U;

    /**
     * @brief 清除查询状态和未取走的样本，保留本次开机的样本序号。
     * @note 仅 kNet。再次 poll 前须由 AtEngine 取消旧命令或清空队列。
     */
    void reset() noexcept;

    /**
     * @brief 在驻网且到期时提交 AT+QLTS=1，繁忙超过饥饿上限时尝试排队。
     * @param at: 持有命令及回调的 AT 引擎。
     * @param nowMs: 当前 32 位单调开机毫秒。
     * @param nowUptimeMs: 与 nowMs 同一时刻的 64 位单调开机毫秒。
     * @param ready: 蜂窝链路已驻网并可查询。
     * @param blocked: 当前操作独占 AT 通道。
     * @note 仅 kNet；本对象地址须保持有效，直到在途或排队的命令结束。每次调用无条件刷新
     *       32/64 位时钟对应关系，响应到达时据此换算锚点，该关系对 49.7 天回绕保持正确。
     */
    void poll(cellular::AtEngine &at, uint32_t nowMs, uint64_t nowUptimeMs, bool ready,
              bool blocked) noexcept;

    /**
     * @brief 取走最新完成的网络时间样本。
     * @param[out] out: 有新样本时写入已带锚点的样本，其他情况保持原值。
     * @retval true 取得一份新样本。
     * @retval false 当前没有新样本。
     * @note 仅 kNet；锚点已在收到成功 OK 响应时锁定，与取样时刻无关。
     */
    [[nodiscard]] bool takeSample(CellTimeSample &out) noexcept;

    /** @brief 查询本命令是否已排队或在途。 @retval 有未完成的查询时为真。 @note 仅 kNet。 */
    [[nodiscard]] bool active() const noexcept
    {
        return pending_;
    }

private:
    /** @brief 记录 +QLTS 响应。 @param ctx: 查询调度器。 @param line: 响应行。 @note 仅 kNet。 */
    static void onLine(void *ctx, std::string_view line) noexcept;
    /** @brief 提交有效样本或设置重试间隔。 @param ctx: 查询调度器。 @param rsp: 引擎完成结果。 @note 仅 kNet。 */
    static void onDone(void *ctx, const cellular::AtResponse &rsp) noexcept;

    uint64_t epochMs_{};        ///< 本次查询的候选值，成功后即为待取样本的 UTC。
    uint64_t anchorUptimeMs_{}; ///< 空闲时随 poll 跟踪 64 位开机毫秒；OK 结算时就地换算为锚点。
    uint32_t baseMs_{};         ///< 最近一次 poll 的 32 位开机毫秒，与 anchorUptimeMs_ 同一时刻。
    uint32_t dueAt_{};
    uint32_t seq_{};
    // 位域合并计数与标志，使对象保持 32 字节（NetBlock 静态预算已无余量）。
    uint8_t fails_ : 2 {};     ///< 连续失败次数，第二次后饱和。
    uint8_t qltsLines_ : 2 {}; ///< 本次查询收到的 +QLTS 行数，饱和于 2，超过 1 行视为歧义。
    uint8_t pending_ : 1 {};
    uint8_t wasReady_ : 1 {};
    uint8_t candidateValid_ : 1 {};
    uint8_t hasPendingSample_ : 1 {};
};

static_assert(sizeof(CellTimeSync) <= 32U);

} // namespace app::net
