// MQTT 围栏请求、结果和 kNet/kLink 交接接口。无堆分配。
#pragma once

#include <atomic>
#include <optional>

#include "modules/fence/FenceStore.hpp"

namespace app::mqtt {

inline constexpr size_t kRxBytes = 1500U;
// GGA 在异常控制字符全部转义时仍有足够输出空间。
inline constexpr size_t kTxBytes = 1024U;
struct DeviceState {
    std::string_view fix = "none";
    uint8_t alarm = 0U;
    uint32_t setVer{};
    uint32_t profileRev{};
    std::optional<bool> netRtk{};
};

inline constexpr uint32_t kMaxPage = 1367U;
inline constexpr size_t kPageBytes = 3U * ((kTxBytes - 152U) / 4U);
inline constexpr uint64_t kMaxEpoch = (uint64_t{1U} << 53U) - 1U;

enum class Op : uint8_t {
    kCaps,
    kStatus,
    kList,
    kGet,
    kPut,
    kPatch,
    kDel,
    kBegin,
    kCommit,
    kAbort,
    kProfileGet,
    kProfileSet,
    kCaGet,
    kCaSet,
    kCaReset,
    kUnknown
};
enum class EventKind : uint8_t { kNone, kChanged, kAlarm, kBoot, kNet };

struct Event {
    fence::Stamp stamp{};
    fence::Point position{};
    uint32_t ver{};
    uint32_t setVer{};
    uint8_t slot{fence::kNoSlot};
    uint8_t type{};
    fence::Src source{};
    EventKind kind{};
    bool enter{};
    bool alarm{};
};

struct Reply {
    std::array<uint32_t, fence::kSlots> versions{};
    std::array<uint32_t, fence::kSlots> crcs{};
    uint32_t setVer{};
    uint32_t ver{};
    uint16_t mask{};
    uint16_t page{};
    uint16_t pages{};
    uint16_t size{};
    fence::AlarmProfileEntry profile{};
    Op op{Op::kUnknown};
    uint8_t code{};
    uint8_t slot{};
    uint8_t fix{};
    uint8_t alarm{};
    bool hasIfVer{};
};

struct Exchange {
    fence::FenceOp edit{};
    Reply reply{};
    std::span<char> pageData{};
    std::array<char, fence::kNameBytes> name{};
    uint64_t epoch{};
    uint32_t receivedMs{};
    uint32_t txn{};
    uint32_t id{};
    std::atomic<bool> done{};
    bool timePresent{};
    bool replay{};
};

struct FencePort {
    void *ctx{};
    /** @brief 将共享交换区交给存储任务。 @retval 已入队。 @note kNet；直到 done 前保持数据有效。 */
    bool (*post)(void *, Exchange &) noexcept {};
    /** @brief 启用当前会话的事件队列。 @retval 无。 @note kNet；订阅完成时调用。 */
    void (*connected)(void *) noexcept {};
    /** @brief 关闭当前事务会话。 @retval 无。 @note kNet；不等待 NVS。 */
    void (*disconnect)(void *) noexcept {};
    /** @brief 确认已发布的变更通知。 @note kNet；只清除相同版本。 @retval 无。 */
    void (*ackChanged)(void *, uint32_t) noexcept {};
    /** @brief 复制当前版本、时钟与下一条事件。 @note kNet；仅在请求事件时出队。 @retval 无。 */
    void (*snapshot)(void *, DeviceState &, fence::Stamp &, Event *) noexcept {};
};

/** @brief 在存储所有者任务中执行已解析操作。 @param req: 交换区。 @param store: 围栏存储。 @param scratch: 存储工作区。 @param now: 单调毫秒。 @param stamp: 日志时钟。 @retval 写入结果及变更位图。 @note 仅 kLink。 */
[[nodiscard]] fence::FenceResult execute(Exchange &req, fence::FenceStore &store,
                                         std::span<uint8_t> scratch, uint32_t now,
                                         fence::Stamp stamp) noexcept;

} // namespace app::mqtt
