// 单台引脚覆盖的持久化契约与合成规则（ADR-0032）。
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "board/ResourceCheck.hpp"

namespace app::board::pins {

inline constexpr size_t kMaxItems = 14U;
inline constexpr size_t kMaxText = kMaxItems * 6U - 1U;
inline constexpr uint8_t kAbsent = 0U; // 有值的槽存 GPIO + 1。
using Items = std::array<uint8_t, kMaxItems>;

enum class State : uint8_t { kNone, kPending, kActive, kDisabled, kInvalid };

/** @brief 判断记录是否要求进入首次配置。 @param state: 已校验的记录状态。 @return 要求首次配置时为 true。 */
[[nodiscard]] constexpr bool requiresSetup(State state) noexcept
{
    return state == State::kDisabled || state == State::kInvalid;
}
enum class Error : uint8_t {
    kNone,
    kBadValue,
    kFlash,
    kPsram,
    kInputOnly,
    kConflict,
    kStrapping,
    kUnsupported,
    kFailed,
    kBusy,
};

struct Status {
    Error error = Error::kNone;
    uint8_t function = 0U;
    int gpio = -1;
};

struct Record {
    Items items{};
    State state = State::kNone;
    uint8_t attempts = 0U;

    bool operator==(const Record &) const noexcept = default;
};

struct View {
    const Profile *defaults = nullptr;
    Record record{};
    bool applied = false;
};

inline constexpr size_t kRecordMax = 4U + kMaxItems * 2U + 4U;
using Bytes = std::array<uint8_t, kRecordMax>;

/** @brief 解析严格的编号=GPIO 列表。 @param text: 命令参数。 @param[out] items: 解析出的完整集合。 @return 格式错误或成功。 */
[[nodiscard]] Status parse(std::string_view text, Items &items) noexcept;
/** @brief 按编号读取默认引脚。 @param profile: 默认配置。 @param index: 从零开始的功能索引。 @return GPIO，未登记为 -1。 */
[[nodiscard]] int gpio(const Profile &profile, size_t index) noexcept;
/** @brief 判断功能是否可修改。 @param profile: 默认配置。 @param index: 功能索引。 @return 可修改时为 true。 */
[[nodiscard]] bool supported(const Profile &profile, size_t index) noexcept;
/** @brief 返回协议功能名。 @param function: 从 1 开始的编号。 @return 功能名称。 */
[[nodiscard]] const char *functionName(uint8_t function) noexcept;
/** @brief 返回协议错误名。 @param error: 校验或写入结果。 @return 错误名称。 */
[[nodiscard]] const char *errorName(Error error) noexcept;
/** @brief 返回协议状态名。 @param state: 记录状态。 @return 状态名称。 */
[[nodiscard]] const char *stateName(State state) noexcept;
/** @brief 合成并验证完整配置。 @param defaults: 板型与版本默认值。 @param[in,out] items: 校验成功后仅保留改动。 @param limits: 实际封装。 @param confirm: 用户已确认绑带脚。 @param[out] out: 合成配置。 @return 首个错误或成功。 */
[[nodiscard]] Status compose(const Profile &defaults, Items &items, const resource::Limits &limits,
                             bool confirm, Profile &out) noexcept;
/** @brief 编码定序记录及 CRC。 @param record: 状态与改动项。 @param[out] out: 字节缓冲。 @return 有效长度。 */
[[nodiscard]] size_t encode(const Record &record, Bytes &out) noexcept;
/** @brief 解码并核对版本、长度、内容和 CRC。 @param bytes: 持久化字节。 @return 有效记录。 */
[[nodiscard]] std::optional<Record> decode(std::span<const uint8_t> bytes) noexcept;

enum class BootAction : uint8_t { kSkip, kApply, kTrial, kDisable, kFirstConfig };

/** @brief 按启动条件处理覆盖试运行。 @param record: 已校验记录。 @param previous: BootGuard 的失败数。 @param blocked: 首次配置、恢复或充电待机。 @return 本次覆盖决策。 */
[[nodiscard]] BootAction bootAction(const Record &record, uint8_t previous, bool blocked) noexcept;

} // namespace app::board::pins
