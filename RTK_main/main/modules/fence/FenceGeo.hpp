// 围栏坐标、包围盒和局部平面判定。
// 纯逻辑，调用方独占输入输出，非 ISR。
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace app::fence {

// 定点坐标为 1e-7 度；GNSS 输入为 1e-9 度。
inline constexpr unsigned kE7Digits = 7U;
inline constexpr double kE7ToDeg = 1e-7;
inline constexpr unsigned kE9Digits = 9U;
inline constexpr double kE9ToDeg = 1e-9;
inline constexpr double kMaxLatDeg = 90.0;
inline constexpr double kMaxLonDeg = 180.0;
// 合法多边形的最少顶点数。
inline constexpr size_t kMinPoints = 3U;
// 每个坐标为小端 binary64。
inline constexpr size_t kCoordBytes = sizeof(double);

struct Point {
    int32_t lat{};
    int32_t lon{};
    bool operator==(const Point &) const = default;
};

struct Box {
    Point min{};
    Point max{};
    /** @brief 判断定点坐标是否位于包围盒内。 @param point: 位置。 @retval 包含时为真。 */
    [[nodiscard]] bool contains(Point point) const noexcept;
};

enum class Inside : uint8_t { kUnknown, kOut, kIn, kUnsupported, kDeferred };

/** @brief 读取小端 binary64 坐标。 @param bytes: 8 字节。 @retval 解码值。 */
[[nodiscard]] double readCoordinate(std::span<const uint8_t, 8> bytes) noexcept;
/** @brief 将 WGS84 坐标量化到 1e-7 度。 @param lat: 纬度。 @param lon: 经度。 @param out: 输出。 @retval 输入有效时为真。 */
[[nodiscard]] bool quantize(double lat, double lon, Point &out) noexcept;
/** @brief 读取记录中一点。 @param bytes: 坐标双精度小端字节。 @param index: 点下标。 @param out: 量化坐标。 @retval 记录字段有效时为真。 */
[[nodiscard]] bool readPoint(std::span<const uint8_t> bytes, size_t index, Point &out) noexcept;
/** @brief 求包围盒。 @param bytes: 已校验的双精度字节。 @param count: 点数。 @retval 包围盒。 */
[[nodiscard]] Box bounds(std::span<const uint8_t> bytes, size_t count) noexcept;
/** @brief 偶奇规则判定边界在内。 @param bytes: 坐标字节。 @param count: 点数。 @param box: 包围盒。 @param point: 定位。 @retval 槽位内外状态。 */
[[nodiscard]] Inside locate(std::span<const uint8_t> bytes, size_t count, const Box &box,
                            Point point) noexcept;
/** @brief 检查非相邻边是否相交。 @param bytes: 坐标字节。 @param count: 点数。 @retval 自交时为真。 */
[[nodiscard]] bool selfIntersects(std::span<const uint8_t> bytes, size_t count) noexcept;
/** @brief 判断多边形是否跨经线。 @param box: 包围盒。 @retval 经度跨度超过 180 度时为真。 */
[[nodiscard]] bool crossesMeridian(const Box &box) noexcept;
/** @brief 两次连续有效判定后才切换。 @param state: 已确认状态。 @param previous: 上次原始结果。 @param next: 当前原始结果。 */
void settle(Inside &state, Inside &previous, Inside next) noexcept;
} // namespace app::fence
