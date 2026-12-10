// 围栏几何判定及协议坐标读取。
// 纯计算，无共享状态；调用方串行化输出状态，非 ISR。
#include "modules/fence/FenceGeo.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace app::fence {
namespace {
constexpr double kScale = 1e7;
constexpr double kHalf = 0.5;
// 经度跨度 180° 的定点值。
constexpr int64_t kHalfTurnE7 = 1800000000LL;
// 共线判定的相对容差。
constexpr double kEdgeTolerance = 1e-9;
constexpr double kRad = std::numbers::pi / 180.0;
constexpr double kMetersPerUnit = 6378137.0 * kRad / kScale;

struct Local {
    double x{};
    double y{};
};

/** @brief 读取已校验的定点坐标。 @param bytes: 坐标字节。 @param index: 点下标。 @retval 定点坐标。 */
Point at(std::span<const uint8_t> bytes, size_t index) noexcept
{
    Point out{};
    static_cast<void>(readPoint(bytes, index, out));
    return out;
}

/**
 * @brief 计算局部平面经向尺度的余弦近似。
 * @param lat: 1e-7 度的首点纬度。
 * @retval 每定点单位的局部米数。
 * @note 仅在 ±90° 内使用。八阶泰勒余项小于 2.6e-5；经向比例恒正，保留边界与奇偶关系。
 */
double eastScale(int32_t lat) noexcept
{
    const double radians = double(lat) * (kRad / kScale);
    const double square = radians * radians;
    // cos 泰勒展开系数 1/2!、1/4!、1/6!、1/8!。
    constexpr double kC2 = 1.0 / 2.0;
    constexpr double kC4 = 1.0 / 24.0;
    constexpr double kC6 = 1.0 / 720.0;
    constexpr double kC8 = 1.0 / 40320.0;
    const double factor = 1.0 - square * (kC2 - square * (kC4 - square * (kC6 - square * kC8)));
    return factor * kMetersPerUnit;
}

/** @brief 转为局部米制平面。 @param point: 定点坐标。 @param origin: 首点。 @param east: 经度米制系数。 @retval 局部位置。 */
Local local(Point point, Point origin, double east) noexcept
{
    return {(double(point.lon) - double(origin.lon)) * east,
            (double(point.lat) - double(origin.lat)) * kMetersPerUnit};
}

/** @brief 线段与点的有向面积。 @param a: 起点。 @param b: 终点。 @param p: 测试点。 @retval 叉积。 */
double area(Local a, Local b, Local p) noexcept
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

/** @brief 判断点是否在闭线段上。 @param a: 起点。 @param b: 终点。 @param p: 测试点。 @param cross: 有向面积。 @retval 在线段上为真。 */
bool onEdge(Local a, Local b, Local p, double cross) noexcept
{
    const double tolerance = kEdgeTolerance * (std::abs(b.x - a.x) + std::abs(b.y - a.y) + 1.0);
    return std::abs(cross) <= tolerance && p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
           p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

/** @brief 检查两条边是否相交。 @param a: 第一边起点。 @param b: 第一边终点。 @param c: 第二边起点。 @param d: 第二边终点。 @retval 相交时为真。 */
bool intersect(Local a, Local b, Local c, Local d) noexcept
{
    const double ac = area(a, b, c);
    const double ad = area(a, b, d);
    const double ca = area(c, d, a);
    const double cb = area(c, d, b);
    return ((ac > 0.0) != (ad > 0.0) && (ca > 0.0) != (cb > 0.0)) || onEdge(a, b, c, ac) ||
           onEdge(a, b, d, ad) || onEdge(c, d, a, ca) || onEdge(c, d, b, cb);
}
} // namespace

double readCoordinate(std::span<const uint8_t, 8> bytes) noexcept
{
    uint64_t bits = 0U;
    for (size_t i = 0; i < bytes.size(); ++i) {
        bits |= static_cast<uint64_t>(bytes[i]) << (8U * i);
    }
    return std::bit_cast<double>(bits);
}

bool Box::contains(Point point) const noexcept
{
    return point.lat >= min.lat && point.lat <= max.lat && point.lon >= min.lon &&
           point.lon <= max.lon;
}

bool quantize(double lat, double lon, Point &out) noexcept
{
    if (!std::isfinite(lat) || !std::isfinite(lon) || std::abs(lat) > kMaxLatDeg ||
        std::abs(lon) > kMaxLonDeg) {
        return false;
    }
    // 经纬度范围已校验，四舍五入后均可由 int32_t 表示。
    out = {static_cast<int32_t>(lat * kScale + (lat < 0.0 ? -kHalf : kHalf)),
           static_cast<int32_t>(lon * kScale + (lon < 0.0 ? -kHalf : kHalf))};
    return true;
}

bool readPoint(std::span<const uint8_t> bytes, size_t index, Point &out) noexcept
{
    constexpr size_t kCoordinate = kCoordBytes;
    constexpr size_t kPair = 2U * kCoordinate;
    if (index >= bytes.size() / kPair) {
        return false;
    }
    const auto point = bytes.subspan(index * kPair);
    return quantize(readCoordinate(point.first<kCoordinate>()),
                    readCoordinate(point.subspan<kCoordinate, kCoordinate>()), out);
}

Box bounds(std::span<const uint8_t> bytes, size_t count) noexcept
{
    const auto first = at(bytes, 0U);
    Box box{first, first};
    for (size_t i = 1U; i < count; ++i) {
        const auto p = at(bytes, i);
        box.min = {std::min(box.min.lat, p.lat), std::min(box.min.lon, p.lon)};
        box.max = {std::max(box.max.lat, p.lat), std::max(box.max.lon, p.lon)};
    }
    return box;
}

bool crossesMeridian(const Box &box) noexcept
{
    return static_cast<int64_t>(box.max.lon) - box.min.lon > kHalfTurnE7;
}

Inside locate(std::span<const uint8_t> bytes, size_t count, const Box &box, Point point) noexcept
{
    if (crossesMeridian(box)) {
        return Inside::kUnsupported;
    }
    if (count < kMinPoints || !box.contains(point)) {
        return Inside::kOut;
    }
    const Point origin = at(bytes, 0U);
    const double east = eastScale(origin.lat);
    const Local p = local(point, origin, east);
    Local a = local(at(bytes, count - 1U), origin, east);
    bool inside = false;
    for (size_t i = 0U; i < count; ++i) {
        const Local b = local(at(bytes, i), origin, east);
        const double cross = area(a, b, p);
        if (onEdge(a, b, p, cross)) {
            return Inside::kIn;
        }
        if ((a.y > p.y) != (b.y > p.y) && ((cross > 0.0) == (b.y > a.y))) {
            inside = !inside;
        }
        a = b;
    }
    return inside ? Inside::kIn : Inside::kOut;
}

bool selfIntersects(std::span<const uint8_t> bytes, size_t count) noexcept
{
    const Point origin = at(bytes, 0U);
    const double east = eastScale(origin.lat);
    for (size_t i = 0; i + 2U < count; ++i) {
        const Local a = local(at(bytes, i), origin, east);
        const Local b = local(at(bytes, i + 1U), origin, east);
        const size_t end = i == 0U ? count - 1U : count;
        for (size_t j = i + 2U; j < end; ++j) {
            const Local c = local(at(bytes, j), origin, east);
            const Local d = local(at(bytes, (j + 1U) % count), origin, east);
            if (intersect(a, b, c, d)) {
                return true;
            }
        }
    }
    return false;
}

void settle(Inside &state, Inside &previous, Inside next) noexcept
{
    if (next == Inside::kUnsupported || next == Inside::kUnknown || next == previous) {
        state = next;
    }
    previous = next;
}
} // namespace app::fence
