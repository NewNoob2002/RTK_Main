// 指示节奏计算、输出仲裁及持续导通限制。
// 纯 C++，不访问硬件或时钟；实例由调用方串行访问，目标端由任务临界区保护。
#pragma once

#include "def/IndicatorDef.hpp"

namespace app::indicator {

inline constexpr std::array kOutputs{Output::kLed, Output::kMotor, Output::kBeep};
inline constexpr std::array<uint16_t, kOutputs.size()> kOnLimitMs{0U, 2000U, 3000U};
inline constexpr uint16_t kCapOffMs = 100U; // ms，达到上限时保证有实际关断窗口

inline constexpr uint8_t kDiagnosticPriority = 1U;
inline constexpr std::array kTracks{&PatternSpec::led, &PatternSpec::motor, &PatternSpec::beep};

struct Frame {
    Mask on = 0U;
    uint64_t nextMs = 0U; // 绝对单调时间，0 表示无定时事件
};

class IndicatorEngine final {
public:
    /**
     * @brief 设置可用输出
     * @param available: 已配置引脚对应的掩码
     * @note 仅初始化调用，调用方串行化。
     */
    void configure(Mask available) noexcept;

    /**
     * @brief 校验并提交节奏描述符的副本
     * @param nowMs: 单调时钟（ms）
     * @param source: 独立的请求来源
     * @param spec: 待播放的节奏
     * @param label: 状态快照使用的节奏标签
     * @retval kOk 请求已接受或无可用输出
     * @retval kInvalidArg 节奏描述符无效
     * @retval kNoSpace 已达并发请求上限
     * @note 调用方串行化。
     */
    [[nodiscard]] fw::Status enqueue(uint64_t nowMs, Source source, const PatternSpec &spec,
                                     PatternId label = PatternId::kCustom) noexcept;

    /**
     * @brief 移除指定来源的请求
     * @param source: 要移除的来源
     * @note 调用方串行化。
     */
    void stop(Source source) noexcept;

    /** @brief 清除请求并保留物理导通历史；用于切换到关机节奏。 */
    void clearRequests() noexcept;

    /** @brief 清除所有请求及导通状态，调用方随后必须立即应用关断输出。 */
    void stopAll() noexcept;

    /**
     * @brief 清理到期请求，计算当前输出及下次需要更新的时刻
     * @param nowMs: 单调时钟（ms）
     * @retval 输出位及绝对截止时刻，调用方必须立即应用
     * @note 调用方串行化。
     */
    [[nodiscard]] Frame update(uint64_t nowMs) noexcept;

    /**
     * @brief 读取当前的已仲裁状态
     * @retval 上次更新的快照
     * @note 调用方串行化。
     */
    [[nodiscard]] Snapshot snapshot() const noexcept;

private:
    struct Request {
        uint64_t startMs = 0U;
        PatternSpec spec{};
        ActiveRequest info{};
    };

    /**
     * @brief 清理已经到期的请求，保留其余请求的先后顺序
     * @param nowMs: 单调时钟（ms）
     */
    void expire(uint64_t nowMs) noexcept;

    /**
     * @brief 计算一路输出并更新物理导通上限
     * @param channel: 输出在 kOutputs 中的索引
     * @param nowMs: 单调时钟（ms）
     * @param[in,out] frame: 累计的输出及下次截止时刻
     */
    void updateChannel(size_t channel, uint64_t nowMs, Frame &frame) noexcept;

    /**
     * @brief 找出一路输出当前的获胜请求
     * @param mask: 单路输出掩码
     * @retval 最高优先级的请求，同级取最新，无请求时为 nullptr
     */
    [[nodiscard]] const Request *winner(Mask mask) const noexcept;

    /**
     * @brief 计算获胜请求在指定输出上的节奏状态
     * @param request: 当前获胜请求
     * @param channel: 轨道索引
     * @param nowMs: 单调时钟（ms）
     * @param[in,out] frame: 累计下一次截止时刻
     * @retval true 请求当前要求导通
     * @retval false 请求当前要求关断
     */
    [[nodiscard]] static bool requestedOn(const Request &request, size_t channel, uint64_t nowMs,
                                          Frame &frame) noexcept;

    std::array<Request, kMaxRequests> requests_{};
    std::array<uint64_t, kOutputs.size()> onLimitMs_{};
    std::array<uint64_t, kOutputs.size()> offUntilMs_{};
    size_t count_ = 0U;
    Mask available_ = 0U;
    Mask on_ = 0U;
    uint32_t capHits_ = 0U;
    uint32_t rejected_ = 0U;
};

} // namespace app::indicator
