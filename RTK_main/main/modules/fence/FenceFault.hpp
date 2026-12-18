// 围栏持久化断电注入点（REQ-004 掉电恢复 HIL）：让 kLink 停在指定 NVS 写入之前或之后，供物理断电。
// 纯逻辑可在主机测试；停住 kLink 的循环只在 ESP 平台 DEV 档位编译（见 FenceModule.cpp）。
// 控制台任务写、kLink 读的单字节原子量，一次命中即自动解除。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace app::fence::fault {

/** @brief 被写入的围栏 NVS 键类别。 */
enum class Key : uint8_t { kNone, kPending, kSlot, kMeta };

/** @brief 停在写入提交之前或之后。 */
enum class When : uint8_t { kBefore, kAfter };

inline constexpr uint8_t kOff = 0U;
inline constexpr uint8_t kKeyKinds = 3U;

/** @brief 合成注入点编码。 @param when: 前或后。 @param key: 键类别。 @retval 1..6，kNone 时为 kOff。 */
constexpr uint8_t encode(When when, Key key) noexcept
{
    if (key == Key::kNone) {
        return kOff;
    }
    const unsigned code = 1U + unsigned(when) * kKeyKinds + (unsigned(key) - 1U);
    return static_cast<uint8_t>(code); // when ≤ 1、key ≤ 3，结果 1..6，窄化安全。
}

/** @brief 按围栏存储键名分类（meta、pending、s0–s9/t0–t9）。 @param key: NVS 键名。 @retval 类别。 */
inline Key classify(const char *key) noexcept
{
    if (key == nullptr) {
        return Key::kNone;
    }
    const std::string_view name{key};
    if (name == "meta") {
        return Key::kMeta;
    }
    if (name == "pending") {
        return Key::kPending;
    }
    const bool bank = name.size() == 2U && (name.front() == 's' || name.front() == 't');
    return bank && name.back() >= '0' && name.back() <= '9' ? Key::kSlot : Key::kNone;
}

inline constexpr std::array<const char *, 2> kWhenNames{"before", "after"};
inline constexpr std::array<const char *, kKeyKinds> kKeyNames{"pending", "slot", "meta"};

/** @brief 解析控制台参数。 @param when: before|after。 @param key: pending|slot|meta。 @param out: 编码。 @retval 合法时为真。 */
inline bool parse(const char *when, const char *key, uint8_t &out) noexcept
{
    if (when == nullptr || key == nullptr) {
        return false;
    }
    for (size_t w = 0U; w < kWhenNames.size(); ++w) {
        for (size_t k = 0U; k < kKeyNames.size(); ++k) {
            if (std::strcmp(when, kWhenNames[w]) == 0 && std::strcmp(key, kKeyNames[k]) == 0) {
                // w < 2、k < 3，枚举值窄化安全。
                out = encode(static_cast<When>(w), static_cast<Key>(k + 1U));
                return true;
            }
        }
    }
    return false;
}

/** @brief 编码的可读名称。 @param armed: 编码。 @param when: 输出阶段名。 @param key: 输出键名。 @retval 已设定时为真。 */
inline bool describe(uint8_t armed, const char *&when, const char *&key) noexcept
{
    if (armed == kOff || armed > 2U * kKeyKinds) {
        return false;
    }
    const size_t index = armed - 1U; // 上面已排除 0，不会下溢。
    when = kWhenNames[index / kKeyKinds];
    key = kKeyNames[index % kKeyKinds];
    return true;
}

/** @brief 当前设定的注入点；控制台写、kLink 读。 */
inline constinit std::atomic<uint8_t> s_armed{kOff};

/** @brief 本次写入是否命中注入点；命中即解除，保证只停一次。 @param when: 前或后。 @param key: NVS 键名。 @retval 命中时为真。 */
inline bool take(When when, const char *key) noexcept
{
    auto armed = s_armed.load(std::memory_order_relaxed);
    if (armed == kOff || armed != encode(when, classify(key))) {
        return false;
    }
    return s_armed.compare_exchange_strong(armed, kOff, std::memory_order_relaxed);
}

} // namespace app::fence::fault
