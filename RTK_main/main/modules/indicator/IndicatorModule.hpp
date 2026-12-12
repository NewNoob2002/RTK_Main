// 指示输出模块的启动装配、关机钩子与控制台入口。
// init 仅在启动任务调用；关机钩子可从任意任务调用，不阻塞，非 ISR。
#pragma once

#include <span>

#include "cli/Console.hpp"
#include "fw/Result.hpp"
#include "fw/Status.hpp"
#include "def/IndicatorDef.hpp"
#include "modules/indicator/AlarmCoordinator.hpp"

namespace app {

struct AppContext;

class IndicatorModule final {
public:
    constexpr IndicatorModule() noexcept = default;
    ~IndicatorModule() noexcept = default;

    /**
     * @brief 绑定用于读取板型的组合根
     * @param context: 全生命周期有效的应用上下文
     * @note 仅启动任务，非 ISR，不阻塞。
     */
    void bindContext(AppContext &context) noexcept
    {
        context_ = &context;
    }
    IndicatorModule(const IndicatorModule &) = delete;
    IndicatorModule &operator=(const IndicatorModule &) = delete;
    IndicatorModule(IndicatorModule &&) = delete;
    IndicatorModule &operator=(IndicatorModule &&) = delete;

    /**
     * @brief 在板级 GPIO 已配置后建立单次定时器和重启钩子
     * @retval kOk 初始化成功，或板型没有指示引脚
     * @retval kNoSpace 定时器创建时内存不足
     * @retval kIoError 定时器初始化失败
     * @retval kInvalidState 上下文尚未绑定
     * @note 仅启动任务、非 ISR；只在此时建立定时器。
     */
    [[nodiscard]] fw::Result init() noexcept;

    /** @brief 汇总业务告警并同步输出。 @param nowMs: 单调毫秒。 @retval false 等待下一周期。 @note 仅 kLink，非 ISR，不阻塞。 */
    [[nodiscard]] bool poll(uint32_t nowMs) noexcept;

private:
    indicator::AlarmCoordinator alarms_{};
    unsigned playing_{};
    bool networkBeep_{};
    AppContext *context_ = nullptr;
};

namespace indicator {

/** @brief 在完整启动后播放一次开机提示；仅启动任务，非 ISR。 */
void playBootCue() noexcept;

/** @brief 停止告警并播放限时关机提示；任意任务、非 ISR，通过后拒绝普通播放。 */
void beginShutdown() noexcept;

/** @brief 立即关闭输出并阻止重新点亮；任意任务、非 ISR，仅在关机或重启时调用。 */
void quiesce() noexcept;

/**
 * @brief 单次导通指定输出，按通道导通上限截短
 * @param mask: 待测试的单路输出位
 * @param ms: 单次导通时长（ms）
 * @retval kOk 播放已接受或没有引脚
 * @retval kInvalidArg 不是单路掩码或时长为 0
 * @retval kNoSpace 已达请求上限
 * @retval kInvalidState 未初始化或正在关机
 * @retval kIoError 输出或定时器失效
 * @note DEV 控制台调用，非 ISR，不阻塞。
 */
[[nodiscard]] fw::Status test(Mask mask, uint32_t ms) noexcept;

} // namespace indicator

/**
 * @brief 取得指示输出命令表
 * @retval 静态命令表
 * @note 启动期登记使用，非 ISR，不阻塞。
 */
[[nodiscard]] std::span<const cli::Cmd> indicatorCmds() noexcept;

/**
 * @brief 取得当前档位的指示输出动词表
 * @retval DEV 含测试动词，Production 仅含只读查询
 * @note 控制台及启动期登记使用，非 ISR，不阻塞。
 */
[[nodiscard]] std::span<const cli::Verb> indicatorVerbs() noexcept;

} // namespace app
