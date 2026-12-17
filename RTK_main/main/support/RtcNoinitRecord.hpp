// RTC_NOINIT 跨热复位记录原语：统一魔数 + FNV-1a 校验 + 冷上电自动拒绝。
// 无堆、noexcept、避免对含填充字节的结构直接按字节哈希或对 volatile 调用 memcpy。
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace app {

/**
 * @brief 带魔数与 32 位校验的 RTC_NOINIT 持久化记录。
 * @tparam Payload 载荷类型（须为平凡可拷贝、定长 1..64 B）。
 * @tparam Magic   32 位唯一魔数，隔离不同记录与全 0/全 1 随机上电内存。
 */
template <typename Payload, uint32_t Magic> struct RtcNoinitRecord {
    static constexpr size_t kMaxPayloadBytes = 64U;
    static_assert(std::is_trivially_copyable_v<Payload>, "Payload must be trivially copyable");
    static_assert(sizeof(Payload) > 0U && sizeof(Payload) <= kMaxPayloadBytes,
                  "Payload size must be 1..64 B");
    static_assert(Magic != 0U && Magic != UINT32_MAX, "Magic must be non-trivial");

    uint32_t magic{};
    uint32_t check{};
    std::array<uint8_t, sizeof(Payload)> bytes{};

    /** @brief 计算魔数与载荷字节的 32 位校验值。 @param raw: 载荷字节数组。 @retval 校验值。 */
    static constexpr uint32_t digest(const std::array<uint8_t, sizeof(Payload)> &raw) noexcept
    {
        constexpr uint32_t kFnvOffset = 2166136261U;
        constexpr uint32_t kFnvPrime = 16777619U;
        uint32_t hash = kFnvOffset ^ Magic;
        for (const uint8_t b : raw) {
            hash ^= b;
            hash *= kFnvPrime;
        }
        return hash ^ Magic;
    }

    /** @brief 将载荷编码为带校验记录。 @param value: 待保存载荷。 @retval 完整记录。 */
    static constexpr RtcNoinitRecord encode(const Payload &value) noexcept
    {
        const auto raw = std::bit_cast<std::array<uint8_t, sizeof(Payload)>>(value);
        return RtcNoinitRecord{.magic = Magic, .check = digest(raw), .bytes = raw};
    }

    /**
     * @brief 校验并解码记录；仅热复位有效，冷上电或任意位翻转均返回空。
     * @param warmReset: true 表示软件/故障等热复位，false 表示上电冷启动。
     * @retval 解码后的载荷或 std::nullopt。
     */
    constexpr std::optional<Payload> decode(bool warmReset) const noexcept
    {
        if (!warmReset || magic != Magic || check != digest(bytes)) {
            return std::nullopt;
        }
        return std::bit_cast<Payload>(bytes);
    }

    /** @brief RTC_NOINIT 槽位包装：逐字节 volatile 成员，避免对 std::array 整体加 volatile 限定的标准限制。 */
    struct VolatileSlot {
        volatile uint32_t magic{};
        volatile uint32_t check{};
        std::array<volatile uint8_t, sizeof(Payload)> bytes{};
    };

    /** @brief 以逐成员 volatile 写安全落入 RTC_NOINIT 槽位。 @param dst: 目标槽。 @param value: 载荷。 */
    static void storeVolatile(VolatileSlot &dst, const Payload &value) noexcept
    {
        const auto encoded = encode(value);
        dst.magic = 0U;
        for (size_t i = 0U; i < encoded.bytes.size(); ++i) {
            dst.bytes[i] = encoded.bytes[i];
        }
        dst.check = encoded.check;
        dst.magic = encoded.magic;
    }

    /** @brief 以逐成员 volatile 读安全取出并校验 RTC_NOINIT 槽位。 @param src: 源槽。 @param warmReset: 是否热复位。 @retval 载荷或空。 */
    static std::optional<Payload> loadVolatile(const VolatileSlot &src, bool warmReset) noexcept
    {
        if (!warmReset) {
            return std::nullopt;
        }
        RtcNoinitRecord copy{};
        copy.magic = src.magic;
        copy.check = src.check;
        for (size_t i = 0U; i < copy.bytes.size(); ++i) {
            copy.bytes[i] = src.bytes[i];
        }
        return copy.decode(true);
    }
};

} // namespace app
