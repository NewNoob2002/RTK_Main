// NMEA 2000 节点唯一号派生实现（FNV-1a 折叠至 21 位有效域）。
// 纯计算，无平台依赖、不分配堆，线程/ISR 安全。
#include "n2k/Identity.hpp"

#include "n2k/Types.hpp"

namespace n2k {
namespace {

constexpr uint32_t kFnvOffsetBasis = 2166136261U;
constexpr uint32_t kFnvPrime = 16777619U;

/**
 * @brief 计算字节切片的 32 位 FNV-1a 散列
 * @param bytes: 输入字节序列
 * @retval 32 位散列值
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] uint32_t fnv1a32(std::span<const uint8_t> bytes) noexcept
{
    uint32_t hash = kFnvOffsetBasis;
    for (const uint8_t b : bytes) {
        hash ^= b;
        hash *= kFnvPrime;
    }
    return hash;
}

} // namespace

uint32_t deriveUniqueNumber(std::string_view sn, std::span<const uint8_t, kMacBytes> mac) noexcept
{
    uint32_t hash = kFnvOffsetBasis;
    if (!sn.empty()) {
        for (const char ch : sn) {
            hash ^= static_cast<uint8_t>(ch); // char 逐字节按无符号参与散列
            hash *= kFnvPrime;
        }
    } else {
        hash = fnv1a32(mac);
    }
    const uint32_t folded = (hash ^ (hash >> 21U)) & kMaxUniqueNumber;
    if (folded == 0U || folded == kMaxUniqueNumber) {
        return 1U;
    }
    return folded;
}

} // namespace n2k
