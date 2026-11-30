// 外供存储的单写多读优先级记录环，供文本流使用。
// 任务上下文使用，注入锁保护元数据，不分配堆，非 ISR 安全。
#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

#include "fw/FanoutRing.hpp"

namespace fw {

template <size_t Types, class Policy> class PriorityFanoutRing {
    static_assert(Types <= std::numeric_limits<FanoutMask>::digits);
    static constexpr size_t kHeaderBytes = kFanoutTypedHeaderBytes;

public:
    using Notify = void (*)(void *) noexcept;

    struct ReaderPeaks {
        size_t lag = 0;
        size_t hwm = 0;
        uint32_t overwritten = 0;
        uint32_t skipped = 0;
        bool attached = false;
    };

    struct Peaks {
        std::array<uint16_t, Types> maxRecord{};
        std::array<uint32_t, Types> oversize{};
        size_t hwm = 0;
        uint32_t overwritten = 0;
        uint32_t full = 0;
        std::array<ReaderPeaks, kFanoutMaxReaders> readers{};
    };

    constexpr PriorityFanoutRing() noexcept = default;
    PriorityFanoutRing(const PriorityFanoutRing &) = delete;
    PriorityFanoutRing &operator=(const PriorityFanoutRing &) = delete;
    ~PriorityFanoutRing() = default;

    /** @brief 绑定外供存储与锁。仅启动期，非 ISR。
     * @param storage: 存储。 @param maxRecord: 单条负载上限。 @param lock: 注入锁。
     * @retval kOk 成功。 @retval kInvalidArg 参数非法。 @retval kInvalidState 已初始化。 */
    [[nodiscard]] Result initTyped(std::span<uint8_t> storage, size_t maxRecord,
                                   const LockOps &lock) noexcept
    {
        if (!storage_.empty()) {
            return Result::kInvalidState;
        }
        if (maxRecord == 0U || maxRecord > UINT16_MAX ||
            storage.size() < maxRecord + kHeaderBytes ||
            ((lock.lock == nullptr) != (lock.unlock == nullptr))) {
            return Result::kInvalidArg;
        }
        lock_ = lock;
        storage_ = storage;
        max_record_ = maxRecord;
        return Result::kOk;
    }

    /** @brief 从当前头登记读者。任务安全，回调在写者锁外执行，ctx 须存活至写者静止。
     * @param mask: 类型位图。 @param id: 成功时返回槽号。
     * @param notify: 非阻塞通知。 @param ctx: 通知上下文。
     * @retval kOk 成功。 @retval kNoSpace 无可用槽。 @retval kInvalidState 未初始化。 */
    [[nodiscard]] Result attach(FanoutMask mask, uint8_t &id, Notify notify = nullptr,
                                void *ctx = nullptr) noexcept
    {
        if (storage_.empty()) {
            return Result::kInvalidState;
        }
        const LockGuard guard(lock_);
        for (size_t i = 0; i < readers_.size(); ++i) {
            auto &reader = readers_[i];
            if (!reader.attached && reader.generation != UINT32_MAX) {
                const auto generation = reader.generation + 1U;
                reader = {};
                reader.attached = true;
                reader.generation = generation;
                reader.tail = head_;
                reader.mask = mask;
                reader.notify = notify;
                reader.ctx = ctx;
                // i 小于固定读者槽数 4，可以无损窄化。
                id = static_cast<uint8_t>(i);
                return Result::kOk;
            }
        }
        return Result::kNoSpace;
    }

    /** @brief 注销静止读者。任务安全。 @param id: 槽号。
     * @retval kOk 成功。 @retval kInvalidArg 槽无效。 @retval kBusy 有租约。 */
    [[nodiscard]] Result detach(uint8_t id) noexcept
    {
        const LockGuard guard(lock_);
        if (id >= readers_.size() || !readers_[id].attached) {
            return Result::kInvalidArg;
        }
        auto &reader = readers_[id];
        if (reader.pinned) {
            return Result::kBusy;
        }
        reader.attached = false;
        return Result::kOk;
    }

    /** @brief 更新订阅。掩码变化时丢弃旧队列，已开始的租约结束后生效。任务安全。
     * @param id: 槽号。 @param mask: 订阅位图。
     * @param requested: 各类型订阅周期。 @param applied: 各类型模块周期。
     * @retval kOk 成功。 @retval kInvalidArg 槽无效。 */
    [[nodiscard]] Result setMask(uint8_t id, FanoutMask mask,
                                 const std::array<uint32_t, Types> &requested = {},
                                 const std::array<uint32_t, Types> &applied = {}) noexcept
    {
        const LockGuard guard(lock_);
        if (id >= readers_.size() || !readers_[id].attached) {
            return Result::kInvalidArg;
        }
        auto &reader = readers_[id];
        if (reader.mask != mask) {
            reader.mask = mask;
            reader.flush = reader.pinned;
            if (!reader.pinned) {
                reader.tail = head_;
            }
            reader.armed = 0;
        }
        for (size_t i = 0; i < Types; ++i) {
            const auto ps = requested[i];
            const auto pm = applied[i];
            const auto period = (pm != 0U && ps > pm) ? ps - pm / 2U : 0U;
            if (reader.periodMs[i] != period) {
                reader.periodMs[i] = period;
                reader.armed &= ~(FanoutMask{1U} << i);
            }
        }
        return Result::kOk;
    }

    /** @brief 写入整条记录并在锁外通知命中读者。仅写者任务。
     * @param type: 类型。 @param payload: 外部负载。
     * @retval kOk 成功或无订阅。 @retval kInvalidArg 长度或类型无效。
     * @retval kInvalidState 未初始化。 @retval kNoSpace 高优先级或 pin 占满。 */
    [[nodiscard]] Result write(uint8_t type, std::span<const uint8_t> payload) noexcept
    {
        if (storage_.empty()) {
            return Result::kInvalidState;
        }
        struct Notification {
            Notify fn = nullptr;
            void *ctx = nullptr;
        };
        std::array<Notification, kFanoutMaxReaders> notifications{};
        {
            const LockGuard guard(lock_);
            if (type >= Types || payload.empty() || payload.size() > max_record_) {
                ++writer_.base.rejected;
                if (type < Types && payload.size() > max_record_) {
                    ++writer_.oversizeDrop;
                    ++oversize_[type];
                }
                return Result::kInvalidArg;
            }
            const auto bit = FanoutMask{1U} << type;
            bool subscribed = false;
            for (size_t i = 0; i < readers_.size(); ++i) {
                const auto &reader = readers_[i];
                if (reader.attached && (reader.mask & bit) != 0U) {
                    subscribed = true;
                    notifications[i] = {reader.notify, reader.ctx};
                }
            }
            if (!subscribed) {
                ++writer_.noSubscriber;
                return Result::kOk;
            }
            // initTyped 已限制长度字段为 16 位。
            const auto len = static_cast<uint16_t>(payload.size());
            max_record_by_type_[type] = std::max(max_record_by_type_[type], len);
            const size_t need = kHeaderBytes + len;
            if (storage_.size() - head_ < need && !makeSpace(type, need)) {
                ++full_;
                if (type == Policy::kProtectedType) {
                    ++protected_drops_;
                }
                return Result::kNoSpace;
            }
            append(type, payload);
        }
        for (const auto &notify : notifications) {
            if (notify.fn != nullptr) {
                notify.fn(notify.ctx);
            }
        }
        return Result::kOk;
    }

    /** @brief 租借下一条匹配的记录。每读者仅一个消费任务。
     * @param id: 读者槽。 @param view: 借出的视图。 @param nowMs: 读侧时钟。
     * @param blocked: 当前被质量门阻断的类型位图。 @param skippedByType: 可选输出，本轮分类型跳过数。
     * @retval kOk 已借出。 @retval kNotFound 无可读记录。
     * @retval kInvalidArg 槽无效。 @retval kBusy 已有租约。 @retval kInvalidState 租约序号耗尽。 */
    [[nodiscard]] Result peek(uint8_t id, FanoutView &view, uint32_t nowMs = 0U,
                              FanoutMask blocked = 0U,
                              std::span<uint32_t> skippedByType = {}) noexcept
    {
        view = {};
        const LockGuard guard(lock_);
        if (id >= readers_.size() || !readers_[id].attached) {
            return Result::kInvalidArg;
        }
        auto &reader = readers_[id];
        if (reader.pinned) {
            return Result::kBusy;
        }
        while (reader.tail < head_) {
            const auto type = typeAt(reader.tail);
            const auto bit = FanoutMask{1U} << type;
            if ((reader.mask & bit) == 0U) {
                reader.tail += totalAt(reader.tail);
                ++reader.filtered;
                continue;
            }
            if ((blocked & bit) != 0U || ((reader.armed & bit) != 0U &&
                                          nowMs - reader.lastMs[type] < reader.periodMs[type])) {
                reader.tail += totalAt(reader.tail);
                ++reader.skipped;
                if (type < skippedByType.size()) {
                    ++skippedByType[type];
                }
                continue;
            }
            if (reader.serial == UINT32_MAX) {
                return Result::kInvalidState;
            }
            reader.pinned = true;
            view = {{reader.generation, ++reader.serial, id},
                    type,
                    storage_.subspan(reader.tail + kHeaderBytes, lengthAt(reader.tail)),
                    {}};
            return Result::kOk;
        }
        return Result::kNotFound;
    }

    /** @brief 消费匹配租约并记录发送时刻。仅对应读者任务。
     * @param lease: 租约。 @param nowMs: 读侧时钟。 @retval 操作结果。 */
    [[nodiscard]] Result commit(const FanoutLease &lease, uint32_t nowMs = 0U) noexcept
    {
        return finish(lease, true, nowMs);
    }

    /** @brief 释放租约，保留记录重试。仅对应读者任务。
     * @param lease: 租约。 @retval 操作结果。 */
    [[nodiscard]] Result cancel(const FanoutLease &lease) noexcept
    {
        return finish(lease, false, 0U);
    }

    /** @brief 返回写者统计快照。任务安全。 @retval 写者统计。 */
    [[nodiscard]] FanoutTypedWriterStats typedWriterStats() const noexcept
    {
        const LockGuard guard(lock_);
        return writer_;
    }

    /** @brief 返回读者统计快照。任务安全。 @param id: 读者槽。 @retval 读者统计。 */
    [[nodiscard]] FanoutTypedReaderStats typedReaderStats(uint8_t id) const noexcept
    {
        const LockGuard guard(lock_);
        if (id >= readers_.size() || !readers_[id].attached) {
            return {};
        }
        const auto &reader = readers_[id];
        return {reader.stats, reader.filtered, reader.pinnedDrop};
    }

    /** @brief 读取最高优先级类型的累计丢弃数。任务安全。 @retval 丢弃数。 */
    [[nodiscard]] uint32_t ggaDropCount() const noexcept
    {
        const LockGuard guard(lock_);
        return protected_drops_;
    }

    /** @brief 复制诊断窗口。任务安全。 @retval 诊断快照。 */
    [[nodiscard]] Peaks peaks() const noexcept
    {
        const LockGuard guard(lock_);
        Peaks result{max_record_by_type_,      oversize_, writer_.highWaterBytes,
                     writer_.base.overwritten, full_,     {}};
        for (size_t i = 0; i < readers_.size(); ++i) {
            const auto &r = readers_[i];
            result.readers[i] = {r.attached ? head_ - r.tail : 0U, r.hwm,
                                 r.stats.dropped - r.droppedBase, r.skipped - r.skippedBase,
                                 r.attached};
        }
        return result;
    }

    /** @brief 复位诊断窗口并保留现有数据。任务安全。 */
    void resetPeaks() noexcept
    {
        const LockGuard guard(lock_);
        max_record_by_type_.fill(0);
        oversize_.fill(0);
        writer_.oversizeDrop = 0;
        writer_.base.overwritten = 0;
        writer_.highWaterBytes = 0;
        full_ = 0;
        for (auto &r : readers_) {
            r.hwm = r.attached ? head_ - r.tail : 0U;
            r.droppedBase = r.stats.dropped;
            r.skippedBase = r.skipped;
            writer_.highWaterBytes = std::max(writer_.highWaterBytes, r.hwm);
        }
    }

private:
    struct Reader {
        size_t tail = 0;
        size_t hwm = 0;
        Notify notify = nullptr;
        void *ctx = nullptr;
        FanoutMask mask = 0;
        FanoutMask armed = 0;
        FanoutReaderStats stats{};
        std::array<uint32_t, Types> periodMs{};
        std::array<uint32_t, Types> lastMs{};
        uint32_t generation = 0;
        uint32_t serial = 0;
        uint32_t filtered = 0;
        uint32_t pinnedDrop = 0;
        uint32_t skipped = 0;
        uint32_t droppedBase = 0;
        uint32_t skippedBase = 0;
        bool attached = false;
        bool pinned = false;
        bool flush = false;
    };

    /** @brief 读取长度头。调用者持锁。 @param pos: 记录偏移。 @retval 负载字节数。 */
    [[nodiscard]] size_t lengthAt(size_t pos) const noexcept
    {
        return size_t{storage_[pos]} | (size_t{storage_[pos + 1U]} << 8U);
    }

    /** @brief 读取类型头。调用者持锁。 @param pos: 记录偏移。 @retval 类型。 */
    [[nodiscard]] uint8_t typeAt(size_t pos) const noexcept
    {
        return storage_[pos + kFanoutHeaderBytes];
    }

    /** @brief 读取记录大小。调用者持锁。 @param pos: 记录偏移。 @retval 含头字节数。 */
    [[nodiscard]] size_t totalAt(size_t pos) const noexcept
    {
        return kHeaderBytes + lengthAt(pos);
    }

    /** @brief 移动负载并更新读者边界。调用者持锁，移动区间后无 pin。
     * @param pos: 空洞起始位置。 @param bytes: 要回收的字节数。 */
    void reclaim(size_t pos, size_t bytes) noexcept
    {
        std::memmove(storage_.subspan(pos).data(), storage_.subspan(pos + bytes).data(),
                     head_ - pos - bytes);
        head_ -= bytes;
        for (auto &r : readers_) {
            if (r.attached && r.tail > pos) {
                r.tail -= bytes;
            }
        }
    }

    /** @brief 回收已读前缀，必要时按类型优先级淘汰。调用者持锁。
     * @param type: 新记录类型。 @param need: 新记录含头字节数。 @retval 是否腾出空间。 */
    [[nodiscard]] bool makeSpace(uint8_t type, size_t need) noexcept
    {
        size_t oldest = head_;
        size_t afterPins = 0;
        for (const auto &r : readers_) {
            if (r.attached) {
                oldest = std::min(oldest, r.tail);
                if (r.pinned) {
                    afterPins = std::max(afterPins, r.tail + totalAt(r.tail));
                }
            }
        }
        if (afterPins == 0U && oldest != 0U) {
            reclaim(0U, oldest);
            oldest = 0U;
        }
        const size_t start = std::max(oldest, afterPins);
        size_t limit = start;
        const auto priority = Policy::priority(type);
        const bool preserveProtected =
            type == Policy::kProtectedType && priority != 0U &&
            // 此处分支已确认优先级大于零，减一后仍在 uint8_t 范围内。
            findReclaimLimit(start, need, static_cast<uint8_t>(priority - 1U), limit);
        if (!preserveProtected && !findReclaimLimit(start, need, priority, limit)) {
            if (afterPins != 0U) {
                ++writer_.pinnedDrop;
                for (auto &r : readers_) {
                    if (r.pinned) {
                        ++r.pinnedDrop;
                    }
                }
            }
            return false;
        }
        evictUntilFit(start, limit, need);
        return true;
    }

    /** @brief 找到能容纳新记录的最小读者区间。调用者持锁。
     * @param start: 可淘汰区间起点。 @param need: 新记录含头字节数。
     * @param maxPriority: 可淘汰的最高优先级。 @param limit: 成功时返回区间终点。
     * @retval 是否存在足够空间。 */
    [[nodiscard]] bool findReclaimLimit(size_t start, size_t need, uint8_t maxPriority,
                                        size_t &limit) const noexcept
    {
        size_t available = storage_.size() - head_;
        limit = start;
        // 先只考虑最落后读者看得到的前缀。空间不足时才扩大到下一组读者。
        while (limit < head_ && available < need) {
            size_t next = head_;
            for (const auto &r : readers_) {
                if (r.attached && r.tail > limit) {
                    next = std::min(next, r.tail);
                }
            }
            for (size_t pos = limit; pos < next; pos += totalAt(pos)) {
                if (Policy::priority(typeAt(pos)) <= maxPriority) {
                    available += totalAt(pos);
                }
            }
            limit = next;
        }
        return available >= need;
    }

    /** @brief 按保留优先级回收记录并更新受影响读者的边界。调用者持锁。
     * @param start: 已验证可回收区间的起点。 @param limit: 区间终点。
     * @param need: 新记录含头字节数。 */
    void evictUntilFit(size_t start, size_t limit, size_t need) noexcept
    {
        while (storage_.size() - head_ < need) {
            size_t victim = start;
            for (size_t pos = start; pos < limit; pos += totalAt(pos)) {
                if (Policy::priority(typeAt(pos)) < Policy::priority(typeAt(victim))) {
                    victim = pos;
                }
            }
            const auto victimType = typeAt(victim);
            const auto bit = FanoutMask{1U} << victimType;
            for (auto &r : readers_) {
                if (r.attached && r.tail <= victim && (r.mask & bit) != 0U) {
                    ++r.stats.dropped;
                }
            }
            ++writer_.base.overwritten;
            if (victimType == Policy::kProtectedType) {
                ++protected_drops_;
            }
            const size_t bytes = totalAt(victim);
            reclaim(victim, bytes);
            limit -= bytes;
        }
    }

    /** @brief 发布整条记录并更新使用量。调用者持锁。
     * @param type: 记录类型。 @param payload: 已校验的外部负载。 */
    void append(uint8_t type, std::span<const uint8_t> payload) noexcept
    {
        const size_t len = payload.size();
        // 写者验证过 len，上下字节各取 8 位。
        constexpr size_t kLowByteMask = 0xffU;
        storage_[head_] = static_cast<uint8_t>(len & kLowByteMask);
        storage_[head_ + 1U] = static_cast<uint8_t>(len >> 8U);
        storage_[head_ + 2U] = type;
        std::memcpy(storage_.subspan(head_ + kHeaderBytes).data(), payload.data(), len);
        head_ += kHeaderBytes + len;
        ++writer_.base.records;
        writer_.base.bytes += static_cast<uint32_t>(len);
        for (auto &r : readers_) {
            if (r.attached) {
                while (!r.pinned && r.tail < head_ &&
                       (r.mask & (FanoutMask{1U} << typeAt(r.tail))) == 0U) {
                    r.tail += totalAt(r.tail);
                    ++r.filtered;
                }
                r.hwm = std::max(r.hwm, head_ - r.tail);
                writer_.highWaterBytes = std::max(writer_.highWaterBytes, r.hwm);
            }
        }
    }

    /** @brief 校验并完成租约。任务安全。 @param lease: 租约。
     * @param consume: 是否消费。 @param nowMs: 读侧时间。 @retval 操作结果。 */
    [[nodiscard]] Result finish(const FanoutLease &lease, bool consume, uint32_t nowMs) noexcept
    {
        const LockGuard guard(lock_);
        if (lease.readerId >= readers_.size()) {
            return Result::kInvalidArg;
        }
        auto &r = readers_[lease.readerId];
        if (!r.pinned || r.generation != lease.generation || r.serial != lease.serial) {
            return Result::kInvalidArg;
        }
        if (consume) {
            const auto type = typeAt(r.tail);
            const auto len = lengthAt(r.tail);
            r.tail += kHeaderBytes + len;
            ++r.stats.records;
            // 记录头只保存 16 位长度。
            r.stats.bytes += static_cast<uint32_t>(len);
            if (!r.flush && r.periodMs[type] != 0U) {
                r.lastMs[type] = nowMs;
                r.armed |= FanoutMask{1U} << type;
            }
        }
        r.pinned = false;
        if (r.flush) {
            r.tail = head_;
            r.flush = false;
        }
        return Result::kOk;
    }

    LockOps lock_{};
    std::span<uint8_t> storage_{};
    size_t max_record_ = 0;
    size_t head_ = 0;
    std::array<Reader, kFanoutMaxReaders> readers_{};
    FanoutTypedWriterStats writer_{};
    std::array<uint16_t, Types> max_record_by_type_{};
    std::array<uint32_t, Types> oversize_{};
    uint32_t full_ = 0;
    uint32_t protected_drops_ = 0;
};

} // namespace fw
