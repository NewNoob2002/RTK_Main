// 本地围栏执行器、指示器和有界提交入口。
// 由 kLink 串行执行，控制台等任务可提交并等待结果，非 ISR。
#pragma once

#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "cli/Console.hpp"
#include "core/Reply.hpp"
#include "fw/Result.hpp"
#include "modules/fence/FenceStore.hpp"
#include "proto/Frame.hpp"

namespace app {

namespace fence {
struct Status {
    std::array<Inside, kSlots> slots{};
    uint32_t reads{};
    uint32_t maxReadUs{};
    uint8_t alarmSlot{kNoSlot};
    uint8_t alarmState{};
};
} // namespace fence

class FenceModule {
public:
    /** @brief 从 cfg NVS 加载围栏短索引。 @retval 模块启动结果；NVS 故障保留诊断。 */
    [[nodiscard]] fw::Result init() noexcept;
    /** @brief 绑定当前 kLink 任务。 @retval 模块启动结果。 */
    [[nodiscard]] fw::Result start() noexcept;
    /** @brief 处理挂起命令和新定位。 @param nowMs: 开机毫秒。 @note 仅 kLink。 */
    void poll(uint32_t nowMs) noexcept;
    /** @brief 提交写操作并等待完成。 @param op: 请求。 @param out: 业务结果。 @retval 投递和执行状态。 @note 任务调用，可能阻塞。 */
    [[nodiscard]] fw::Status submit(const fence::FenceOp &op, fence::FenceResult &out) noexcept;
    /** @brief 串行读取状态或 NVS。 @param action: 同步访问回调。 @param user: 调用方数据，须存续到返回。 @retval 执行状态。 @note 任务调用，可能阻塞。 */
    [[nodiscard]] fw::Status access(void (*action)(FenceModule &, void *) noexcept,
                                    void *user) noexcept;

    /** @brief 取得短索引。 @retval 仅 access 回调或 kLink 内借用。 */
    [[nodiscard]] const fence::FenceStore &store() const noexcept
    {
        return store_;
    }
    /** @brief 取得判定状态。 @retval 判定及读耗时。 @note 仅 access 回调或 kLink。 */
    [[nodiscard]] fence::Status status() const noexcept
    {
        return status_;
    }
    /** @brief 读取槽到共用缓冲。 @param slot: 槽号。 @param record: 输出视图，在此次访问内有效。 @retval 读取状态。 @note 仅 kLink。 */
    [[nodiscard]] fw::Status get(uint8_t slot, std::span<uint8_t> &record) noexcept;
    /** @brief Nav 0x0A 和围栏共享工作区。 @retval 可读写字节。 @note 仅启动装配和 kLink。 */
    [[nodiscard]] std::span<uint8_t> navBuffer() noexcept
    {
        return workspace_;
    }
    /** @brief 处理 Nav 围栏命令。 @param frame: 请求。 @param payload: 应答载荷。 @param deferred: SET 延迟回复。 @retval 载荷长度。 @note 仅 kLink。 */
    [[nodiscard]] size_t nav(const proto::FrameView &frame, std::span<uint8_t> payload,
                             core::DeferredHook &deferred) noexcept;

private:
    struct Request {
        void (*action)(FenceModule &, void *) noexcept;
        void *user;
        std::atomic<bool> done{};
    };

    struct NavDraft {
        std::array<fence::Point, fence::kMaxPoints> points{};
        std::array<char, fence::kNameBytes> name{};
        uint8_t count{};
        uint8_t enabled{};
        uint8_t outputs{};
        uint8_t warnType{};
    };

    /** @brief 顺序执行请求并通知调用方。 @note 仅 kLink。 */
    void drain() noexcept;
    /** @brief 借用长应答缓冲末端。 @retval 一条持久化记录空间。 @note 仅 kLink。 */
    [[nodiscard]] std::span<uint8_t> scratch() noexcept
    {
        return std::span{workspace_}.last(fence::kBlobBytes);
    }
    /** @brief 判定当前定位。 @param nowMs: 开机毫秒。 @note 仅 kLink。 */
    void update(uint32_t nowMs) noexcept;
    /** @brief 检查一个槽并记录读取耗时。 @param slot: 槽号。 @param point: 位置。 @param nowMs: 开机时间。 @retval 原始判定。 @note 仅 kLink。 */
    [[nodiscard]] fence::Inside locate(uint8_t slot, fence::Point point, uint32_t nowMs) noexcept;
    /** @brief 选出优先报警并发布结果。 @param valid: 定位是否有效。 @param nowMs: 开机毫秒。 @note 仅 kLink。 */
    void publish(bool valid, uint32_t nowMs) noexcept;

    /** @brief 提交写队列。 @param op: 请求，空指针表示待处理 Nav 写。 @param out: 业务结果。 @retval 投递和执行状态。 */
    [[nodiscard]] fw::Status submitWrite(const fence::FenceOp *op,
                                         fence::FenceResult &out) noexcept;
    /** @brief 将当前定位追加到手工草稿。 @retval 有效定位已添加或与末点相同。 @note 仅 kLink。 */
    [[nodiscard]] bool appendNavPoint() noexcept;
    /** @brief 借用解析器帧直到延迟写完成或取消。 @param frame: 请求。 @param deferred: 延迟回调。 @retval 立即应答长度为零。 @note 仅 kLink。 */
    [[nodiscard]] size_t deferNavWrite(const proto::FrameView &frame,
                                       core::DeferredHook &deferred) noexcept;
    /** @brief 在队列轮到 Nav 写时准备操作及暂存记录。 @param op: 输出操作。 @retval 输入有效时为真。 @note 仅 kLink。 */
    [[nodiscard]] bool prepareNavWrite(fence::FenceOp &op) noexcept;
    /** @brief 将手工草稿编码到工作区。 @retval 供本次写入借用的记录。 @note 仅 kLink。 */
    [[nodiscard]] std::span<const uint8_t> encodeNavDraft() noexcept;
    /** @brief 执行延迟 Nav 写并组帧。 @param reply: 回复输出。 @note 仅 kLink 的延迟回复轮询。 */
    void finishNavWrite(core::Reply &reply) noexcept;

    std::array<uint8_t, proto::kMaxFrame> workspace_{};
    fence::FenceStore store_{};
    std::atomic<TaskHandle_t> owner_{};
    portMUX_TYPE queueMux_ = portMUX_INITIALIZER_UNLOCKED;
    std::array<Request *, 4> queue_{};
    fence::Status status_{};
    std::array<fence::Inside, fence::kSlots> previous_{};
    std::array<uint16_t, fence::kSlots> readTimes_{};
    uint32_t lastReadMs_{};
    uint32_t fixMs_{};
    uint32_t alarmStartMs_{};
    uint8_t readHead_{};
    uint8_t readCount_{};
    uint8_t alarmMask_{};
    uint8_t alarmType_{};
    uint8_t nextSlot_{};
    bool dirty_{};
    fence::TimeBase time_{};
    fence::FenceOp navOperation_{}; // 工作区借用仅在队列回调内有效，避免占用持久化调用栈。
    std::span<const uint8_t> navWritePayload_{};
    uint16_t navWriteId_{};
    bool alarmPlaying_{};
    NavDraft navDraft_{}; // 仅 kLink；断开连接时保留草稿供同名重试。
};

/** @brief 提供围栏控制台命令。 @retval 静态表，启动期调用。 */
[[nodiscard]] std::span<const cli::Cmd> fenceCmds() noexcept;
/** @brief 提供围栏控制台帮助。 @retval 静态表，启动期调用。 */
[[nodiscard]] std::span<const cli::Verb> fenceVerbs() noexcept;
} // namespace app
