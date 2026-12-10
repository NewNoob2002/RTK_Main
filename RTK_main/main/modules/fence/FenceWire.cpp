// Nav 蓝牙线格式编解码。
// 无共享状态；支持长应答和 NVS 输入重叠。
#include "modules/fence/FenceWire.hpp"

#include <bit>
#include <cmath>
#include <cstring>

namespace app::fence {
namespace {
constexpr double kMinutesPerDegree = 60.0;
} // namespace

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
            std::memcpy(out.subspan(used).data(), slot.name.data(), kNameBytes);
            used += kNameBytes;
            ++out[0];
        }
    }
    return used;
}

size_t navDetail(std::span<const uint8_t> record, std::span<uint8_t> out) noexcept
{
    if (record.size() < kHeadBytes + kMinPoints * kPointBytes ||
        out.size() < record.size() + kPointBytes) {
        return 0U;
    }
    const size_t size = record.size();
    std::memmove(out.data(), record.data(), size);
    std::memcpy(out.subspan(size).data(), out.subspan(kHeadBytes).data(), kPointBytes);
    // 旧 Nav 应答的 22、23 均为保留，档案类型只用于设备内部。
    out[rec::kType] = 0U;
    out[rec::kReserved] = 0U;
    return size + kPointBytes;
}

bool navName(std::span<const uint8_t> payload, std::array<char, kNameBytes> &name) noexcept
{
    return payload.size() >= kNameBytes && normalizeName(payload.first(kNameBytes), name);
}

NavSetCode navSetCode(std::span<const uint8_t> payload) noexcept
{
    if (payload.size() <= kNavSetCodeOffset) {
        return NavSetCode::kInvalid;
    }
    // 枚举底层为 uint8_t，转换后检查合法码。删除兼容旧的短载荷。
    const auto code = static_cast<NavSetCode>(payload[kNavSetCodeOffset]);
    if (code == NavSetCode::kDelete) {
        return code;
    }
    if (payload.size() != navset::kBytes || code < NavSetCode::kStart ||
        code > NavSetCode::kPatch) {
        return NavSetCode::kInvalid;
    }
    if ((code == NavSetCode::kStart || code == NavSetCode::kPatch) &&
        (payload[navset::kEnabled] > 1U ||
         (payload[navset::kWarn] != 1U && payload[navset::kWarn] != 2U) ||
         payload[navset::kLed] > 1U || payload[navset::kBeep] > 1U ||
         payload[navset::kMotor] > 1U)) {
        return NavSetCode::kInvalid;
    }
    return code;
}

uint8_t navOutputs(std::span<const uint8_t> payload) noexcept
{
    // 调用方已验证三个开关均为 0/1。
    return static_cast<uint8_t>(payload[navset::kLed] | (payload[navset::kMotor] << 1U) |
                                (payload[navset::kBeep] << 2U));
}

std::span<const uint8_t> navImport(std::span<const uint8_t> payload) noexcept
{
    if (payload.size() >= kHeadBytes) {
        // 旧固件按字节 21 读取点，忽略附加的闭合点或填充。
        const size_t base = kHeadBytes + payload[rec::kCount] * kPointBytes;
        if (payload.size() >= base) {
            return payload.first(base);
        }
    }
    return payload;
}

bool normalizeNavCoordinates(std::span<uint8_t> record) noexcept
{
    if (record.size() < kHeadBytes ||
        record.size() != kHeadBytes + record[rec::kCount] * kPointBytes) {
        return false;
    }
    const auto points = record.subspan(kHeadBytes);
    bool degreesMinutes = false;
    for (size_t i = 0U; i < points.size(); i += 8U) {
        const double value = readCoordinate(points.subspan(i).first<8>());
        if (!std::isfinite(value)) {
            return false;
        }
        const double limit = i % kPointBytes == 0U ? kMaxLatDeg : kMaxLonDeg;
        degreesMinutes |= std::abs(value) > limit;
    }
    if (degreesMinutes) {
        for (size_t i = 0U; i < points.size(); i += 8U) {
            const auto coordinate = points.subspan(i).first<8>();
            const double value = readCoordinate(coordinate);
            const double magnitude = std::abs(value);
            const double limit = i % kPointBytes == 0U ? kMaxLatDeg : kMaxLonDeg;
            if (magnitude > limit * 100.0) {
                return false;
            }
            const double degrees = std::floor(magnitude / 100.0);
            const double minutes = magnitude - 100.0 * degrees;
            if (minutes >= kMinutesPerDegree) {
                return false;
            }
            writeCoordinate(coordinate,
                            std::copysign(degrees + minutes / kMinutesPerDegree, value));
        }
    }
    return true;
}

void writeCoordinate(std::span<uint8_t, 8> out, double value) noexcept
{
    uint64_t bits = std::bit_cast<uint64_t>(value);
    for (auto &byte : out) {
        // 取最低 8 位。
        byte = static_cast<uint8_t>(bits & UINT8_MAX);
        bits >>= 8U;
    }
}
} // namespace app::fence
