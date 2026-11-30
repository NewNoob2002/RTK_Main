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
    static_assert(Policy::kProtectedType < Types);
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
            storage.size() < maxRecord + kHeaderBytes || storage.size() > SIZE_MAX / 2U ||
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
                // 槽的统计已在 detach 时冻结，复用时只清会话状态。
                reader.periodMs.fill(0U);
                reader.armed = 0U;
                reader.serial = 0U;
                reader.retry = false;
                reader.attached = true;
                ++reader.generation;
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
        // 读者统计留在槽内，断线及槽复用均不会抹去当期证据。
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
            reader.armed &= mask;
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
        if (!validWrite(type, payload.size())) {
            return Result::kInvalidArg;
        }
        const auto bit = FanoutMask{1U} << type;
        if (!hasSubscriber(bit)) {
            return Result::kOk;
        }
        const size_t need = kHeaderBytes + payload.size();
        auto space = planSpace(type, need);
        if (space.result == Result::kOk) {
            trimPrefix(space);
            writeRecord(type, payload);
        }
        publishWrite(space, type, payload.size());
        return space.result == Result::kBusy ? Result::kNoSpace : space.result;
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
        // 每次取锁只读一条记录头，且每轮最多扫描一环。
        for (size_t budget = storage_.size() / (kHeaderBytes + 1U); budget != 0U; --budget) {
            const LockGuard guard(lock_);
            if (id >= readers_.size() || !readers_[id].attached) {
                return Result::kInvalidArg;
            }
            auto &reader = readers_[id];
            if (reader.pinned) {
                return Result::kBusy;
            }
            if (editing_ && reader.tail == edit_begin_) {
                reader.retry = true;
                return Result::kBusy;
            }
            if (reader.tail == head_) {
                break;
            }
            const auto type = typeAt(reader.tail);
            const auto bit = FanoutMask{1U} << type;
            if ((reader.mask & bit) == 0U) {
                reader.tail = advance(reader.tail, totalAt(reader.tail));
                ++reader.filtered;
                continue;
            }
            if ((blocked & bit) != 0U || ((reader.armed & bit) != 0U &&
                                          nowMs - reader.lastMs[type] < reader.periodMs[type])) {
                reader.tail = advance(reader.tail, totalAt(reader.tail));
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
            const auto payload = advance(reader.tail, kHeaderBytes);
            const auto len = lengthAt(reader.tail);
            view = {{reader.generation, ++reader.serial, id}, type, segment(payload, len), {}};
            view.second = storage_.first(len - view.first.size());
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
        if (id >= readers_.size()) {
            return {};
        }
        const auto &reader = readers_[id];
        return {reader.stats, reader.filtered, reader.pinnedDrop};
    }

    /** @brief 汇总各读者槽累计统计，含已退役会话。任务安全。 @retval 读者累计统计。 */
    [[nodiscard]] FanoutTypedReaderStats readerTotals() const noexcept
    {
        const LockGuard guard(lock_);
        FanoutTypedReaderStats result{};
        for (const auto &r : readers_) {
            result.base.records += r.stats.records;
            result.base.bytes += r.stats.bytes;
            result.base.dropped += r.stats.dropped;
            result.filtered += r.filtered;
            result.pinnedDrop += r.pinnedDrop;
        }
        return result;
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
        Peaks result{max_record_by_type_,
                     oversize_,
                     window_hwm_,
                     writer_.base.overwritten - overwritten_base_,
                     full_,
                     {}};
        for (size_t i = 0; i < readers_.size(); ++i) {
            const auto &r = readers_[i];
            result.readers[i] = {r.attached ? distance(head_, r.tail) : 0U, r.hwm,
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
        overwritten_base_ = writer_.base.overwritten;
        window_hwm_ = 0;
        full_ = 0;
        for (auto &r : readers_) {
            r.hwm = r.attached ? distance(head_, r.tail) : 0U;
            r.droppedBase = r.stats.dropped;
            r.skippedBase = r.skipped;
            window_hwm_ = std::max(window_hwm_, r.hwm);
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
        bool retry = false;
    };

    struct Space {
        size_t start = 0;
        size_t end = 0;
        size_t deficit = 0;
        size_t removed = 0;
        uint8_t cutoff = 0;
        size_t cutoffBytes = 0;
        std::array<uint32_t, Types> dropped{};
        Result result = Result::kOk;
        bool pinned = false;
        bool hasFaster = false;
    };

    /** @brief 在两倍环长的逻辑坐标内前进。 @param pos: 原位置。
     * @param bytes: 字节数，至多一环。 @retval 新位置。 */
    [[nodiscard]] size_t advance(size_t pos, size_t bytes) const noexcept
    {
        const size_t limit = 2U * storage_.size();
        const size_t room = limit - pos;
        return bytes < room ? pos + bytes : bytes - room;
    }

    /** @brief 计算不足一圈或整圈的逻辑距离。 @param end: 终点。
     * @param start: 起点。 @retval 字节距离。 */
    [[nodiscard]] size_t distance(size_t end, size_t start) const noexcept
    {
        return end >= start ? end - start : 2U * storage_.size() - (start - end);
    }

    /** @brief 转为物理下标。 @param pos: 环逻辑位置。 @retval 存储下标。 */
    [[nodiscard]] size_t index(size_t pos) const noexcept
    {
        return pos < storage_.size() ? pos : pos - storage_.size();
    }

    /** @brief 返回从该位置起的第一段连续存储。 @param pos: 逻辑位置。
     * @param len: 字节预算。 @retval 连续段。 */
    [[nodiscard]] std::span<uint8_t> segment(size_t pos, size_t len) const noexcept
    {
        const auto suffix = storage_.subspan(index(pos));
        return suffix.first(std::min(len, suffix.size()));
    }

    /** @brief 读取已发布的长度头。 @param pos: 记录偏移。 @retval 负载字节数。 */
    [[nodiscard]] size_t lengthAt(size_t pos) const noexcept
    {
        return size_t{storage_[index(pos)]} | (size_t{storage_[index(advance(pos, 1U))]} << 8U);
    }

    /** @brief 读取已发布的类型头。 @param pos: 记录偏移。 @retval 类型。 */
    [[nodiscard]] uint8_t typeAt(size_t pos) const noexcept
    {
        return storage_[index(advance(pos, kFanoutHeaderBytes))];
    }

    /** @brief 读取记录大小。 @param pos: 记录偏移。 @retval 含头字节数。 */
    [[nodiscard]] size_t totalAt(size_t pos) const noexcept
    {
        return kHeaderBytes + lengthAt(pos);
    }

    /** @brief 校验写入并统计超限。仅写者。 @param type: 类型。
     * @param len: 负载长度。 @retval 是否有效。 */
    [[nodiscard]] bool validWrite(uint8_t type, size_t len) noexcept
    {
        const LockGuard guard(lock_);
        if (type >= Types || len == 0U || len > max_record_) {
            ++writer_.base.rejected;
            if (type < Types && len > max_record_) {
                ++writer_.oversizeDrop;
                ++oversize_[type];
            }
            return false;
        }
        // initTyped 限制记录长度为 16 位。
        max_record_by_type_[type] = std::max(max_record_by_type_[type], static_cast<uint16_t>(len));
        return true;
    }

    /** @brief 检查是否需要写入本类型。仅写者。 @param bit: 类型位。
     * @retval 是否有订阅者。 */
    [[nodiscard]] bool hasSubscriber(FanoutMask bit) noexcept
    {
        const LockGuard guard(lock_);
        for (const auto &r : readers_) {
            if (r.attached && (r.mask & bit) != 0U) {
                return true;
            }
        }
        ++writer_.noSubscriber;
        return false;
    }

    /** @brief 划出最慢读者的独占前缀，临时禁止该组借出新视图。仅写者。
     * @param need: 新记录总字节数。 @retval 写入预留描述。 */
    [[nodiscard]] Space reserve(size_t need) noexcept
    {
        const LockGuard guard(lock_);
        Space space{};
        size_t oldest = 0U;
        size_t next = 0U;
        for (const auto &r : readers_) {
            if (!r.attached) {
                continue;
            }
            const size_t lag = distance(head_, r.tail);
            if (lag > oldest) {
                next = oldest;
                oldest = lag;
                space.start = r.tail;
                space.pinned = r.pinned;
            } else if (lag == oldest) {
                space.pinned |= r.pinned;
            } else {
                next = std::max(next, lag);
            }
        }
        const size_t free = storage_.size() - oldest;
        if (need <= free) {
            return {};
        }

        space.deficit = need - free;
        space.end = advance(space.start, oldest - next);
        // 即使更快的读者已追平，仍要允许淘汰慢读者私有的旧 GGA。
        space.hasFaster = std::ranges::any_of(
            readers_, [&](const Reader &r) { return r.attached && r.tail != space.start; });
        editing_ = !space.pinned;
        edit_begin_ = space.start;
        return space;
    }

    /** @brief 计算能满足空间的最低淘汰优先级，扫描仅在锁外进行。仅写者。
     * @param type: 新记录类型。 @param need: 新记录总字节数。 @retval 回收计划。 */
    [[nodiscard]] Space planSpace(uint8_t type, size_t need) noexcept
    {
        auto space = reserve(need);
        if (space.deficit == 0U) {
            return space;
        }
        // 有快读者时可淘汰慢读者的旧 GGA。单组时仍保护高于新记录的类型。
        const auto allowed = space.hasFaster ? UINT8_MAX : Policy::priority(type);
        std::array<size_t, Types> bytes{};
        for (size_t pos = space.start; pos != space.end; pos = advance(pos, totalAt(pos))) {
            bytes[typeAt(pos)] += totalAt(pos);
        }
        space.result = Result::kNoSpace;
        for (size_t i = 0; i < Types; ++i) {
            if (bytes[i] == 0U || Policy::priority(static_cast<uint8_t>(i)) > allowed) {
                continue;
            }
            const auto cutoff = Policy::priority(static_cast<uint8_t>(i));
            size_t lower = 0;
            size_t equal = 0;
            for (size_t j = 0; j < Types; ++j) {
                const auto priority = Policy::priority(static_cast<uint8_t>(j));
                lower += priority < cutoff ? bytes[j] : 0U;
                equal += priority == cutoff ? bytes[j] : 0U;
            }
            if (lower < space.deficit && lower + equal >= space.deficit) {
                space.cutoff = cutoff;
                space.cutoffBytes = space.deficit - lower;
                space.result = space.pinned ? Result::kBusy : Result::kOk;
                break;
            }
        }
        return space;
    }

    /** @brief 同一逻辑区间内向前或向后搬移。调用者保证未借出任何重叠字节。
     * @param dst: 逻辑目标。 @param src: 逻辑来源。 @param len: 字节数。
     * @param backwards: 向更晚位置重叠移动时为 true。 */
    void moveBytes(size_t dst, size_t src, size_t len, bool backwards) noexcept
    {
        if (backwards) {
            while (len != 0U) {
                const size_t dstEnd = index(advance(dst, len - 1U)) + 1U;
                const size_t srcEnd = index(advance(src, len - 1U)) + 1U;
                const size_t chunk = std::min({len, dstEnd, srcEnd});
                std::memmove(storage_.subspan(dstEnd - chunk).data(),
                             storage_.subspan(srcEnd - chunk).data(), chunk);
                len -= chunk;
            }
        } else {
            for (size_t offset = 0U; offset < len;) {
                const auto to = segment(advance(dst, offset), len - offset);
                const auto from = segment(advance(src, offset), len - offset);
                const size_t chunk = std::min(to.size(), from.size());
                std::memmove(to.data(), from.data(), chunk);
                offset += chunk;
            }
        }
    }

    /** @brief 锁外压实最慢组的保留记录，使末端边界和快读者视图保持原位置。仅写者。
     * @param space: 写入预留及淘汰统计。 */
    void trimPrefix(Space &space) noexcept
    {
        if (space.deficit == 0U) {
            return;
        }
        size_t kept = 0;
        for (size_t pos = space.start; pos != space.end;) {
            const auto len = totalAt(pos);
            const auto type = typeAt(pos);
            const auto priority = Policy::priority(type);
            if (priority < space.cutoff || (priority == space.cutoff && space.cutoffBytes != 0U)) {
                if (priority == space.cutoff) {
                    space.cutoffBytes -= std::min(space.cutoffBytes, len);
                }
                space.removed += len;
                ++space.dropped[type];
            } else {
                if (space.removed != 0U) {
                    moveBytes(advance(space.start, kept), pos, len, false);
                }
                kept += len;
            }
            pos = advance(pos, len);
        }
        moveBytes(advance(space.start, space.removed), space.start, kept, true);
    }

    /** @brief 复制未发布的新记录。仅写者，锁外。 @param type: 类型。
     * @param payload: 外部负载。 */
    void writeRecord(uint8_t type, std::span<const uint8_t> payload) noexcept
    {
        const size_t len = payload.size();
        constexpr size_t kLowByteMask = 0xffU;
        storage_[index(head_)] = static_cast<uint8_t>(len & kLowByteMask);
        storage_[index(advance(head_, 1U))] = static_cast<uint8_t>(len >> 8U);
        storage_[index(advance(head_, kFanoutHeaderBytes))] = type;
        const auto first = segment(advance(head_, kHeaderBytes), len);
        std::memcpy(first.data(), payload.data(), first.size());
        if (first.size() != len) {
            const auto rest = payload.subspan(first.size());
            std::memcpy(storage_.data(), rest.data(), rest.size());
        }
    }

    /** @brief 更新被回收前缀的最慢读者统计及游标。调用者持锁。
     * @param reader: 该组的一个读者。 @param space: 淘汰结果。 */
    void advanceTrimmedReader(Reader &reader, const Space &space) noexcept
    {
        for (size_t i = 0U; i < Types; ++i) {
            if ((reader.mask & (FanoutMask{1U} << i)) != 0U) {
                reader.stats.dropped += space.dropped[i];
            } else {
                reader.filtered += space.dropped[i];
            }
        }
        reader.tail = advance(space.start, space.removed);
    }

    /** @brief 提交头位置与写者统计。调用者持锁。
     * @param space: 淘汰结果。 @param type: 类型。 @param len: 负载长度。 */
    void countWrite(const Space &space, uint8_t type, size_t len) noexcept
    {
        if (space.result == Result::kOk) {
            head_ = advance(head_, kHeaderBytes + len);
            ++writer_.base.records;
            writer_.base.bytes += static_cast<uint32_t>(len);
            for (const auto dropped : space.dropped) {
                writer_.base.overwritten += dropped;
            }
            protected_drops_ += space.dropped[Policy::kProtectedType];
        } else {
            ++full_;
            if (type == Policy::kProtectedType) {
                ++protected_drops_;
            }
            if (space.result == Result::kBusy) {
                ++writer_.pinnedDrop;
            }
        }
    }

    /** @brief 发布读者游标和统计。调用者持锁。
     * @param r: 活跃读者。 @param space: 本次写入。 @param bit: 报文类型。
     * @param previousHead: 发布前头位置。 @retval 是否需要锁外通知。 */
    [[nodiscard]] bool updateReader(Reader &r, const Space &space, FanoutMask bit,
                                    size_t previousHead) noexcept
    {
        const bool matched = (r.mask & bit) != 0U;
        const bool accepted = space.result == Result::kOk;
        if (editing_ && r.tail == edit_begin_ && space.removed != 0U) {
            advanceTrimmedReader(r, space);
        }
        if (accepted && !matched && r.tail == previousHead) {
            r.tail = head_;
            ++r.filtered;
        }
        if (matched && space.result == Result::kBusy) {
            ++r.pinnedDrop;
        }
        const size_t lag = distance(head_, r.tail);
        r.hwm = std::max(r.hwm, lag);
        window_hwm_ = std::max(window_hwm_, lag);
        writer_.highWaterBytes = std::max(writer_.highWaterBytes, lag);
        const bool notify = (accepted && matched) || r.retry;
        r.retry = false;
        return notify;
    }

    /** @brief 提交或退出预留，解锁后通知。仅写者。 @param space: 预留及淘汰结果。
     * @param type: 类型。 @param len: 新记录负载长度。 */
    void publishWrite(const Space &space, uint8_t type, size_t len) noexcept
    {
        struct Notification {
            Notify fn = nullptr;
            void *ctx = nullptr;
        };
        std::array<Notification, kFanoutMaxReaders> notifications{};
        {
            const LockGuard guard(lock_);
            const auto bit = FanoutMask{1U} << type;
            const size_t previousHead = head_;
            countWrite(space, type, len);
            for (size_t i = 0; i < readers_.size(); ++i) {
                auto &r = readers_[i];
                if (r.attached && updateReader(r, space, bit, previousHead)) {
                    notifications[i] = {r.notify, r.ctx};
                }
            }
            editing_ = false;
        }
        for (const auto &notify : notifications) {
            if (notify.fn != nullptr) {
                notify.fn(notify.ctx);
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
            r.tail = advance(r.tail, kHeaderBytes + len);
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
    size_t edit_begin_ = 0;
    bool editing_ = false;
    std::array<Reader, kFanoutMaxReaders> readers_{};
    FanoutTypedWriterStats writer_{};
    std::array<uint16_t, Types> max_record_by_type_{};
    std::array<uint32_t, Types> oversize_{};
    uint32_t full_ = 0;
    uint32_t protected_drops_ = 0;
    uint32_t overwritten_base_ = 0;
    size_t window_hwm_ = 0;
};

} // namespace fw
