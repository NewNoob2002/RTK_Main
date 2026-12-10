// 围栏存储、持久化事务和短快照。
// 单执行器独占；后端可以阻塞，不可在 ISR 调用。
#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>

#include "fw/Status.hpp"
#include "modules/fence/FenceGeo.hpp"
#include "modules/fence/TimeBase.hpp"

namespace app::fence {
inline constexpr size_t kSlots = 10U;
inline constexpr size_t kMaxPoints = 40U;
inline constexpr size_t kNameBytes = 16U;
inline constexpr size_t kHeadBytes = 24U;
inline constexpr size_t kPointBytes = 16U;
// 24 B 记录头字段偏移（落盘与线路格式共用，见 docs/protocol/phone_protocol.md）。
namespace rec {
inline constexpr size_t kEnabled = 16U;
inline constexpr size_t kLed = 17U;
inline constexpr size_t kBeep = 18U;
inline constexpr size_t kMotor = 19U;
inline constexpr size_t kWarn = 20U;
inline constexpr size_t kCount = 21U;
inline constexpr size_t kType = 22U;
inline constexpr size_t kReserved = 23U;
} // namespace rec
inline constexpr size_t kRecordBytes = kHeadBytes + kMaxPoints * kPointBytes;
inline constexpr size_t kBlobBytes = 12U + kRecordBytes;
inline constexpr size_t kTypes = 16U;
inline constexpr uint8_t kNoSlot = 0xffU;
// patch 字段的“保持原值”标记。
inline constexpr uint8_t kKeepField = 0xffU;
// LogEntry 的压缩布局字节数（持久化格式）。
inline constexpr size_t kLogEntryBytes = 12U;
inline constexpr uint8_t kAllOutputs = 7U;
// Slot::flags 位号：bit0 启用，bit1–3 依次为 LED、马达、蜂鸣。
inline constexpr unsigned kFlagEnabledBit = 0U;
inline constexpr unsigned kFlagLedBit = 1U;
inline constexpr unsigned kFlagMotorBit = 2U;
inline constexpr unsigned kFlagBeepBit = 3U;
// Slot::type 高半字节的报警类型：1 进区报警，2 出区报警。
inline constexpr unsigned kWarnEnter = 1U;
inline constexpr unsigned kWarnExit = 2U;

enum class Src : uint8_t { kBoot, kBt, kMqtt, kWeb, kConsole };
enum class Op : uint8_t { kPut, kPatch, kDel, kProfile, kReject };
enum class Code : uint8_t {
    kOk = 0,
    kInvalid = 1,
    kOutOfRange = 3,
    kCrcMismatch = 4,
    kBusy = 5,
    kIo = 6,
    kTxnInvalid = 8,
    kVersionConflict = 9,
    kNotFound = 32,
    kDuplicateName = 33,
    kRevisionExhausted = 34,
    kTxnCountMismatch = 35,
    kFull = 36
};

inline constexpr uint8_t kLimitsSounds = 1U;
// 报警档案 mode 上限与闪烁周期的有效区间（0 为常亮，kDefaultBlink 为设备默认）。
inline constexpr uint8_t kMaxMode = 3U;
inline constexpr uint16_t kBlinkMinMs = 100U;
inline constexpr uint16_t kBlinkMaxMs = 2000U;
inline constexpr uint16_t kDefaultBlink = UINT16_MAX;
inline constexpr uint32_t kTxnIdleMs = 60000U;

struct AlarmProfileEntry {
    uint8_t mode{1U};
    uint8_t sound{};
    uint16_t blinkMs{kDefaultBlink};
    uint8_t motor{1U};

    /** @brief 转换为旧接口的输出位掩码。 @retval 声光振位。 @note 纯函数。 */
    [[nodiscard]] constexpr uint8_t outputs() const noexcept
    {
        if (mode == 0U) {
            return 0U;
        }
        constexpr std::array<uint8_t, 4> kModes{0U, 5U, 4U, 1U};
        return kModes[mode] | (motor != 0U ? 2U : 0U);
    }
};

struct FenceOp {
    Op kind{};
    Src src{};
    uint8_t slot{};
    std::optional<uint32_t> ifVer{};
    std::span<const uint8_t> record{};
    // patch 的 0xff 字段保持原值；profile 的 slot 表示档案类型。
    uint8_t enabled{kKeepField};
    uint8_t outputs{kKeepField};
    uint8_t warnType{kKeepField};
    uint8_t fenceType{kKeepField};
    uint8_t outputFields{kAllOutputs}; // patch 要替换的输出位。
    std::optional<AlarmProfileEntry> profile{};
    std::span<const uint8_t> name{}; // 指定槽的 patch 新名称，或 kNoSlot 修改/删除的目标名称。
};

struct FenceResult {
    Code code{};
    uint8_t slot{kNoSlot};
    uint32_t ver{};
    uint32_t setVer{};
    bool selfCrossing{};
    uint16_t changed{};
};

struct SlotData {
    Box box{};
    uint32_t ver{};
    uint32_t crc{};
    uint8_t count{};
    Src src{};
    uint8_t flags{}; // bit0 启用，bit1–3 输出通道。
    uint8_t type{};  // 低半字节档案，高半字节报警类型。
};

struct Slot : SlotData {
    std::array<char, kNameBytes> name{};
};

struct LogEntry {
    uint32_t t{}; // UTC 时间用 Unix 秒，uptime 用毫秒。
    uint32_t ver{};
    Src src{};
    Op op{};
    uint8_t slot{};
    uint8_t result{}; // 紧凑日志结果，与线路结果码独立。
};
static_assert(sizeof(LogEntry) == kLogEntryBytes);

// 半字节打包：Slot::type 为 warn<<4|type，LogEntry::result 为时间源<<4|压缩结果码。
inline constexpr uint8_t kLowNibble = 0x0fU;
inline constexpr unsigned kNibbleBits = 4U;
// 线路结果码 32..36 在日志中压缩为 10..14。
inline constexpr unsigned kWideCodeFirst = 32U;
inline constexpr unsigned kPackedWideFirst = 10U;
inline constexpr unsigned kWideCodeShift = kWideCodeFirst - kPackedWideFirst;

/** @brief 压缩日志结果。 @param source: 时间源。 @param code: 线路结果码。 @retval 日志 result 字节。 */
[[nodiscard]] constexpr uint8_t packLogResult(unsigned source, unsigned code) noexcept
{
    // 时间源与结果码都在半字节范围内。
    return static_cast<uint8_t>((source << kNibbleBits) |
                                (code >= kWideCodeFirst ? code - kWideCodeShift : code));
}

/** @brief 还原日志结果码。 @param result: 日志 result 字节。 @retval 线路结果码。 */
[[nodiscard]] constexpr unsigned logCode(uint8_t result) noexcept
{
    const unsigned packed = result & kLowNibble;
    return packed >= kPackedWideFirst ? packed + kWideCodeShift : packed;
}

struct Profile {
    std::array<AlarmProfileEntry, kTypes> entries{};
    uint32_t rev{};

    /** @brief 返回全零占位档案表（供 AppContext 静态落 .bss，load() 会重建默认表）。 @retval 全零 Profile。 */
    [[nodiscard]] static constexpr Profile zero() noexcept
    {
        Profile out{};
        for (auto &entry : out.entries) {
            entry = {.mode = 0U, .sound = 0U, .blinkMs = 0U, .motor = 0U};
        }
        return out;
    }
};

struct Backend {
    void *ctx{};
    /** @brief 从持久化后端读取有界记录。 @retval 后端状态。 */
    fw::Status (*read)(void *, const char *, std::span<uint8_t>, size_t &) noexcept {};
    /** @brief 原子写入单键。 @retval 后端状态。 */
    fw::Status (*write)(void *, const char *, std::span<const uint8_t>) noexcept {};
    /** @brief 擦除一个键。 @retval 后端状态。 */
    fw::Status (*erase)(void *, const char *) noexcept {};
};

/** @brief 校验并截断 UTF-8 名称。 @param input: 原始名字字节。 @param out: 16 字节定长输出。 @retval 非空且字符有效时为真。 */
[[nodiscard]] bool normalizeName(std::span<const uint8_t> input,
                                 std::array<char, kNameBytes> &out) noexcept;

/** @brief 按 S0 顺序检查记录结构、CRC 和字段。 @param record: 解码记录。 @param crc: 线路 CRC。 @retval 线路业务结果。 @note 纯函数。 */
[[nodiscard]] Code validateRecord(std::span<const uint8_t> record, uint32_t crc) noexcept;

class FenceStore {
public:
    /** 供静态组合根全零落 .bss 的构造标记；load() 会以默认构造整体重置。 */
    struct ZeroInit {};

    constexpr FenceStore() noexcept = default;
    /** @brief 全零静态占位构造（仅用于 AppContext 落 .bss，使用前须经 load() 初始化）。 */
    explicit constexpr FenceStore(ZeroInit) noexcept : profile_{Profile::zero()}, uncertainSlot_{0U}
    {}

    /** @brief 从 NVS 重建 RAM 索引。 @param backend: 持久化接口。 @param scratch: 一条槽记录的共用缓冲。 @retval 恢复结果。 */
    [[nodiscard]] fw::Status load(Backend backend, std::span<uint8_t> scratch) noexcept;

    /** @brief 串行执行一个已受理请求。 @param op: 变更。 @param scratch: 共用缓冲。 @param stamp: 日志时间。 @retval 业务结果。 */
    [[nodiscard]] FenceResult apply(const FenceOp &op, std::span<uint8_t> scratch,
                                    Stamp stamp) noexcept;

    /** @brief 读取单槽记录并复核版本、CRC。 @param slot: 槽号。 @param scratch: 共用缓冲。 @param record: 成功时借出记录。 @retval 读取状态。 */
    [[nodiscard]] fw::Status get(uint8_t slot, std::span<uint8_t> scratch,
                                 std::span<uint8_t> &record) const noexcept;
    /** @brief 开始替换事务。 @param txn: 事务号。 @param ifSetVer: 当前整套版本。 @param count: 期望槽数。 @param now: 开机毫秒。 @retval 业务结果。 @note 仅存储所有者。 */
    [[nodiscard]] FenceResult begin(uint32_t txn, uint32_t ifSetVer, uint8_t count,
                                    uint32_t now) noexcept;
    /** @brief 写入非激活组的暂存槽。 @param txn: 事务号。 @param op: 已校验的 put。 @param scratch: 槽工作区。 @param now: 开机毫秒。 @retval 业务结果。 @note 仅存储所有者。 */
    [[nodiscard]] FenceResult stage(uint32_t txn, const FenceOp &op, std::span<uint8_t> scratch,
                                    uint32_t now) noexcept;
    /** @brief 以一次 meta 写入切换整个槽组。 @param txn: 事务号。 @param scratch: 槽与短索引工作区。 @param now: 开机毫秒。 @param stamp: 日志时间。 @retval 业务结果及变更位图。 @note 仅存储所有者。 */
    [[nodiscard]] FenceResult commit(uint32_t txn, std::span<uint8_t> scratch, uint32_t now,
                                     Stamp stamp) noexcept;
    /** @brief 释放匹配的事务。 @param txn: 事务号。 @param now: 开机毫秒。 @retval 业务结果。 @note 仅存储所有者。 */
    [[nodiscard]] FenceResult abort(uint32_t txn, uint32_t now) noexcept;
    /** @brief 释放已过期或断线事务。 @param now: 开机毫秒。 @param disconnected: 是否强制释放。 @note 仅存储所有者。 */
    void expire(uint32_t now, bool disconnected = false) noexcept;
    /** @brief 检查是否需要清理暂存。 @param now: 单调毫秒。 @param disconnected: 已断线。 @retval 当前事务需要释放。 @note 仅存储所有者。 */
    [[nodiscard]] bool needsExpiry(uint32_t now, bool disconnected) const noexcept
    {
        return txn_.id != 0U && (disconnected || now - txn_.progressMs >= kTxnIdleMs);
    }
    /** @brief 确认槽快照可公开。 @param slot: 槽号，kNoSlot 表示整套。 @retval 相应索引一致。 @note 仅存储所有者。 */
    [[nodiscard]] bool slotsReadable(uint8_t slot = kNoSlot) const noexcept
    {
        return readable() &&
               (uncertainSlot_ == kNoSlot || (slot != kNoSlot && slot != uncertainSlot_));
    }
    /** @brief 确认档案快照可公开。 @retval 档案一致。 @note 仅存储所有者。 */
    [[nodiscard]] bool profileReadable() const noexcept
    {
        return ready_ && !profileUncertain_;
    }
    /** @brief 查询持久化索引是否可读。 @retval 存储已恢复且快照确定。 @note 仅存储所有者。 */
    [[nodiscard]] bool readable() const noexcept
    {
        return ready_ && !batchUncertain_;
    }
    /** @brief 按版本前提替换整个档案表。 @param src: 写入方。 @param outputs: 16 项输出掩码。 @param ifRev: 可选版本前提。 @param stamp: 日志时间。 @retval 业务结果。 */
    [[nodiscard]] FenceResult setProfile(Src src, const std::array<uint8_t, kTypes> &outputs,
                                         std::optional<uint32_t> ifRev, Stamp stamp) noexcept;
    /** @brief 取得档案快照。 @retval 档案表。 */
    [[nodiscard]] const Profile &getProfile() const noexcept
    {
        return profile_;
    }
    /** @brief 读取定长槽索引。 @retval 可借用到下一次变更。 */
    [[nodiscard]] const std::array<Slot, kSlots> &list() const noexcept
    {
        return slots_;
    }
    /** @brief 取得全局版本。 @retval 最近提交版本。 */
    [[nodiscard]] uint32_t setVer() const noexcept
    {
        return setVer_;
    }
    /** @brief 按最旧到最新复制日志。 @param out: 输出。 @retval 复制数。 */
    [[nodiscard]] size_t log(std::span<LogEntry> out) const noexcept;
    /** @brief 按定宽名称查找。 @param name: 已规范化名称。 @retval 槽号或 kNoSlot。 */
    [[nodiscard]] uint8_t find(const std::array<char, kNameBytes> &name) const noexcept;
    /** @brief 按槽号找首个空槽。 @retval 槽号或 kNoSlot。 */
    [[nodiscard]] uint8_t findFree() const noexcept;

private:
    struct PendingIntent {
        uint32_t set{};
        uint32_t ver{};
        uint8_t slot{kNoSlot};
        bool erase{};
    };
    /** @brief 读取 meta 索引。 @param scratch: 工作区。 @param[out] legacy: v1 布局。 @retval 恢复状态。 */
    [[nodiscard]] fw::Status loadMeta(std::span<uint8_t> scratch, bool &legacy) noexcept;
    /** @brief 读取写入意图。 @param scratch: 工作区。 @param[out] pending: 意图。 @retval 恢复状态。 */
    [[nodiscard]] fw::Status loadPending(std::span<uint8_t> scratch,
                                         PendingIntent &pending) noexcept;
    /** @brief 恢复各槽元数据。 @param scratch: 工作区。 @param pending: 意图。 @param[out] closures: 闭合点槽位图。 @retval 恢复状态。 */
    [[nodiscard]] fw::Status loadSlots(std::span<uint8_t> scratch, const PendingIntent &pending,
                                       uint16_t &closures) noexcept;
    /** @brief 按名称定位槽。 @param op: 请求。 @param result: 结果。 @retval 找到时为真。 */
    [[nodiscard]] bool resolveByName(const FenceOp &op, FenceResult &result) const noexcept;
    /** @brief 暂存 put 记录。 @param op: 请求。 @param record: 暂存区。 @param next: 元数据。 @param result: 结果。 @retval 有效时为真。 */
    [[nodiscard]] bool stagePut(const FenceOp &op, std::span<uint8_t> &record, Slot &next,
                                FenceResult &result) const noexcept;
    /** @brief 检查目标槽。 @param op: 请求。 @param next: put 元数据。 @param stamp: 日志时间。 @param result: 结果。 @retval 可写时为真。 */
    [[nodiscard]] bool checkTarget(const FenceOp &op, const Slot &next, Stamp stamp,
                                   FenceResult &result) noexcept;
    /** @brief 应用 patch。 @param op: 请求。 @param byName: 按名称定位。 @param scratch: 工作区。 @param record: 记录。 @param next: 元数据。 @param result: 结果。 @retval 合法时为真。 */
    [[nodiscard]] bool stagePatch(const FenceOp &op, bool byName, std::span<uint8_t> scratch,
                                  std::span<uint8_t> &record, Slot &next,
                                  FenceResult &result) noexcept;
    /** @brief 持久化单槽变更。 @param op: 请求。 @param scratch: 工作区。 @param record: 记录。 @param next: 元数据。 @param stamp: 日志时间。 @param result: 已定位结果。 @retval 业务结果。 */
    [[nodiscard]] FenceResult persist(const FenceOp &op, std::span<uint8_t> scratch,
                                      std::span<const uint8_t> record, Slot &next, Stamp stamp,
                                      FenceResult result) noexcept;
    /** @brief 写入完整 meta。 @param ver: 新整套版本。 @param profile: 档案。 @param bank: 数据组。 @param changed: 版本递增位图。 @retval 持久化结果。 */
    [[nodiscard]] fw::Status writeMeta(uint32_t ver, const Profile &profile, uint8_t bank,
                                       uint16_t changed) noexcept;
    /** @brief 提交档案表变更。 @param src: 写入方。 @param next: 新档案。 @param ifRev: 版本前提。 @param stamp: 日志时间。 @retval 业务结果。 */
    [[nodiscard]] FenceResult saveProfile(Src src, Profile &next, std::optional<uint32_t> ifRev,
                                          Stamp stamp) noexcept;
    /** @brief 启动时重写带尾随闭合点的记录。 @param closures: 待修复槽位图。 @param scratch: 槽缓冲。 @retval 恢复结果。 */
    [[nodiscard]] fw::Status migrateClosures(uint16_t closures,
                                             std::span<uint8_t> scratch) noexcept;
    /** @brief 清理失效事务暂存。 @note 仅访问非激活组。 */
    void discard() noexcept;
    [[nodiscard]] FenceResult changedSlots(uint16_t &changed) const noexcept;
    [[nodiscard]] bool verifyStaged(uint8_t newBank, std::span<uint8_t> scratch) noexcept;
    void adoptStaged(std::span<const uint8_t> scratch, uint16_t changed) noexcept;
    /** @brief 持久化档案项。 @param op: 变更。 @param stamp: 日志时间。 @retval 结果和档案版本。 */
    [[nodiscard]] FenceResult setProfileEntry(const FenceOp &op, Stamp stamp) noexcept;
    /** @brief 追加改动记录。 @param stamp: 时间。 @param src: 写入方。 @param op: 操作。 @param result: 结果。 */
    void append(Stamp stamp, Src src, Op op, FenceResult result) noexcept;

    struct Transaction {
        std::array<uint32_t, kSlots> versions{};
        std::array<std::array<char, kNameBytes>, kSlots> names{};
        uint32_t id{};
        uint32_t setVer{};
        uint32_t progressMs{};
        uint16_t staged{};
        uint8_t count{};
    };
    // 事务暂存的静态内存预算（FenceModule 静态段核对用）。
    static constexpr size_t kTransactionBudgetBytes = 300U;
    static_assert(sizeof(Transaction) <= kTransactionBudgetBytes);
    Transaction txn_{};

    Backend backend_{};
    std::array<Slot, kSlots> slots_{};
    std::array<LogEntry, 16> log_{};
    Profile profile_{};
    uint32_t setVer_{};
    uint8_t logHead_{};
    uint8_t logCount_{};
    bool ready_{};
    bool writesFrozen_{};
    bool batchUncertain_{};
    bool profileUncertain_{};
    uint8_t uncertainSlot_{kNoSlot};
    uint8_t bank_{};
};
} // namespace app::fence
