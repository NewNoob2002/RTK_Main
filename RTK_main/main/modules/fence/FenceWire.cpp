// Nav 蓝牙线格式编解码。
// 无共享状态；支持长应答和 NVS 输入重叠。
#include "modules/fence/FenceWire.hpp"

#include <bit>
#include <cstring>

namespace app::fence {
size_t navList(std::span<const Slot> slots, std::span<uint8_t> out) noexcept
{
    if (out.empty()) {
        return 0U;
    }
    size_t used = 1U;
    out[0] = 0U;
    for (const auto &slot : slots) {
        if (slot.count != 0U) {
            if (out.size() - used < kNameBytes || out[0] == UINT8_MAX) {
                return 0U;
            }
            std::memcpy(out.data() + used, slot.name.data(), kNameBytes);
            used += kNameBytes;
            ++out[0];
        }
    }
    return used;
}

size_t navDetail(std::span<const uint8_t> record, std::span<uint8_t> out) noexcept
{
    if (record.size() < kHeadBytes + 3U * kPointBytes || out.size() < record.size() + kPointBytes) {
        return 0U;
    }
    const size_t size = record.size();
    std::memmove(out.data(), record.data(), size);
    std::memcpy(out.data() + size, out.data() + kHeadBytes, kPointBytes);
    // 旧 Nav 应答的 22、23 均为保留，档案类型只用于设备内部。
    out[22] = 0U;
    out[23] = 0U;
    return size + kPointBytes;
}

bool navName(std::span<const uint8_t> payload, bool deleting,
             std::array<char, kNameBytes> &name) noexcept
{
    if (deleting ? (payload.size() < 18U || payload[17] != 5U) : payload.size() < kNameBytes) {
        return false;
    }
    return normalizeName(payload.first(kNameBytes), name);
}

std::span<const uint8_t> navImport(std::span<const uint8_t> payload) noexcept
{
    if (payload.size() >= kHeadBytes) {
        // 旧固件按字节 21 读取点，忽略附加的闭合点或填充。
        const size_t base = kHeadBytes + payload[21] * kPointBytes;
        if (payload.size() >= base) {
            return payload.first(base);
        }
    }
    return payload;
}

void writeCoordinate(std::span<uint8_t, 8> out, double value) noexcept
{
    uint64_t bits = std::bit_cast<uint64_t>(value);
    for (auto &byte : out) {
        // 取最低 8 位。
        byte = static_cast<uint8_t>(bits & 0xffU);
        bits >>= 8U;
    }
}
} // namespace app::fence
