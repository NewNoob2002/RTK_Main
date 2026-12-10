// GNSS 模块的持久化键表（ADR-0010 §2.7）：NVS 命名空间 "gnss"，分为用户配置组与探测缓存组（storage 目录见
// storeCatalog）。 常量表，可被 storage 在启动早期遍历；非 ISR，无副作用。
#pragma once

#include <algorithm>
#include <array>

#include "data/GnssOutput.hpp"
#include "fw/StoreKey.hpp"
#include "modules/gnss/GnssBaseConfig.hpp"
#include "modules/gnss/GnssModule.hpp"

namespace app::gnss_store {

inline constexpr size_t kRateKeyIndex = 0U;
inline constexpr size_t kOutKeyIndex = 2U;
inline constexpr size_t kGgaGateKeyIndex = 3U;
inline constexpr size_t kGgaMinSatsKeyIndex = 4U;

/**
 * @brief 校验设置命令允许的串口速率。
 * @param baud: 波特率。
 * @retval true 支持；false 其他。
 */
constexpr bool validUserBaud(uint32_t baud) noexcept
{
    constexpr std::array<uint32_t, 8U> kSupported{9600U,   19200U,  38400U,  57600U,
                                                  115200U, 230400U, 460800U, 921600U};
    for (const uint32_t candidate : kSupported) {
        if (baud == candidate) {
            return true;
        }
    }
    return false;
}

// gnss.config 控制台字段，除 baud 外按 cfg_v1 的字节布局排列。
inline constexpr std::array<fw::StoreKey, 6U> kConfigKeys = {
    {{.ns = "gnss",
      .key = "rate",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole,
      .min = 1,
      .max = 20,
      .help = "GNSS position output rate (Hz: 1/2/5/10/20)"},
     {.ns = "gnss",
      .key = "gsv",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole,
      .min = 0,
      .max = 1,
      .help = "GSV satellite view output (0/1)"},
     {.ns = "gnss",
      .key = "out",
      .type = fw::StoreType::kBlob,
      .maxSize = app::data::GnssOutConfig::kBlobBytes,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = 0,
      .help = "GNSS receiver output overrides (blob v2)"},
     {.ns = "gnss",
      .key = "gga_gate",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = 1,
      .help = "GGA quality gate enable (0/1)"},
     {.ns = "gnss",
      .key = "gga_min_sats",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = ::gnss::GgaGateConfig::kMaxMinSats,
      .help = "GGA quality gate minimum satellites (0-40)"},
     {.ns = "gnss",
      .key = "baud",
      .type = fw::StoreType::kU32,
      .maxSize = 4U,
      .flags = fw::store_flag::kConsole,
      .min = 9600,
      .max = 921600,
      .help = "GNSS receiver UART baud",
      .binding = {
          .obj = nullptr, .load = &GnssModule::loadUserBaud, .save = &GnssModule::saveUserBaud}}}};

// 探测缓存组 gnss.cache：上次识别到的芯片族/型号/波特率，只作下次启动探测的提示，不是用户配置。
inline constexpr std::array<fw::StoreKey, 3U> kCacheKeys = {
    {{.ns = "gnss",
      .key = "family",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = 0U,
      .min = 0,
      .max = 255,
      .help = "last detected GNSS chip family",
      .binding = {.obj = nullptr,
                  .load = &GnssModule::loadFamily,
                  .save = &GnssModule::saveFamily}},
     {.ns = "gnss",
      .key = "model",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = 0U,
      .min = 0,
      .max = 255,
      .help = "last detected GNSS model",
      .binding = {.obj = nullptr, .load = &GnssModule::loadModel, .save = &GnssModule::saveModel}},
     {.ns = "gnss",
      .key = "cache_baud",
      .type = fw::StoreType::kU32,
      .maxSize = 4U,
      .flags = 0U,
      .min = 0,
      .max = 2000000,
      .help = "last detected GNSS UART baud",
      .binding = {.obj = nullptr, .load = &GnssModule::loadBaud, .save = &GnssModule::saveBaud}}}};

inline constexpr size_t kBaseModeKeyIdx = 0U;
inline constexpr size_t kBaseTypeKeyIdx = 1U;
inline constexpr size_t kBaseSvySKeyIdx = 2U;
inline constexpr size_t kBaseSvyAccCmKeyIdx = 3U;
inline constexpr size_t kBaseSvyToSKeyIdx = 4U;
inline constexpr size_t kBaseFixLatKeyIdx = 5U;
inline constexpr size_t kBaseFixLonKeyIdx = 6U;
inline constexpr size_t kBaseFixHMmKeyIdx = 7U;
inline constexpr size_t kBaseRtcmOutKeyIdx = 8U;
inline constexpr size_t kBaseMsmKeyIdx = 9U;

// gnss.base 控制台字段，按 base_v1 的字节布局排列。
inline constexpr std::array<fw::StoreKey, 10U> kBaseKeys = {
    {{.ns = "gnss",
      .key = "mode",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole,
      .min = 0,
      .max = 2,
      .help = "GNSS work mode (0=rover, 1=base, 2=smartbase)"},
     {.ns = "gnss",
      .key = "base_type",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole,
      .min = 0,
      .max = 1,
      .help = "Base position source (0=survey, 1=fixed)"},
     {.ns = "gnss",
      .key = "svy_s",
      .type = fw::StoreType::kU16,
      .maxSize = 2U,
      .flags = fw::store_flag::kConsole,
      .min = GnssBaseConfig::kMinSvyS,
      .max = GnssBaseConfig::kMaxSvyS,
      .help = "Survey-in minimum duration (s)"},
     {.ns = "gnss",
      .key = "svy_acc_cm",
      .type = fw::StoreType::kU16,
      .maxSize = 2U,
      .flags = fw::store_flag::kConsole,
      .min = GnssBaseConfig::kMinSvyAccCm,
      .max = GnssBaseConfig::kMaxSvyAccCm,
      .help = "Survey-in accuracy threshold (cm)"},
     {.ns = "gnss",
      .key = "svy_to_s",
      .type = fw::StoreType::kU16,
      .maxSize = 2U,
      .flags = fw::store_flag::kConsole,
      .min = GnssBaseConfig::kMinSvyToS,
      .max = GnssBaseConfig::kMaxSvyToS,
      .help = "Survey-in total timeout (s)"},
     {.ns = "gnss",
      .key = "fix_lat",
      .type = fw::StoreType::kBlob,
      .maxSize = GnssBaseConfig::kFixCoordBlobBytes,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = 0,
      .help = "Fixed base latitude (int64 LE 1e-9 deg)"},
     {.ns = "gnss",
      .key = "fix_lon",
      .type = fw::StoreType::kBlob,
      .maxSize = GnssBaseConfig::kFixCoordBlobBytes,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = 0,
      .help = "Fixed base longitude (int64 LE 1e-9 deg)"},
     {.ns = "gnss",
      .key = "fix_h_mm",
      .type = fw::StoreType::kBlob,
      .maxSize = GnssBaseConfig::kFixHeightBlobBytes,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = 0,
      .help = "Fixed base ellipsoidal height (int32 LE mm)"},
     {.ns = "gnss",
      .key = "rtcm_out",
      .type = fw::StoreType::kBlob,
      .maxSize = GnssBaseConfig::kRtcmOutBlobBytes,
      .flags = fw::store_flag::kConsole | fw::store_flag::kExport,
      .min = 0,
      .max = 0,
      .help = "Base RTCM3 output rates (14B blob v1)"},
     {.ns = "gnss",
      .key = "msm",
      .type = fw::StoreType::kU8,
      .maxSize = 1U,
      .flags = fw::store_flag::kConsole,
      .min = GnssBaseConfig::kMsm4,
      .max = GnssBaseConfig::kMsm7,
      .help = "Base MSM version (4 or 7)"}}};

// 字段沿用控制台的字节编码；全部成员按字节对齐，不落盘 C++ 对象填充。
struct BaseRecord {
    uint8_t mode;
    uint8_t baseType;
    std::array<uint8_t, 2U> svyS;
    std::array<uint8_t, 2U> svyAccCm;
    std::array<uint8_t, 2U> svyToS;
    std::array<uint8_t, GnssBaseConfig::kFixCoordBlobBytes> fixLat;
    std::array<uint8_t, GnssBaseConfig::kFixCoordBlobBytes> fixLon;
    std::array<uint8_t, GnssBaseConfig::kFixHeightBlobBytes> fixHeight;
    std::array<uint8_t, GnssBaseConfig::kRtcmOutBlobBytes> rtcmOut;
    uint8_t msm;
    uint8_t rtcmOverride;
};
// 落盘布局字节数：改动即改变 NVS 记录格式。
inline constexpr size_t kBaseRecordBytes = 44U;
static_assert(sizeof(BaseRecord) == kBaseRecordBytes);

struct ConfigRecord {
    uint8_t rate;
    uint8_t gsv;
    std::array<uint8_t, data::GnssOutConfig::kBlobBytes> out;
    uint8_t ggaGate;
    uint8_t ggaMinSats;
    uint8_t outLen;
};
inline constexpr size_t kConfigRecordBytes = 111U;
static_assert(sizeof(ConfigRecord) == kConfigRecordBytes);

inline constexpr fw::StoreKey kBaseRecordKey{
    .ns = "gnss",
    .key = "base_v1",
    .type = fw::StoreType::kBlob,
    .maxSize = sizeof(BaseRecord),
    .help = "GNSS base settings",
    .binding = {.load = &GnssModule::loadBaseRecord},
};
inline constexpr fw::StoreKey kConfigRecordKey{
    .ns = "gnss",
    .key = "cfg_v1",
    .type = fw::StoreType::kBlob,
    .maxSize = sizeof(ConfigRecord),
    .help = "GNSS user settings",
    .binding = {.load = &GnssModule::loadConfigRecord},
};
inline constexpr std::array kUserConfigKeys{kConfigRecordKey, kConfigKeys.back()};
static_assert(fw::valid(kBaseRecordKey) && fw::valid(kConfigRecordKey));

/** @brief 校验完整基站记录。 @param bytes: 记录。 @retval true 合法。 @note 纯函数。 */
[[nodiscard]] bool validBaseRecord(std::span<const uint8_t> bytes) noexcept;

/** @brief 校验完整用户配置记录。 @param bytes: 记录。 @retval true 合法。 @note 纯函数。 */
[[nodiscard]] bool validConfigRecord(std::span<const uint8_t> bytes) noexcept;

static_assert(std::ranges::all_of(kConfigKeys, fw::valid), "gnss.config 键必须合法");
static_assert(std::ranges::all_of(kBaseKeys, fw::valid), "gnss.base 键必须合法");
static_assert(kConfigKeys.back().key == "baud", "早期波特率键必须是 gnss.config 末项");
static_assert(kConfigKeys[kRateKeyIndex].key == "rate" && kConfigKeys[kOutKeyIndex].key == "out" &&
              kConfigKeys[kGgaGateKeyIndex].key == "gga_gate" &&
              kConfigKeys[kGgaMinSatsKeyIndex].key == "gga_min_sats");
static_assert(fw::valid(kCacheKeys[0]) && fw::valid(kCacheKeys[1]) && fw::valid(kCacheKeys[2]),
              "gnss.cache 键必须合法");
static_assert(fw::uniqueKeys(kConfigKeys) && fw::uniqueKeys(kCacheKeys) &&
                  fw::uniqueKeys(kBaseKeys),
              "gnss 键表不得有重复的 ns/key");

} // namespace app::gnss_store
