// NMEA 2000 公共值类型、PGN 目录、能力门控与 CAN 抽象操作表（ADR-0032）。
// 纯数据与 constexpr 查询，无平台依赖、不分配堆，线程/ISR 安全。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "gnss/Types.hpp"

namespace n2k {

/** 支持发布的 8 类 GNSS/姿态 PGN（ADR-0032）。顺序即掩码位与配置数组下标，只追加不重排。 */
enum class Pgn : uint8_t {
    kLatLonRapid = 0U,    ///< PGN 129025 位置快速更新
    kCogSogRapid = 1U,    ///< PGN 129026 对地航向航速快速更新
    kGnss = 2U,           ///< PGN 129029 GNSS 完整定位
    kSystemTime = 3U,     ///< PGN 126992 系统时间
    kGnssDop = 4U,        ///< PGN 129539 精度因子
    kGnssSatsInView = 5U, ///< PGN 129540 可见卫星
    kHeading = 6U,        ///< PGN 127250 船首向（需双天线）
    kAttitude = 7U,       ///< PGN 127257 姿态（需 IMU 或组合导航）
    kCount = 8U,
};

inline constexpr size_t kPgnCount = static_cast<size_t>(Pgn::kCount);
inline constexpr size_t kMacBytes = 6U;
inline constexpr uint16_t kMinPeriodMs = 50U;
inline constexpr uint16_t kMaxPeriodMs = 60000U;
inline constexpr uint16_t kDefaultFastPeriodMs = 100U;
inline constexpr uint16_t kDefaultCogPeriodMs = 250U;
inline constexpr uint16_t kDefaultSlowPeriodMs = 1000U;

/** NMEA 2000 设备身份默认值（ADR-0032）。 */
inline constexpr uint8_t kDefaultSourceAddress = 22U;
inline constexpr uint8_t kDeviceClassNavigation = 60U;
inline constexpr uint8_t kDeviceFunctionGnss = 145U;
inline constexpr uint16_t kUnregisteredManufacturerCode = 2046U;
inline constexpr uint8_t kIndustryGroupMarine = 4U;
inline constexpr uint16_t kDefaultProductCode = 200U;
inline constexpr uint32_t kMaxUniqueNumber = 0x1FFFFFU; // ISO NAME 唯一号 21 位上限

/**
 * @brief 取得 PGN 对应的掩码位
 * @param pgn: PGN 枚举值
 * @retval 对应位掩码；越界返回 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t pgnBit(Pgn pgn) noexcept
{
    const auto idx = static_cast<unsigned>(pgn);
    if (idx >= kPgnCount) {
        return 0U;
    }
    // idx < 8，左移结果必在 uint8_t 范围内。
    return static_cast<uint8_t>(1U << idx);
}

/**
 * @brief 取得 PGN 的标准编号
 * @param pgn: PGN 枚举值
 * @retval 标准 PGN 编号；越界返回 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint32_t pgnNumber(Pgn pgn) noexcept
{
    constexpr std::array<uint32_t, kPgnCount> kNumbers{
        129025U, 129026U, 129029U, 126992U, 129539U, 129540U, 127250U, 127257U,
    };
    const auto idx = static_cast<size_t>(pgn);
    return idx < kPgnCount ? kNumbers[idx] : 0U;
}

/**
 * @brief 取得 PGN 的控制台与日志短名
 * @param pgn: PGN 枚举值
 * @retval 静态短名字符串；越界返回 "unknown"
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr const char *pgnName(Pgn pgn) noexcept
{
    constexpr std::array<const char *, kPgnCount> kNames{
        "129025", "129026", "129029", "126992", "129539", "129540", "127250", "127257",
    };
    const auto idx = static_cast<size_t>(pgn);
    return idx < kPgnCount ? kNames[idx] : "unknown";
}

/**
 * @brief 按数字编号字符串或别名解析 PGN 枚举
 * @param text: 输入文本（如 "129025" 或 "pos"/"cog"/"gnss"/"time"/"dop"/"sats"/"heading"/"att"）
 * @retval 匹配的 PGN；无法识别返回 std::nullopt
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr std::optional<Pgn> pgnFromText(std::string_view text) noexcept
{
    if (text == "129025" || text == "pos") {
        return Pgn::kLatLonRapid;
    }
    if (text == "129026" || text == "cog") {
        return Pgn::kCogSogRapid;
    }
    if (text == "129029" || text == "gnss") {
        return Pgn::kGnss;
    }
    if (text == "126992" || text == "time") {
        return Pgn::kSystemTime;
    }
    if (text == "129539" || text == "dop") {
        return Pgn::kGnssDop;
    }
    if (text == "129540" || text == "sats") {
        return Pgn::kGnssSatsInView;
    }
    if (text == "127250" || text == "heading") {
        return Pgn::kHeading;
    }
    if (text == "127257" || text == "att") {
        return Pgn::kAttitude;
    }
    return std::nullopt;
}

/**
 * @brief 按接收机能力与板级接线计算允许发送的 PGN 掩码（ADR-0032）
 * @param gnssCaps: 接收机能力位（gnss::cap::*）
 * @param dualAntenna: 板级 Profile 是否标明已接双天线
 * @param hasImu: 板级是否具备姿态 IMU
 * @retval 可用 PGN 位掩码；前 6 项始终置位，127250 须同时具备 kHeading 与双天线
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t availablePgnMask(uint32_t gnssCaps, bool dualAntenna,
                                                 bool hasImu) noexcept
{
    unsigned mask = static_cast<unsigned>(pgnBit(Pgn::kLatLonRapid)) |
                    static_cast<unsigned>(pgnBit(Pgn::kCogSogRapid)) |
                    static_cast<unsigned>(pgnBit(Pgn::kGnss)) |
                    static_cast<unsigned>(pgnBit(Pgn::kSystemTime)) |
                    static_cast<unsigned>(pgnBit(Pgn::kGnssDop)) |
                    static_cast<unsigned>(pgnBit(Pgn::kGnssSatsInView));
    if (((gnssCaps & gnss::cap::kHeading) != 0U) && dualAntenna) {
        mask |= static_cast<unsigned>(pgnBit(Pgn::kHeading));
    }
    if (hasImu || ((gnssCaps & gnss::cap::kIns) != 0U)) {
        mask |= static_cast<unsigned>(pgnBit(Pgn::kAttitude));
    }
    // 全部 8 个位均位于 0..7，转 uint8_t 无损。
    return static_cast<uint8_t>(mask);
}

/** 每类 PGN 的发送周期配置（0 表示关闭；非零须在 kMinPeriodMs..kMaxPeriodMs 之间）。 */
struct PgnConfig {
    std::array<uint16_t, kPgnCount> periodMs{
        kDefaultFastPeriodMs, // 129025 位置快速更新 10 Hz
        kDefaultCogPeriodMs,  // 129026 航速航向 4 Hz
        kDefaultSlowPeriodMs, // 129029 完整定位 1 Hz
        kDefaultSlowPeriodMs, // 126992 系统时间 1 Hz
        kDefaultSlowPeriodMs, // 129539 DOP 1 Hz
        kDefaultSlowPeriodMs, // 129540 可见卫星 1 Hz
        kDefaultFastPeriodMs, // 127250 船首向（受能力门控）
        kDefaultFastPeriodMs, // 127257 姿态（受能力门控）
    };

    /**
     * @brief 校验周期取值是否合法（0 关闭，或位于 kMinPeriodMs..kMaxPeriodMs）
     * @param ms: 目标周期（毫秒）
     * @retval true 合法
     * @retval false 越界
     * @note 纯函数，线程/ISR 安全。
     */
    [[nodiscard]] static constexpr bool isValidPeriod(uint16_t ms) noexcept
    {
        return ms == 0U || (ms >= kMinPeriodMs && ms <= kMaxPeriodMs);
    }

    /**
     * @brief 读取指定 PGN 的当前周期
     * @param pgn: PGN 枚举值
     * @retval 周期（毫秒），0 表示关闭
     * @note 纯函数，线程/ISR 安全。
     */
    [[nodiscard]] constexpr uint16_t periodOf(Pgn pgn) const noexcept
    {
        const auto idx = static_cast<size_t>(pgn);
        return idx < kPgnCount ? periodMs[idx] : 0U;
    }

    /**
     * @brief 设置指定 PGN 的发送周期
     * @param pgn: PGN 枚举值
     * @param ms: 目标周期（0 关闭，或 kMinPeriodMs..kMaxPeriodMs）
     * @retval true 已更新
     * @retval false 参数非法，原配置不变
     * @note 纯函数，线程/ISR 安全。
     */
    [[nodiscard]] constexpr bool setPeriod(Pgn pgn, uint16_t ms) noexcept
    {
        const auto idx = static_cast<size_t>(pgn);
        if (idx >= kPgnCount || !isValidPeriod(ms)) {
            return false;
        }
        periodMs[idx] = ms;
        return true;
    }
};

/** 经典 29 位扩展 CAN 帧，供协议栈与底层 TWAI/主机桩交换。 */
struct CanFrame {
    uint32_t id = 0U;
    uint8_t len = 0U;
    std::array<uint8_t, 8U> data{};
};

/** 底层 CAN 收发操作表（纯 C 函数指针，无虚函数，便于主机桩与 ESP TWAI 共享）。 */
struct CanOps {
    bool (*open)(void *ctx) noexcept = nullptr;
    bool (*send)(void *ctx, uint32_t id, uint8_t len, const uint8_t *buf) noexcept = nullptr;
    bool (*recv)(void *ctx, CanFrame &out) noexcept = nullptr;
    void *ctx = nullptr;
};

/** NMEA 2000 节点身份与产品信息（字符指针须覆盖节点生命周期或指向静态存储）。 */
struct DeviceIdentity {
    uint32_t uniqueNumber = 1U;
    uint8_t sourceAddress = kDefaultSourceAddress;
    uint8_t deviceClass = kDeviceClassNavigation;
    uint8_t deviceFunction = kDeviceFunctionGnss;
    uint16_t manufacturerCode = kUnregisteredManufacturerCode;
    uint8_t industryGroup = kIndustryGroupMarine;
    uint16_t productCode = kDefaultProductCode;
    const char *modelId = "S20";
    const char *swCode = "0.0.0";
    const char *modelVersion = "V1.2";
    const char *serialCode = "000000";
};

/** 可选双天线船首向样本（单位 0.01 度，范围 0..35999）。 */
struct HeadingSample {
    bool valid = false;
    uint16_t headingCdeg = 0U;
    uint32_t updateMs = 0U;
};

/** 可选姿态样本（单位 0.01 度，偏航/俯仰/横滚）。 */
struct AttitudeSample {
    bool valid = false;
    int16_t yawCdeg = 0;
    int16_t pitchCdeg = 0;
    int16_t rollCdeg = 0;
    uint32_t updateMs = 0U;
};

/** 单轮轮询的只读输入快照。 */
struct InputSnapshot {
    const gnss::Fix *fix = nullptr;
    const gnss::SatTable *sats = nullptr;
    HeadingSample heading{};
    AttitudeSample attitude{};
    uint8_t availableMask = 0U;
};

/** 协议栈运行期统计快照。 */
struct Stats {
    bool open = false;
    uint8_t sourceAddress = 0U;
    uint8_t availableMask = 0U;
    uint32_t txFrames = 0U;
    uint32_t rxFrames = 0U;
    uint32_t txFail = 0U;
    std::array<uint32_t, kPgnCount> pgnSent{};
};

} // namespace n2k
