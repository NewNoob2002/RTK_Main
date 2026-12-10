// EC600U UTC 响应解析和 AT+QLTS=1 采样调度。
// 解析无共享状态；调度与 AtEngine 回调由 kNet 串行执行，非 ISR。
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "modules/fence/TimeBase.hpp"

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
     * @param ready: 蜂窝链路已驻网并可查询。
     * @param blocked: 当前操作独占 AT 通道。
     * @note 仅 kNet；本对象地址须保持有效，直到在途或排队的命令结束。
     */
    void poll(cellular::AtEngine &at, uint32_t nowMs, bool ready, bool blocked) noexcept;

    /**
     * @brief 取走最新完成的网络时间样本。
     * @param nowUptimeMs: 取样时的 64 位单调开机毫秒。
     * @param[out] out: 有新样本时写入样本，其他情况保持原值。
     * @retval true 取得一份新样本。
     * @retval false 当前没有新样本。
     * @note 仅 kNet；收到查询结果后在同一轮取样以建立开机时钟锚点。
     */
    [[nodiscard]] bool takeSample(uint64_t nowUptimeMs, fence::CellTimeSample &out) noexcept;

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

    uint64_t candidateMs_{};
    uint64_t lastEpochMs_{};
    uint32_t dueAt_{};
    uint32_t seq_{};
    uint8_t fails_{};
    bool pending_{};
    bool wasReady_{};
    bool candidateValid_{};
    bool hasPendingSample_{};
};

static_assert(sizeof(CellTimeSync) <= 48U);

} // namespace app::net
