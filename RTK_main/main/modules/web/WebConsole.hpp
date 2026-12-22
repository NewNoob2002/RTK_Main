// Wi-Fi 维护终端运行态（ADR-0031）：仅 kWifiConfig 模式随 WebModule::Runtime 分配在 BootArena，
// 蓝牙模式静态 DRAM 增量为 0 B；承载 O/L 双环形缓冲、静态 ws_cli 任务及 httpd 收发暂存。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app/ConsoleProfile.hpp"
#include "fw/Atomic.hpp"
#include "fw/Status.hpp"
#include "modules/web/WebConsoleAuth.hpp"
#include "modules/web/WebConsoleProto.hpp"
#include "modules/web/WebConsoleRing.hpp"
#include "rtos/BootTask.hpp"

namespace app {

/** 单条在途维护命令的静态承载块（放在 BootArena，避免占 ws_cli 栈帧）。 */
struct WebConsoleCommand {
    uint16_t sequence = 0U;
    size_t length = 0U;
    std::array<char, web_console::kMaxCommandBytes + 1U> line{};
};

/**
 * @brief Wi-Fi 维护终端完整运行态（内嵌于 WebModule::Runtime）
 * @note 线程归属：rxScratch/txScratch/nonceScratch/cmdScratch/auth/fd 等会话字段由 httpd 线程独占；
 *       activeCommand 由 ws_cli 线程独占；跨线程共享标志由 stateLock 临界区保护。
 */
struct WebConsoleRuntime final {
    static constexpr size_t kOutputBytes = 4096U;
    static constexpr size_t kLogBytes = 4096U;
    static constexpr size_t kTaskStackBytes = 5120U;
    static constexpr size_t kStackAlignBytes = 16U;
    static constexpr size_t kMaxRxFrameBytes = 512U;
    static constexpr size_t kMaxTxFrameBytes = 1024U;
    static constexpr size_t kMaxSerialStorage = 33U;
    static constexpr uint32_t kAuthTimeoutMs = 15000U;
    static constexpr uint32_t kIdleTimeoutMs = 45000U;
    static constexpr uint32_t kDropReportPeriodMs = 1000U;
    static constexpr size_t kMaxFramesPerDrain = 3U;

    using ScheduleFn = void (*)(void *ctx) noexcept;

    static_assert(fw::kAtomicUsable<bool>, "维护终端状态标志须无锁原子");

    /**
     * @brief 启动 ws_cli 静态任务并安装统一输出 Tap
     * @param scheduleFn: 请求 httpd 排空 O/L/E 帧的调度回调
     * @param ctx: 调度回调上下文（WebModule 实例）
     * @retval fw::Status::kOk 启动成功
     * @retval 其他 信号量或任务创建失败
     * @note 仅启动任务调用一次，不分配堆。
     */
    [[nodiscard]] fw::Status start(ScheduleFn scheduleFn, void *ctx) noexcept;

    /**
     * @brief 卸载输出 Tap 并通知 ws_cli 退出（先于/配合 httpd_stop 清理）
     * @note 仅启动回滚或 stopBoot 调用，可短暂等待任务退出。
     */
    void detachTap() noexcept;

    /**
     * @brief 通知 ws_cli 静态任务结束并等待退出
     * @note 仅在 httpd 已停稳后调用。
     */
    void stopTask() noexcept;

    /**
     * @brief 投递一条待执行的维护命令（严格单在途）
     * @param sequence: 命令序列号
     * @param line: 命令行文本（1..255 B）
     * @retval true 已受理并唤醒 ws_cli
     * @retval false 已有命令在途或参数非法
     * @note 仅 httpd 线程调用，不阻塞。
     */
    [[nodiscard]] bool submitCommand(uint16_t sequence, std::string_view line) noexcept;

    /**
     * @brief 触发一次去重后的 httpd 排空调度
     * @note 任意任务可调用（含 Tap 回调），不阻塞。
     */
    void scheduleDrain() noexcept;

    /**
     * @brief 统一输出 Tap 回调：按当前任务与运行态将输出分流至 O 或 L 环形缓冲
     * @param ctx: WebConsoleRuntime 指针
     * @param text: 输出字节起始地址
     * @param len: 字节数
     * @note 在 cli::Out 锁内执行，严禁阻塞或再次打日志。
     */
    static void outTap(void *ctx, const char *text, size_t len) noexcept;

    /** @brief ws_cli 静态任务入口。 @param arg: WebConsoleRuntime 指针。 */
    static void taskEntry(void *arg) noexcept;

    /** @brief ws_cli 主循环：等待信号量、加权限钩子执行命令、设置 O→E 完成标志。 */
    void runTask() noexcept;

    alignas(kStackAlignBytes)
        std::array<StackType_t, kTaskStackBytes / sizeof(StackType_t)> taskStack{};
    web_console::ByteRing<kOutputBytes> output{};
    web_console::ByteRing<kLogBytes> log{};
    portMUX_TYPE outputLock = portMUX_INITIALIZER_UNLOCKED;
    portMUX_TYPE logLock = portMUX_INITIALIZER_UNLOCKED;
    portMUX_TYPE stateLock = portMUX_INITIALIZER_UNLOCKED;

    StaticSemaphore_t commandSignalStorage{};
    SemaphoreHandle_t commandSignal = nullptr;
    rtos::BootTask task{};
    TaskHandle_t taskHandle = nullptr;
    std::atomic<bool> taskStopped{false};

    // httpd 线程独占认证状态与收发暂存（避免大数组占 httpd 栈帧触发 G7d 超限）。
    web_console::Authenticator auth{kConsoleProfile == ConsoleProfile::kProduction};
    std::array<uint8_t, kMaxRxFrameBytes> rxScratch{};
    std::array<uint8_t, kMaxTxFrameBytes> txScratch{};
    web_console::NonceFrame nonceScratch{};
    web_console::CommandFrame cmdScratch{};
    WebConsoleCommand pendingCommand{};
    WebConsoleCommand activeCommand{};
    std::array<char, kMaxSerialStorage> serial{};
    size_t serialLen = 0U;

    int fd = -1;
    std::atomic<bool> connected{false};
    std::atomic<bool> tickQueued{false};
    uint32_t lastTickMs = 0U;
    uint32_t sessionGen = 0U;
    uint32_t commandGen = 0U;
    uint32_t connectedMs = 0U;
    uint32_t lastActivityMs = 0U;
    uint32_t lastDropReportMs = 0U;
    uint32_t lastReportedOutputDrop = 0U;
    uint32_t lastReportedLogDrop = 0U;
    uint32_t cmdStartOutputDrop = 0U;
    uint16_t endSequence = 0U;
    int32_t endResult = 0;
    bool authenticated = false;
    bool logEnabled = false;
    bool otaPaused = false;
    bool otaPauseNoticePending = false;
    bool commandRunning = false;
    bool commandInflight = false;
    bool endPending = false;
    bool endTruncated = false;
    bool drainQueued = false;
    bool stopRequested = false;
    bool started = false;
    ScheduleFn schedule = nullptr;
    void *scheduleCtx = nullptr;
};

} // namespace app
