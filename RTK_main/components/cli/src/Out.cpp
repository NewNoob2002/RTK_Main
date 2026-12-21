// 控制台统一输出出口实现（ADR-0009 §2.8 / ADR-0031）：整行格式化后一次写出，绕开 UART VFS 逐字节写出。
// 线程：递归互斥保护静态缓冲与行尾状态，按任务身份识别同任务重入；Tap 屏蔽走无锁原子，避免排空阻塞于 UART。
// 堆：静态缓冲 + 静态递归互斥（目标板不用 std::recursive_mutex，避免拉入堆与 locale）；不分配堆。

#include "cli/Out.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <span>

#if defined(ESP_PLATFORM)
#include "fw/Atomic.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h" // vTaskDelay（等待创建者发布 kReady）
#else
#include <mutex>
#endif

namespace cli {

namespace {

constexpr size_t kXlatMax = kOutLineMax + 64U; // 行尾展开缓冲：一般整行一次写完，满了分段写
constexpr size_t kTapOverflowMax = kOutLineMax * 2U;

OutSink s_sink = nullptr; // nullptr → stdout
constinit OutTap s_tap = nullptr;
constinit void *s_tap_ctx = nullptr;
bool s_crlf = false;
char s_prev = '\n'; // 上一个已输出字符，用于跨调用判断 "\r\n" 是否已成对

#if defined(ESP_PLATFORM)
static_assert(fw::kAtomicUsable<uint32_t>, "输出锁的初始化状态须无锁：不得拉入 libatomic 的锁");
static_assert(fw::kAtomicUsable<uintptr_t>, "Tap 屏蔽任务句柄须无锁原子访问");
constinit std::atomic<uintptr_t> s_muted_task{0U};

/**
 * @brief 静态递归互斥；首个调用者创建，之后只读 handle_。
 *
 * 状态机：kUninit →（CAS 成功的唯一创建者）kIniting → kReady。创建者调用
 * xSemaphoreCreateRecursiveMutexStatic 后无论成败都发布 kReady，其余任务自旋等待到 kReady 再取用；
 * 创建失败时 handle_ 为 nullptr，lock/unlock 退化为无操作（输出不互斥，但不阻塞、不崩溃）。
 * 创建不放进临界区：临界区内不允许调用 FreeRTOS API（ESP-001）。
 */
class OutLock {
public:
    /** @brief 取互斥量；第一个到达的任务完成递归互斥量初始化，其余任务等它就绪。 @note
     * 任意任务可调用；可能阻塞（等创建者或信号量），不可在 ISR 调用。 */
    void lock() noexcept
    {
        for (;;) {
            uint32_t expected = kUninit;
            if (state_.compare_exchange_weak(expected, kIniting, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
                handle_ = xSemaphoreCreateRecursiveMutexStatic(&storage_);
                state_.store(kReady, std::memory_order_release);
                break;
            }
            if (expected == kReady) {
                break;
            }
            vTaskDelay(1); // 创建者可能被抢占：让出 1 tick 后重试（state_ 尚未发布）
        }
        if (handle_ != nullptr) {
            (void)xSemaphoreTakeRecursive(handle_, portMAX_DELAY);
        }
    }
    /** @brief 释放互斥量；初始化失败（handle_ 为空）时为空操作。 @note 任意任务可调用，不阻塞；不可在 ISR 调用。 */
    void unlock() noexcept
    {
        if (handle_ != nullptr) {
            (void)xSemaphoreGiveRecursive(handle_);
        }
    }

private:
    static constexpr uint32_t kUninit = 0U;
    static constexpr uint32_t kIniting = 1U;
    static constexpr uint32_t kReady = 2U;

    StaticSemaphore_t storage_{};
    SemaphoreHandle_t handle_ = nullptr; // kReady 之后只读
    std::atomic<uint32_t> state_{kUninit};
};
#else
using OutLock = std::recursive_mutex;
thread_local size_t s_host_lock_depth = 0U;
thread_local bool s_host_tap_muted = false;
#endif

/** 作用域加锁（不用 std::lock_guard，避免目标板拉入 <mutex>）。 */
class Guard {
public:
    /**
     * @brief  加锁，析构时释放
     * @param  lock: 输出互斥；构造时加锁，可能阻塞
     * @note   任意任务可构造；持锁期间不可在 ISR 中调用。
     */
    explicit Guard(OutLock &lock) noexcept : lock_(lock)
    {
        lock_.lock();
    }
    /** @brief 释放构造时拿到的锁。 @note 必须与构造函数在同一任务；不阻塞。 */
    ~Guard()
    {
        lock_.unlock();
    }
    Guard(const Guard &) = delete;
    Guard &operator=(const Guard &) = delete;
    Guard(Guard &&) = delete;
    Guard &operator=(Guard &&) = delete;

private:
    OutLock &lock_;
};

OutLock s_lock;
#if defined(ESP_PLATFORM)
constinit size_t s_lock_depth = 0U;
constinit TaskHandle_t s_owner_task = nullptr;
#endif
std::array<char, kOutLineMax> s_fmt{};
std::array<char, kXlatMax> s_xlat{};
constinit std::array<char, kTapOverflowMax> s_tap_fmt{};

/**
 * @brief 进入统一输出提交区并记录当前持有任务身份
 * @note 调用方必须已持有 s_lock。
 */
void beginOutput() noexcept
{
#if defined(ESP_PLATFORM)
    s_owner_task = xTaskGetCurrentTaskHandle();
    ++s_lock_depth;
#else
    ++s_host_lock_depth;
#endif
}

/**
 * @brief 离开统一输出提交区，最外层释放持有者记录
 * @note 调用方必须已持有 s_lock。
 */
void endOutput() noexcept
{
#if defined(ESP_PLATFORM)
    if (s_lock_depth > 0U) {
        --s_lock_depth;
    }
    if (s_lock_depth == 0U) {
        s_owner_task = nullptr;
    }
#else
    if (s_host_lock_depth > 0U) {
        --s_host_lock_depth;
    }
#endif
}

/**
 * @brief 判断当前任务是否已在输出提交区内（同任务重入）
 * @retval true 当前任务重入，应拒绝嵌套日志
 * @retval false 非同任务重入
 * @note 调用方必须已持有 s_lock。
 */
bool currentOwnsOutput() noexcept
{
#if defined(ESP_PLATFORM)
    return (s_lock_depth != 0U) && (s_owner_task == xTaskGetCurrentTaskHandle());
#else
    return s_host_lock_depth != 0U;
#endif
}

/**
 * @brief 判断当前任务是否处于 Tap 屏蔽期
 * @retval true 当前任务不应进入 Tap
 * @retval false 允许进入 Tap
 * @note 无锁原子读取，不阻塞。
 */
bool tapMuted() noexcept
{
#if defined(ESP_PLATFORM)
    const uintptr_t muted = s_muted_task.load(std::memory_order_acquire);
    return (muted != 0U) && (muted == std::bit_cast<uintptr_t>(xTaskGetCurrentTaskHandle()));
#else
    return s_host_tap_muted;
#endif
}

/**
 * @brief 在持锁路径向 Tap 投递原始字节
 * @param text: 原始输出字节
 * @param len: 字节数
 * @note 调用方必须已持有 s_lock；回调不得阻塞。
 */
void tapLocked(const char *text, size_t len) noexcept
{
    if ((s_tap != nullptr) && !tapMuted() && (text != nullptr) && (len != 0U)) {
        s_tap(s_tap_ctx, text, len);
    }
}

/**
 * @brief  写 stdout，保持与原 printf 路径一致（VFS 负责行尾转换）
 * @param  text: 文本
 * @param  len: 字节数
 * @note   sink 未安装时的回落路径；可能阻塞在 VFS 写出，调用方已持锁。
 */
void writeStdout(const char *text, size_t len) noexcept
{
    (void)std::fwrite(text, 1U, len, stdout);
}

/**
 * @brief  持锁把文本交给输出端，按 crlf 设置转换行尾
 * @param  text: 文本；nullptr 或 len 为 0 时直接返回
 * @param  len: 字节数
 * @note   调用方必须已持有 s_lock；可能阻塞在输出端或 VFS。
 */
void emitLocked(const char *text, size_t len) noexcept
{
    if ((text == nullptr) || (len == 0U)) {
        return;
    }
    tapLocked(text, len);
    const std::span<const char> src{text, len};
    if (s_sink == nullptr) {
        writeStdout(src.data(), src.size());
        return;
    }
    // linenoise 的提示符/回显和回落路径仍走 stdout，先冲刷，保证顺序。
    (void)std::fflush(stdout);
    if (!s_crlf) {
        s_sink(src.data(), src.size());
        s_prev = src.back();
        return;
    }
    size_t used = 0U;
    for (const char c : src) {
        if ((used + 2U) > s_xlat.size()) {
            s_sink(s_xlat.data(), used);
            used = 0U;
        }
        if ((c == '\n') && (s_prev != '\r')) {
            s_xlat[used] = '\r';
            ++used;
        }
        s_xlat[used] = c;
        ++used;
        s_prev = c;
    }
    s_sink(s_xlat.data(), used);
}

/**
 * @brief  持锁格式化后输出；超长时整条交给 stdout（VFS 逐字节，慢但不截断），同时向 Tap 投递
 * @param  fmt: printf 格式串，非空（调用方已校验）
 * @param  args: 参数列表；副本留给超长回落路径，原列表被 vsnprintf 消费
 * @retval >=0 vsnprintf 报告的长度
 * @retval <0  格式化失败，未输出
 * @note   调用方必须已持有 s_lock；可能阻塞。
 */
int vprintfLocked(const char *fmt, va_list args) noexcept
{
    va_list tapCopy;
    va_list stdoutCopy;
    va_copy(tapCopy, args);
    va_copy(stdoutCopy, args);
    const int n = std::vsnprintf(s_fmt.data(), s_fmt.size(), fmt, args);
    if ((n >= 0) && (static_cast<size_t>(n) < s_fmt.size())) {
        emitLocked(s_fmt.data(), static_cast<size_t>(n));
    } else if (n >= 0) {
        if ((s_tap != nullptr) && !tapMuted()) {
            const int tapLen = std::vsnprintf(s_tap_fmt.data(), s_tap_fmt.size(), fmt, tapCopy);
            if (tapLen > 0) {
                tapLocked(s_tap_fmt.data(),
                          std::min(static_cast<size_t>(tapLen), s_tap_fmt.size() - 1U));
            }
        }
        (void)std::fflush(stdout);
        (void)std::vfprintf(stdout, fmt, stdoutCopy);
        (void)std::fflush(stdout);
        s_prev = '\n';
    }
    va_end(stdoutCopy);
    va_end(tapCopy);
    return n;
}

} // namespace

void setOutSink(OutSink sink, bool crlf) noexcept
{
    const Guard guard(s_lock);
    s_sink = sink;
    s_crlf = crlf;
    s_prev = '\n';
}

void setOutTap(OutTap tap, void *ctx) noexcept
{
    const Guard guard(s_lock);
    s_tap = tap;
    s_tap_ctx = ctx;
}

void setOutTapMutedTask(void *taskHandle) noexcept
{
#if defined(ESP_PLATFORM)
    s_muted_task.store(std::bit_cast<uintptr_t>(taskHandle), std::memory_order_release);
#else
    s_host_tap_muted = (taskHandle != nullptr);
#endif
}

void outWrite(const char *text, size_t len) noexcept
{
    const Guard guard(s_lock);
    beginOutput();
    emitLocked(text, len);
    endOutput();
}

void outVprintf(const char *fmt, va_list args) noexcept
{
    if (fmt == nullptr) {
        return;
    }
    const Guard guard(s_lock);
    beginOutput();
    (void)vprintfLocked(fmt, args);
    endOutput();
}

void outPrintf(const char *fmt, ...) noexcept
{
    va_list args;
    va_start(args, fmt);
    outVprintf(fmt, args);
    va_end(args);
}

int outLogVprintf(const char *fmt, va_list args) noexcept
{
    if (fmt == nullptr) {
        return 0;
    }
    const Guard guard(s_lock);
    if (currentOwnsOutput()) {
        return -1; // 同任务重入：缓冲正在使用，交回调用方
    }
    beginOutput();
    const int n = vprintfLocked(fmt, args);
    endOutput();
    return n;
}

} // namespace cli
