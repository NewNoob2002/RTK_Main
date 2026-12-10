// 持久化目录实现（ADR-0010 §2.10）：每个类别一个条件块，功能关闭时登记空表而不是改表的形状。
// 只含常量表与纯查询函数，无运行期状态；可在任何任务读取，ISR 安全。

#include "modules/storage/StoreCatalog.hpp"
#include "modules/storage/StorageModule.hpp"
#include "modules/storage/StoreKeys.hpp"

#include <array>
#include <cstdint>
#include <string_view>

#include "AppConfig.hpp"
#include "fw/Trace.hpp" // FW_TRACE_ENABLED

#if FW_TRACE_ENABLED
#include "modules/debug/DebugKeys.hpp"
#endif
#if RTK_GNSS_ENABLED
#include "gnss/Types.hpp"
#include "modules/gnss/GnssKeys.hpp"
#endif

namespace app {

namespace {

#if RTK_GNSS_ENABLED
constexpr std::span<const fw::StoreKey> kGnssConfig{gnss_store::kConfigKeys};
constexpr std::span<const fw::StoreKey> kGnssBase{gnss_store::kBaseKeys};
constexpr std::span<const fw::StoreKey> kGnssCache{gnss_store::kCacheKeys};

/**
 * @brief  gnss.base 的枚举数值显示名（mode / base_type）
 * @param  key: 键名
 * @param  value: NVS 读出的数值
 * @retval 可读枚举名；其他键或越界值返回 nullptr
 */
const char *gnssBaseValueName(std::string_view key, uint32_t value) noexcept
{
    if (key == "mode") {
        if (value == static_cast<uint32_t>(WorkModeKind::kRover)) {
            return "rover";
        }
        if (value == static_cast<uint32_t>(WorkModeKind::kBase)) {
            return "base";
        }
        if (value == static_cast<uint32_t>(WorkModeKind::kSmartBase)) {
            return "smartbase";
        }
    }
    if (key == "base_type") {
        if (value == static_cast<uint32_t>(BaseType::kSurvey)) {
            return "survey";
        }
        if (value == static_cast<uint32_t>(BaseType::kFixed)) {
            return "fixed";
        }
    }
    return nullptr;
}
constexpr StoreValueName kGnssBaseNames = &gnssBaseValueName;

/**
 * @brief 显示 out 的原有 blob 长度，记录字段剩余空间用于定长补齐。
 * @param bytes: 已校验的 cfg_v1。
 * @param index: 控制台字段下标。
 * @param width: 记录中的字段宽度。
 * @retval 显示长度。
 * @note 纯函数，线程安全。
 */
size_t gnssConfigFieldSize(std::span<const uint8_t> bytes, size_t index, size_t width) noexcept
{
    return index == gnss_store::kOutKeyIndex ? bytes[offsetof(gnss_store::ConfigRecord, outLen)]
                                             : width;
}
constexpr StoreGroup kGnssConfigGroup{"gnss.config",
                                      "GNSS user settings",
                                      kGnssConfig,
                                      nullptr,
                                      &gnss_store::kConfigRecordKey,
                                      &gnss_store::validConfigRecord,
                                      kGnssConfig.size() - 1U,
                                      &gnssConfigFieldSize};
constexpr StoreGroup kGnssBaseGroup{
    "gnss.base",     "GNSS work mode & base settings", kGnssBase,
    kGnssBaseNames,  &gnss_store::kBaseRecordKey,      &gnss_store::validBaseRecord,
    kGnssBase.size()};
static_assert(sizeof(gnss_store::ConfigRecord) <= store::kMaxBlobKeyBytes &&
              sizeof(gnss_store::BaseRecord) <= store::kMaxBlobKeyBytes);
/** @brief 校验落盘记录相邻字段紧密排列（无填充）。 @param prevOffset: 前字段偏移。 @param prevSize: 前字段字节数。 @param offset: 当前字段偏移。 @retval 无填充返回 true。 */
[[nodiscard]] constexpr bool packedAfter(size_t prevOffset, size_t prevSize, size_t offset) noexcept
{
    return offset == prevOffset + prevSize;
}
using gnss_store::BaseRecord;
using gnss_store::ConfigRecord;
static_assert(offsetof(ConfigRecord, rate) == 0U &&
              packedAfter(offsetof(ConfigRecord, rate), sizeof(ConfigRecord::rate),
                          offsetof(ConfigRecord, gsv)) &&
              packedAfter(offsetof(ConfigRecord, gsv), sizeof(ConfigRecord::gsv),
                          offsetof(ConfigRecord, out)) &&
              packedAfter(offsetof(ConfigRecord, out), data::GnssOutConfig::kBlobBytes,
                          offsetof(ConfigRecord, ggaGate)) &&
              packedAfter(offsetof(ConfigRecord, ggaGate), sizeof(ConfigRecord::ggaGate),
                          offsetof(ConfigRecord, ggaMinSats)));
static_assert(offsetof(BaseRecord, mode) == 0U &&
              packedAfter(offsetof(BaseRecord, mode), sizeof(BaseRecord::mode),
                          offsetof(BaseRecord, baseType)) &&
              packedAfter(offsetof(BaseRecord, baseType), sizeof(BaseRecord::baseType),
                          offsetof(BaseRecord, svyS)) &&
              packedAfter(offsetof(BaseRecord, svyS), sizeof(BaseRecord::svyS),
                          offsetof(BaseRecord, svyAccCm)) &&
              packedAfter(offsetof(BaseRecord, svyAccCm), sizeof(BaseRecord::svyAccCm),
                          offsetof(BaseRecord, svyToS)) &&
              packedAfter(offsetof(BaseRecord, svyToS), sizeof(BaseRecord::svyToS),
                          offsetof(BaseRecord, fixLat)) &&
              packedAfter(offsetof(BaseRecord, fixLat), sizeof(BaseRecord::fixLat),
                          offsetof(BaseRecord, fixLon)) &&
              packedAfter(offsetof(BaseRecord, fixLon), sizeof(BaseRecord::fixLon),
                          offsetof(BaseRecord, fixHeight)) &&
              packedAfter(offsetof(BaseRecord, fixHeight), sizeof(BaseRecord::fixHeight),
                          offsetof(BaseRecord, rtcmOut)) &&
              packedAfter(offsetof(BaseRecord, rtcmOut), sizeof(BaseRecord::rtcmOut),
                          offsetof(BaseRecord, msm)));

/**
 * @brief  gnss.cache 的数值显示名：family/model 存的是 gnss::Family/Model 枚举值
 * @param  key: 键名
 * @param  value: NVS 读出的数值
 * @retval 家族/型号短名；其他键或越界值返回 nullptr
 */
const char *gnssCacheValueName(std::string_view key, uint32_t value) noexcept
{
    if (value > UINT8_MAX) {
        return nullptr;
    }
    const auto narrow = static_cast<uint8_t>(value);
    if (key == "family") {
        const auto family = gnss::familyFromU8(narrow);
        return family.has_value() ? gnss::familyName(*family) : nullptr;
    }
    if (key == "model") {
        const auto model = gnss::modelFromU8(narrow);
        return model.has_value() ? gnss::modelName(*model) : nullptr;
    }
    return nullptr;
}
constexpr StoreValueName kGnssCacheNames = &gnssCacheValueName;
#else
constexpr StoreGroup kGnssConfigGroup{"gnss.config", "GNSS user settings", {}};
constexpr StoreGroup kGnssBaseGroup{"gnss.base", "GNSS work mode & base settings", {}};
constexpr std::span<const fw::StoreKey> kGnssCache{};
constexpr StoreValueName kGnssCacheNames = nullptr;
#endif

#if FW_TRACE_ENABLED
constexpr std::span<const fw::StoreKey> kDebug{debug::kKeys};
#else
constexpr std::span<const fw::StoreKey> kDebug{};
#endif

/**
 * @brief 为目录键附加启动加载回调。
 * @param key: NVS 键。
 * @param load: 加载回调。
 * @retval 含有加载回调的键定义。
 */
constexpr fw::StoreKey withLoader(fw::StoreKey key, decltype(fw::StoreBinding::load) load) noexcept
{
    key.binding.load = load;
    return key;
}

constexpr std::array kPhoneKeys{
    withLoader(store::kPhoneHeightKey, &StorageModule::loadPhoneHeight),
    withLoader(store::kPhonePppKey, &StorageModule::loadPhonePpp),
    withLoader(store::kPhoneSatCfgKey, &StorageModule::loadPhoneSatCfg),
    withLoader(store::kPhonePnKey, &StorageModule::loadPhonePn),
    withLoader(store::kPhoneJsonSrvKey, &StorageModule::loadPhoneJsonSrv),
    withLoader(store::kPhoneJsonExtKey, &StorageModule::loadPhoneJsonExt),
};
static_assert(fw::uniqueKeys(kPhoneKeys));

constexpr std::array kBtKeys{
    withLoader(store::kBtPairNextKey, &StorageModule::loadBtPairNext),
};
static_assert(fw::uniqueKeys(kBtKeys));

constexpr std::array<StoreGroup, 6U> kCatalog{{
    kGnssConfigGroup,
    kGnssBaseGroup,
    {"gnss.cache", "last detected GNSS receiver (probe hint)", kGnssCache, kGnssCacheNames},
    {"phone", "phone protocol settings", kPhoneKeys, nullptr},
    {"bt", "Bluetooth startup settings", kBtKeys, nullptr},
    {"debug", "trace settings", kDebug, nullptr},
}};

} // namespace

std::span<const StoreGroup> storeCatalog() noexcept
{
    return kCatalog;
}

} // namespace app
