// NMEA 2000 业务模块（ADR-0032）：挂接 kLink 执行器，从 DataCenter 消费定位快照并经 TWAI 发布 PGN。
// init 仅启动前调用；poll 与 onCommand 仅 kLink 调用，不阻塞、零堆分配、非 ISR。
#pragma once

#include <cstdint>
#include <span>

#include "board/BoardProfile.hpp"
#include "board/PartNumber.hpp"
#include "cli/Console.hpp"
#include "fw/Command.hpp"
#include "fw/Result.hpp"

namespace app {

struct AppContext;
struct N2kBlock;

/** NMEA 2000 发布与诊断模块（kLink 执行器）。 */
class N2kModule final {
public:
    constexpr N2kModule() noexcept = default;
    ~N2kModule() = default;
    N2kModule(const N2kModule &) = delete;
    N2kModule &operator=(const N2kModule &) = delete;
    N2kModule(N2kModule &&) = delete;
    N2kModule &operator=(N2kModule &&) = delete;

    /**
     * @brief 绑定固件组合根上下文
     * @param context: 全生命周期有效的应用上下文
     * @note 仅启动任务单线程调用，非 ISR。
     */
    void bindContext(AppContext &context) noexcept
    {
        context_ = &context;
    }

    /**
     * @brief 判定本次启动是否应启用实时 NMEA 2000 总线输出（ADR-0032）
     * @param normal: 是否正常启动模式（非充电待机）
     * @param recovery: 是否处于启动恢复模式
     * @param firstConfig: 是否处于首次配置模式
     * @param profile: 已识别板型
     * @param pn: 已解析 PN（CAN 版须为 comm == kWifiBtN2k）
     * @retval true 应分配 N2kBlock 并启动 TWAI
     * @retval false 本次不启用 CAN 输出
     * @note 纯函数，线程/ISR 安全。
     */
    [[nodiscard]] static constexpr bool shouldActivate(bool normal, bool recovery, bool firstConfig,
                                                       const board::Profile &profile,
                                                       const board::pn::PartNumber &pn) noexcept
    {
        return normal && !recovery && !firstConfig &&
               board::hasFeature(profile, board::Feature::kCan) && profile.can.txGpio >= 0 &&
               profile.can.rxGpio >= 0 && pn.state == board::pn::ParseState::kValid &&
               pn.comm == board::pn::comm::kWifiBtN2k;
    }

    /**
     * @brief 启动期绑定外供运行块
     * @param block: BootArena 上构造好的 N2kBlock
     * @note 仅启动任务单线程调用，非 ISR。
     */
    void bindRuntime(N2kBlock &block) noexcept
    {
        runtime_ = &block;
    }

    /**
     * @brief 启动回滚时解绑运行块
     * @retval 原绑定指针；未绑定时 nullptr
     * @note 仅启动回滚调用，非 ISR。
     */
    [[nodiscard]] N2kBlock *unbindRuntime() noexcept
    {
        N2kBlock *prev = runtime_;
        runtime_ = nullptr;
        return prev;
    }

    /**
     * @brief 若已绑定运行块则打开协议栈与 TWAI 控制器；未绑定时作为空操作返回 kOk
     * @retval kOk 成功或本板未启用 CAN
     * @retval kIoError TWAI 或协议栈打开失败
     * @note 仅启动前单线程调用，非 ISR。
     */
    [[nodiscard]] fw::Result init() noexcept;

    /**
     * @brief 每轮推进协议栈收发、周期 PGN 广播与 bus-off 恢复
     * @param nowMs: 当前单调毫秒时间
     * @retval false 无需立即重入轮询
     * @note 仅 kLink 任务调用，不阻塞、零堆分配、非 ISR。
     */
    [[nodiscard]] bool poll(uint32_t nowMs) noexcept;

    /**
     * @brief 处理控制台下发的 PGN 周期调整命令
     * @param cmd: 指令信封
     * @param[out] result: 执行结果
     * @note 仅 kLink 任务调用，不阻塞，非 ISR。
     */
    void onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept;

    /**
     * @brief 启动回滚停机时关闭 TWAI 控制器
     * @note 仅启动任务回滚路径调用，非 ISR。
     */
    void stopBoot() noexcept;

    /**
     * @brief 查询实时 NMEA 2000 是否正在运行
     * @retval true 正在运行
     * @retval false 未运行
     * @note 跨任务只读（init 后不变，stopBoot 仅降级时调）。
     */
    [[nodiscard]] bool active() const noexcept
    {
        return active_;
    }

private:
    /** @brief 把最新统计与配置发布到 DataCenter::n2kStatus。 */
    void publishStatus() noexcept;

    AppContext *context_ = nullptr;
    N2kBlock *runtime_ = nullptr;
    bool active_ = false;
    uint32_t uniqueNumber_ = 0U;
    uint32_t lastStatusMs_ = 0U;
};

/**
 * @brief 取得 n2k 控制台命令表
 * @retval 静态命令表视图
 * @note 仅启动期登记调用，非 ISR。
 */
[[nodiscard]] std::span<const cli::Cmd> n2kCmds() noexcept;

/**
 * @brief 取得 n2k 控制台动词表
 * @retval 静态动词表视图
 * @note 仅启动期登记调用，非 ISR。
 */
[[nodiscard]] std::span<const cli::Verb> n2kVerbs() noexcept;

} // namespace app
