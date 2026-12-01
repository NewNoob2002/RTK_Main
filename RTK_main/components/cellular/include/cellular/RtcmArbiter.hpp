// RTCM 来源仲裁（ADR-0021 §2.7，N2）：auto 5 s 数据窗 + 3 s 去抖，强制 phone/ntrip。
// 纯 C++20，无 IDF/FreeRTOS 头；不分配堆、不阻塞。线程安全由调用方短锁保证。
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "cellular/NtripTypes.hpp"

namespace cellular {

/** auto 模式下 NTRIP 数据的新鲜窗口。 */
inline constexpr uint32_t kRtcmNtripFreshMs = 5000U;
/** 来源切换去抖时间。 */
inline constexpr uint32_t kRtcmSwitchDebounceMs = 3000U;

/** 每来源累计计数。 */
struct RtcmSourceCounters final {
    uint32_t phoneBlocks = 0U;
    uint32_t phoneBytes = 0U;
    uint32_t ntripBlocks = 0U;
    uint32_t ntripBytes = 0U;
    uint32_t phoneDrops = 0U; // 非活动来源（kSource）
    uint32_t ntripDrops = 0U; // 非活动来源（kSource）
    uint32_t modeDrops = 0U;  // 基准站模式（kMode）
};

/** 单个来源最近一次通过仲裁的时间。 */
struct RtcmAcceptance final {
    uint32_t atMs = 0U;
    bool valid = false;
    bool fresh = false;

    /** @brief 计算新鲜数据的龄期。 @param nowMs: 单调毫秒。 @retval 龄期或无新鲜数据。 @note 纯函数。 */
    [[nodiscard]] std::optional<uint32_t> freshAgeMs(uint32_t nowMs) const noexcept;
};

/** 供状态显示使用的来源与龄期。 */
struct RtcmCorrection final {
    RtcmSource source;
    uint32_t ageMs;
};

/** 仲裁状态快照。 */
struct RtcmArbiterSnapshot final {
    RtcmSourceMode mode = RtcmSourceMode::kAuto;
    RtcmSource active = RtcmSource::kPhone;
    bool ntripEnabled = false;
    bool ntripFresh = false;
    uint32_t pendingRemainingMs = 0U;
    RtcmSourceCounters counters{};
    RtcmAcceptance lastPhoneAccepted{};
    RtcmAcceptance lastNtripAccepted{};

    /** @brief 取当前可显示的差分来源。 @param nowMs: 单调毫秒。 @retval 新鲜来源及龄期；均过期时为空。 @note 纯函数。 */
    [[nodiscard]] std::optional<RtcmCorrection> recentCorrection(uint32_t nowMs) const noexcept;
};

/** 单次提交结果。 */
enum class RtcmSubmitResult : uint8_t {
    kAccept = 0,
    kSource, // 非活动来源
    kMode,   // 基准站模式
};

/** RTCM 来源仲裁器（状态由调用方在同一次短临界区内先 submit 后写入管道）。 */
class RtcmArbiter final {
public:
    constexpr RtcmArbiter() noexcept = default;
    ~RtcmArbiter() = default;
    RtcmArbiter(const RtcmArbiter &) = delete;
    RtcmArbiter &operator=(const RtcmArbiter &) = delete;

    /**
     * @brief 设置来源模式（改动立即生效；auto 仍走去抖）
     * @param mode: auto/phone/ntrip
     * @param nowMs: 当前 tick 毫秒
     * @note 非线程安全，调用方持短锁。
     */
    void setMode(RtcmSourceMode mode, uint32_t nowMs) noexcept;

    /**
     * @brief 设置 ntrip.enable（auto 判定用）
     * @param enabled: 是否启用
     * @note 非线程安全，调用方持短锁。
     */
    void setNtripEnabled(bool enabled) noexcept
    {
        ntripEnabled_ = enabled;
    }

    /**
     * @brief 记录 NTRIP 收到数据
     * @param nowMs: 当前 tick 毫秒
     * @note 非线程安全，调用方持短锁。
     */
    void noteNtripData(uint32_t nowMs) noexcept
    {
        lastNtripMs_ = nowMs;
        ntripSeen_ = true;
        static_cast<void>(update(nowMs));
    }

    /**
     * @brief 推进 3 s 去抖并返回当前活动来源
     * @param nowMs: 当前 tick 毫秒
     * @retval 活动来源
     * @note 非线程安全，调用方持短锁。
     */
    [[nodiscard]] RtcmSource update(uint32_t nowMs) noexcept;

    /**
     * @brief 提交一帧；非活动来源/基准站模式计数后拒绝
     * @param source: 数据来源
     * @param bytes: 帧字节数
     * @param baseMode: GNSS 是否处于基准站模式
     * @param nowMs: 当前 tick 毫秒
     * @retval 接受或拒绝原因
     * @note 非线程安全，调用方持短锁。
     */
    [[nodiscard]] RtcmSubmitResult submit(RtcmSource source, size_t bytes, bool baseMode,
                                          uint32_t nowMs) noexcept;

    /**
     * @brief 生成快照
     * @param nowMs: 当前 tick 毫秒
     * @retval 状态与计数
     * @note 非线程安全，调用方持短锁。
     */
    [[nodiscard]] RtcmArbiterSnapshot snapshot(uint32_t nowMs) noexcept;

    /**
     * @brief 清空计数（保留模式/活动来源）
     * @note 非线程安全，调用方持短锁。
     */
    void resetCounters() noexcept
    {
        counters_ = RtcmSourceCounters{};
    }

    /** @brief 当前活动来源。 @retval 来源。 */
    [[nodiscard]] RtcmSource active() const noexcept
    {
        return active_;
    }

    /** @brief 当前模式。 @retval 模式。 */
    [[nodiscard]] RtcmSourceMode mode() const noexcept
    {
        return mode_;
    }

    /** @brief 当前累计计数。 @retval 计数副本。 */
    [[nodiscard]] const RtcmSourceCounters &counters() const noexcept
    {
        return counters_;
    }

private:
    /** @brief 计算当前候选来源。 @param nowMs: 单调毫秒。 @retval 候选来源。 */
    [[nodiscard]] RtcmSource desired(uint32_t nowMs) const noexcept;

    RtcmSourceCounters counters_{};
    RtcmAcceptance lastPhoneAccepted_{};
    RtcmAcceptance lastNtripAccepted_{};
    uint32_t lastNtripMs_ = 0U;
    uint32_t pendingSinceMs_ = 0U;
    RtcmSourceMode mode_ = RtcmSourceMode::kAuto;
    RtcmSource active_ = RtcmSource::kPhone;
    RtcmSource pending_ = RtcmSource::kPhone;
    bool hasPending_ = false;
    bool ntripSeen_ = false;
    bool ntripEnabled_ = false;
};

/**
 * @brief 来源名
 * @param source: 来源
 * @retval "phone"/"ntrip"
 * @note 纯函数。
 */
[[nodiscard]] const char *rtcmSourceName(RtcmSource source) noexcept;

/**
 * @brief 模式名
 * @param mode: 模式
 * @retval "auto"/"phone"/"ntrip"
 * @note 纯函数。
 */
[[nodiscard]] const char *rtcmSourceModeName(RtcmSourceMode mode) noexcept;

} // namespace cellular
