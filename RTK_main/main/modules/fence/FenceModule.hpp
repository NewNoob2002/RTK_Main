// 本地围栏执行器、指示器和有界提交入口。
// 由 kLink 串行执行，控制台等任务可提交并等待结果，非 ISR。
#pragma once

#include <atomic>
#include <optional>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "AppConfig.hpp"
#include "cli/Console.hpp"
#include "core/Reply.hpp"
#include "fw/Result.hpp"
#include "modules/fence/FenceStore.hpp"
#if RTK_CELLULAR_ENABLED
#include "modules/net/MqttFence.hpp"
#endif
#include "proto/Frame.hpp"

namespace app {

namespace fence {
struct Status {
    uint32_t lastAlarmLatencyMs{};
    uint32_t maxAlarmLatencyMs{};
    uint32_t lastCrossingLatencyMs{};
    uint32_t maxCrossingLatencyMs{};
    uint32_t alarmTriggers{};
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
    /** @brief 提交写操作并等待完成。 @param op: 请求。 @param out: 业务结果。 @retval 投递和执行状态。 @note kLink 同步消费队列，其他任务可能阻塞，非 ISR。 */
    [[nodiscard]] fw::Status submit(const fence::FenceOp &op, fence::FenceResult &out) noexcept;
    /** @brief 同步浏览器时钟并刷新 MQTT 快照。 @param epochMs: Unix 毫秒。 @retval 当前生效时间与来源。 @note 仅 kLink，非 ISR。 */
    [[nodiscard]] fence::Stamp setHostTime(uint64_t epochMs) noexcept;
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

#if RTK_CELLULAR_ENABLED
    /** @brief 为 kNet 提供不阻塞的围栏端口。 @param wakeNet: 完成请求后从 kLink 唤醒 kNet 的非阻塞回调，可为空。 @retval 生命周期与模块相同的端口。 @note 仅启动期绑定，非 ISR。 */
    [[nodiscard]] mqtt::FencePort mqttPort(void (*wakeNet)() noexcept = nullptr) noexcept;
#endif

    /** @brief 读取已发布的围栏版本。 @retval 尚无可读版本时为空。 @note 任意任务可调用，临界区内只复制标量，非 ISR。 */
    [[nodiscard]] std::optional<uint32_t> publishedSetVersion() noexcept;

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
    /** @brief 选出的报警：槽位、报警类型、输出掩码与闪烁周期。 */
    struct Alarm {
        uint8_t slot{fence::kNoSlot};
        uint8_t type{};
        uint8_t mask{};
        uint16_t blink{fence::kDefaultBlink};
    };
    /** @brief 按报警类型优先级选出当前报警。 @param valid: 定位有效。 @retval 报警，无则 slot 为 kNoSlot。 */
    [[nodiscard]] Alarm selectAlarm(bool valid) const noexcept;
    /** @brief 播放报警提示并记录播放参数。 @param alarm: 选中的报警。 @param nowMs: 单调毫秒。 @note 仅 kLink。 */
    void playAlarm(const Alarm &alarm, uint32_t nowMs) noexcept;
    /** @brief 用新定位轮询各槽内外状态并记录越界。 @param point: 定位。 @param fixUpdateMs: 本次定位时刻。 @param nowMs: 单调毫秒。 @param age: 定位龄期。 @note 仅 kLink。 */
    void evaluateSlots(fence::Point point, uint32_t fixUpdateMs, uint32_t nowMs,
                       uint32_t age) noexcept;

    /** @brief 提交写队列。 @param op: 请求，空指针表示待处理 Nav 写。 @param out: 业务结果。 @retval 投递和执行状态。 */
    [[nodiscard]] fw::Status submitWrite(const fence::FenceOp *op,
                                         fence::FenceResult &out) noexcept;
    /** @brief 在写队列内执行一次写入并刷新状态。 @param op: 请求，空指针表示待处理 Nav 写。 @retval 业务结果。 @note 仅 kLink，access 回调内调用。 */
    [[nodiscard]] fence::FenceResult runWrite(const fence::FenceOp *op) noexcept;
    /** @brief 清除槽位判定状态并标记待发布。 @param slot: 已校验槽位。 @note 仅 kLink。 */
    void resetSlotState(uint8_t slot) noexcept;
    /** @brief 槽位写入成功后通知变更并复位判定。 @param out: 存储结果。 @param source: 来源。 @note 仅 kLink。 */
    void recordSlotWrite(const fence::FenceResult &out, fence::Src source) noexcept;
    /** @brief 处理 0x62 SET 控制帧。 @param frame: 请求。 @param payload: 应答区。 @param deferred: 延迟回调。 @retval 应答长度，延迟写为零。 @note 仅 kLink。 */
    [[nodiscard]] size_t navControl(const proto::FrameView &frame, std::span<uint8_t> payload,
                                    core::DeferredHook &deferred) noexcept;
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

#if RTK_CELLULAR_ENABLED
    /** @brief 处理 MQTT 请求、断线和事务到期。 @param nowMs: 单调毫秒。 @note 仅 kLink。 */
    void serveMqtt(uint32_t nowMs) noexcept;
    /** @brief 执行已准入的 MQTT 请求并刷新时间与槽位状态。 @param request: 请求。 @param nowMs: 开机毫秒。 @note 仅 kLink，写门控内调用。 */
    void executeMqtt(mqtt::Exchange &request, uint32_t nowMs) noexcept;
    /** @brief 处理成功的 MQTT 写入结果。 @param request: 请求。 @param result: 存储结果。 @note 仅 kLink。 */
    void applyMqttOk(const mqtt::Exchange &request, const fence::FenceResult &result) noexcept;
    /** @brief 向存储任务投递 MQTT 请求。 @param ctx: 模块。 @param req: 保持到 done 的交换区。 @retval 成功投递。 @note 仅 kNet。 */
    static bool postMqtt(void *ctx, mqtt::Exchange &req) noexcept;
    /** @brief 开始保留在线事件。 @param ctx: 模块。 @note 仅 kNet。 */
    static void connectMqtt(void *ctx) noexcept;
    /** @brief 断线并合并变更通知。 @param ctx: 模块。 @note 仅 kNet。 */
    static void disconnectMqtt(void *ctx) noexcept;
    /** @brief 清除已确认的变更通知。 @param ctx: 模块。 @param ver: 已确认的整套版本。 @note 仅 kNet。 */
    static void ackMqtt(void *ctx, uint32_t ver) noexcept;
    /** @brief 清除已确认的进出栏报警事件。 @param ctx: 模块。 @param seq: 已确认的报警序号。 @note 仅 kNet。 */
    static void ackAlarmMqtt(void *ctx, uint32_t seq) noexcept;
    /** @brief 复制 MQTT 状态。 @param ctx: 模块。 @param device: 设备状态。 @param stamp: 时钟。 @param event: 可选事件。 @note 仅 kNet。 */
    static void snapshotMqtt(void *ctx, mqtt::DeviceState &device, fence::Stamp &stamp,
                             mqtt::Event *event) noexcept;
    /** @brief 记录最后一次围栏变更。 @param result: 成功结果。 @param source: 写入方。 @param batch: 是否整套提交。 @note 仅 kLink。 */
    void changed(fence::FenceResult result, fence::Src source, bool batch) noexcept;
    /** @brief 发布 MQTT 版本及时间快照。 @note 启动期及 kLink；快照在各自的锁内复制。 */
    void publishMqttSnapshot() noexcept;
    /** @brief 记录确定的进出栏边界变化。 @param slot: 槽。 @param enter: 是否进入。 @param point: 定位。 @param stamp: 定位时间。 @note 仅 kLink。 */
    void boundary(uint8_t slot, bool enter, fence::Point point, fence::Stamp stamp) noexcept;

    struct ChangedEntry {
        uint64_t ms{};
        uint32_t ver{};
        uint32_t setVer{};
        uint8_t slot{}; // pushAlarm 总是写入有效槽号，全零初值保 s_app 落 .bss。
        fence::Src source{};
        fence::TimeSource timeSource{};
        bool pending{};
    };
    struct AlarmEntry {
        uint64_t ms{};
        fence::Point position{};
        uint32_t ver{};
        uint32_t seq{};
        uint8_t slot{}; // pushAlarm 总是写入有效槽号，全零初值保 s_app 落 .bss。
        uint8_t type{};
        fence::TimeSource timeSource{};
        uint8_t flags{}; // bit0: enter, bit1: alarm
    };
    struct MqttMailbox {
        mqtt::Exchange *pending{};
        ChangedEntry changed{};
        std::array<AlarmEntry, 8U> events{};
        fence::Stamp stamp{};
        uint32_t setVer{};
        uint32_t profileRev{};
        uint32_t session{};
        uint32_t queuedSession{};
        uint32_t servedSession{};
        uint32_t nextAlarmSeq{}; // init()/pushAlarm 保证从 1 起递增，全零初值保 s_app 落 .bss。
        uint8_t head{};
        uint8_t count{};
        bool online{};
        bool versionReadable{};

        /** @brief 队列尾部添加报警事件；满时覆盖最旧条目以保留离线期间最近事件。 @param entry: 报警条目。 */
        void pushAlarm(AlarmEntry entry) noexcept
        {
            if (nextAlarmSeq == 0U) {
                nextAlarmSeq = 1U;
            }
            entry.seq = nextAlarmSeq;
            nextAlarmSeq = nextAlarmSeq == UINT32_MAX ? 1U : nextAlarmSeq + 1U;
            if (count >= events.size()) {
                pop();
            }
            events[(head + count) % events.size()] = entry;
            ++count;
        }
        /** @brief 移除已确认发布的队首报警事件。 @note 持有队列锁且队列非空。 */
        void pop() noexcept
        {
            head = static_cast<uint8_t>((head + 1U) % events.size()); // 环只有八项。
            --count;
        }
    };
    MqttMailbox mqtt_{};
    void (*wakeNet_)() noexcept = nullptr; // 启动期绑定，运行中只读。
#else
    /** @brief 4G 未编入时的空实现。 @param nowMs: 忽略的单调毫秒。 */
    void serveMqtt([[maybe_unused]] uint32_t nowMs) noexcept {}
    /** @brief 4G 未编入时的空实现。 @param result: 忽略的结果。 @param source: 忽略的来源。 @param batch: 忽略的整套标志。 */
    void changed([[maybe_unused]] fence::FenceResult result, [[maybe_unused]] fence::Src source,
                 [[maybe_unused]] bool batch) noexcept
    {}
    /** @brief 4G 未编入时的空实现。 */
    void publishMqttSnapshot() noexcept {}
    /** @brief 4G 未编入时的空实现。 @param slot: 忽略的槽号。 @param enter: 忽略的进出标志。 @param point: 忽略的定位。 @param stamp: 忽略的时钟。 */
    void boundary([[maybe_unused]] uint8_t slot, [[maybe_unused]] bool enter,
                  [[maybe_unused]] fence::Point point, [[maybe_unused]] fence::Stamp stamp) noexcept
    {}
#endif
    std::array<uint8_t, proto::kMaxFrame> workspace_{};
    fence::FenceStore store_{fence::FenceStore::ZeroInit{}};
    std::atomic<TaskHandle_t> owner_{};
    std::array<Request *, 4> queue_{};
    fence::Status status_{.alarmSlot = 0U}; // init() 置 kNoSlot，全零初值保 s_app 落 .bss。
    std::array<fence::Inside, fence::kSlots> previous_{};
    std::array<uint16_t, fence::kSlots> crossingMs_{};
    std::array<uint16_t, fence::kSlots> readTimes_{};
    uint32_t lastReadMs_{};
    uint32_t fixMs_{};
    uint32_t alarmStartMs_{};
    uint16_t crossingMask_{}; // bit i 置位表示 crossingMs_[i] 存有有效首次越界低 16 位毫秒。
    uint16_t alarmBlink_{0U}; // init() 置 kDefaultBlink，全零初值保 s_app 落 .bss。
    uint8_t readHead_{};
    uint8_t readCount_{};
    uint8_t alarmMask_{};
    uint8_t alarmType_{};
    uint8_t nextSlot_{};
    bool dirty_{};
    bool alarmPlaying_{};
    bool alarmTriggerPending_{};
    fence::TimeBase time_{};
    // 工作区借用仅在队列回调内有效，避免占用持久化调用栈；全零初值保 s_app 落 .bss。
    fence::FenceOp navOperation_{
        .enabled = 0U, .outputs = 0U, .warnType = 0U, .fenceType = 0U, .outputFields = 0U};
    std::span<const uint8_t> navWritePayload_{};
    uint16_t navWriteId_{};
    NavDraft navDraft_{}; // 仅 kLink；断开连接时保留草稿供同名重试。
};

/** @brief 提供围栏控制台命令。 @retval 静态表，启动期调用。 */
[[nodiscard]] std::span<const cli::Cmd> fenceCmds() noexcept;
/** @brief 提供围栏控制台帮助。 @retval 静态表，启动期调用。 */
[[nodiscard]] std::span<const cli::Verb> fenceVerbs() noexcept;
} // namespace app
