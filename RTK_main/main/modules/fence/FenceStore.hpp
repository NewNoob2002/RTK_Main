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
inline constexpr size_t kRecordBytes = kHeadBytes + kMaxPoints * kPointBytes;
inline constexpr size_t kBlobBytes = 12U + kRecordBytes;
inline constexpr size_t kTypes = 16U;
inline constexpr uint8_t kNoSlot = 0xffU;
inline constexpr uint8_t kAllOutputs = 7U;

enum class Src : uint8_t { kBoot, kBt, kMqtt, kWeb, kConsole };
enum class Op : uint8_t { kPut, kPatch, kDel, kProfile, kReject };
enum class Code : uint8_t { kOk, kVersionConflict, kInvalid, kFull, kNotFound, kBusy, kIo };

struct FenceOp {
    Op kind{};
    Src src{};
    uint8_t slot{};
    std::optional<uint32_t> ifVer{};
    std::span<const uint8_t> record{};
    // patch 的 0xff 字段保持原值；profile 的 slot 表示档案类型。
    uint8_t enabled{0xffU};
    uint8_t outputs{0xffU};
    uint8_t warnType{0xffU};
    uint8_t fenceType{0xffU};
    std::span<const uint8_t> name{}; // 指定槽的 patch 新名称，或 kNoSlot 修改/删除的目标名称。
};

struct FenceResult {
    Code code{};
    uint8_t slot{kNoSlot};
    uint32_t ver{};
    uint32_t setVer{};
    bool selfCrossing{};
};

struct Slot {
    std::array<char, kNameBytes> name{};
    Box box{};
    uint32_t ver{};
    uint8_t count{};
    Src src{};
    uint8_t flags{}; // bit0 启用，bit1–3 输出通道。
    uint8_t type{};  // 低半字节档案，高半字节报警类型。
};

struct LogEntry {
    uint32_t t{}; // UTC 时间用 Unix 秒，uptime 用毫秒。
    uint32_t ver{};
    Src src{};
    Op op{};
    uint8_t slot{};
    uint8_t result{}; // 高半字节时间来源、低半字节结果码。
};
static_assert(sizeof(LogEntry) == 12U);

struct Profile {
    // 每类型的 LED/振动/蜂鸣位与该围栏的输出位取交集。
    std::array<uint8_t, kTypes> outputs{};
    uint32_t rev{};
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

class FenceStore {
public:
    /** @brief 从 NVS 重建 RAM 索引。 @param backend: 持久化接口。 @param scratch: 一条槽记录的共用缓冲。 @retval 恢复结果。 */
    [[nodiscard]] fw::Status load(Backend backend, std::span<uint8_t> scratch) noexcept;

    /** @brief 串行执行一个已受理请求。 @param op: 变更。 @param scratch: 共用缓冲。 @param stamp: 日志时间。 @retval 业务结果。 */
    [[nodiscard]] FenceResult apply(const FenceOp &op, std::span<uint8_t> scratch,
                                    Stamp stamp) noexcept;

    /** @brief 读取单槽记录并复核版本、CRC。 @param slot: 槽号。 @param scratch: 共用缓冲。 @param record: 成功时借出记录。 @retval 读取状态。 */
    [[nodiscard]] fw::Status get(uint8_t slot, std::span<uint8_t> scratch,
                                 std::span<uint8_t> &record) const noexcept;
    /** @brief 按版本前提替换整个档案表。 @param src: 写入方。 @param outputs: 16 项输出掩码。 @param ifRev: 可选版本前提。 @param stamp: 日志时间。 @retval 业务结果。 */
    [[nodiscard]] FenceResult setProfile(Src src, const std::array<uint8_t, kTypes> &outputs,
                                         std::optional<uint32_t> ifRev, Stamp stamp) noexcept;
    /** @brief 取得档案快照。 @retval 档案表。 */
    [[nodiscard]] Profile getProfile() const noexcept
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
    /** @brief 写入元数据。 @param ver: 全局版本。 @param profile: 档案快照。 @param slot: 更新槽号，可无。 @param slotVer: 更新的槽版本。 @retval 后端结果。 */
    [[nodiscard]] fw::Status writeMeta(uint32_t ver, const Profile &profile, uint8_t slot,
                                       uint32_t slotVer) noexcept;
    /** @brief 持久化档案项。 @param op: 变更。 @param stamp: 日志时间。 @retval 结果和档案版本。 */
    [[nodiscard]] FenceResult setProfileEntry(const FenceOp &op, Stamp stamp) noexcept;
    /** @brief 追加改动记录。 @param stamp: 时间。 @param src: 写入方。 @param op: 操作。 @param result: 结果。 */
    void append(Stamp stamp, Src src, Op op, FenceResult result) noexcept;

    Backend backend_{};
    std::array<Slot, kSlots> slots_{};
    std::array<LogEntry, 16> log_{};
    Profile profile_{};
    uint32_t setVer_{};
    uint8_t logHead_{};
    uint8_t logCount_{};
    bool ready_{};
    bool writesFrozen_{};
};
} // namespace app::fence
