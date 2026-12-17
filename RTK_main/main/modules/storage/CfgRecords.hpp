// ADR-0029 用户配置记录的字节布局，供正常读写和启动迁移共用。
#pragma once

#include "DevProtoAlarmV2.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

#include "NvsStore.h"
#include "NvsStoreLayout.h"
#include "PhoneCompatService.hpp"
#include "cellular/NtripTypes.hpp"
#include "fw/StoreKey.hpp"
#include "def/NetLostConfig.hpp"
#include "def/PairPolicy.hpp"

namespace app::store {

inline constexpr uint16_t kCfgLayoutCurrent = NVS_STORE_LAYOUT_CURRENT;
inline constexpr uint16_t kCfgLayoutMin = NVS_STORE_LAYOUT_MIN;
inline constexpr size_t kCfgRecordHeaderBytes = 4U;
inline constexpr size_t kCfgRecordMaxBytes = 1024U;

inline constexpr size_t kMqttLegacyBytes = 166U;
inline constexpr size_t kMqttRecordBytes = 262U;
inline constexpr fw::StoreKey kMqttRecordKey{.ns = NVS_STORE_MQTT_NAMESPACE,
                                             .key = "cfg",
                                             .type = fw::StoreType::kBlob,
                                             .maxSize = kMqttRecordBytes,
                                             .help = "MQTT settings"};
inline constexpr size_t kNetApnRecordBytes = 99U;
inline constexpr fw::StoreKey kNetCandidateKey{.ns = NVS_STORE_NET_NAMESPACE,
                                               .key = "cfg_new",
                                               .type = fw::StoreType::kBlob,
                                               .maxSize = kNetApnRecordBytes,
                                               .help = "4G staged settings"};
inline constexpr fw::StoreKey kMqttCandidateKey{.ns = NVS_STORE_MQTT_NAMESPACE,
                                                .key = "cfg_new",
                                                .type = fw::StoreType::kBlob,
                                                .maxSize = kMqttRecordBytes,
                                                .help = "MQTT staged settings"};
/** 承载组正式双写提交标记：写正式记录前落盘，全部完成后擦除；上电见此标记则从候选前滚。 */
struct BearerCommitMarker {
    static constexpr uint8_t kVersionV1 = 1U;
    static constexpr uint8_t kVersion = 2U;
    static constexpr size_t kV1Bytes = 8U;
    static constexpr size_t kBytes = 12U;
    static constexpr uint8_t kNetFlag = 1U;
    static constexpr uint8_t kMqttFlag = 2U;
    static constexpr uint8_t kKnownFlags = kNetFlag | kMqttFlag;
    uint8_t ver = kVersion;
    uint8_t flags = 0U;
    uint8_t rsv0 = 0U;
    uint8_t rsv1 = 0U;
    uint32_t generation = 0U;
    // 本次提交完成后应达到的 cfg_rev，用于掉电在 saveCfgRev 之后前滚时避免重复递增。
    uint32_t targetRev = 0U;

    /** @brief 校验标记公共头与代次。 @retval true 有效。 @note 纯函数。 */
    [[nodiscard]] constexpr bool validHeader() const noexcept
    {
        return rsv0 == 0U && rsv1 == 0U && flags != 0U &&
               (static_cast<unsigned>(flags) & ~static_cast<unsigned>(kKnownFlags)) == 0U &&
               generation != 0U;
    }

    /** @brief 校验当前版本（v2）提交标记。 @retval true 有效。 @note 纯函数。 */
    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return ver == kVersion && validHeader();
    }

    /** @brief 校验旧版 8 B（v1）提交标记。 @retval true 有效。 @note 纯函数。 */
    [[nodiscard]] constexpr bool validV1() const noexcept
    {
        return ver == kVersionV1 && validHeader();
    }
};
static_assert(sizeof(BearerCommitMarker) == BearerCommitMarker::kBytes);
inline constexpr fw::StoreKey kBearerCommitKey{.ns = NVS_STORE_MQTT_NAMESPACE,
                                               .key = "cfg_cmt",
                                               .type = fw::StoreType::kBlob,
                                               .maxSize = sizeof(BearerCommitMarker),
                                               .help = "Bearer commit marker"};
static_assert(fw::valid(kNetCandidateKey) && fw::valid(kMqttCandidateKey) &&
              fw::valid(kBearerCommitKey));

// §3 仅登记归属；没有相应的 NVS 读写或预置值。
namespace reserved {
inline constexpr std::array kGnss{NVS_STORE_GNSS_NAMESPACE,
                                  "ant_ext",
                                  "rover",
                                  "ppp_cfg",
                                  "base_ext",
                                  "corr_pri",
                                  "msg_ext",
                                  "pulse"};
inline constexpr std::array kMarks{
    NVS_STORE_MARKS_NAMESPACE, "m0", "m1", "m2", "m3", "m4", "m5", "m6", "m7"};
inline constexpr std::array kImu{NVS_STORE_IMU_NAMESPACE, "cfg", "cal"};
inline constexpr std::array kAlarm{NVS_STORE_ALARM_NAMESPACE, "beep"};
inline constexpr std::array kLink{NVS_STORE_LINK_NAMESPACE, "bt_name", "bt_mode", "serial"};
inline constexpr std::array kNtrip{NVS_STORE_NTRIP_NAMESPACE, "prof1", "prof2", "srv0", "srv1"};
inline constexpr std::array kPp{NVS_STORE_PP_NAMESPACE, "cfg", "ztp", "keys", "cert", "pkey"};
inline constexpr std::array kMqtt{NVS_STORE_MQTT_NAMESPACE, "remote"};
inline constexpr std::array kNet{
    NVS_STORE_NET_NAMESPACE, "cell", "pri", "tcp_cli", "tcp_srv", "udp_srv", "mdns", "ntp", "eth"};
inline constexpr std::array kWifi{NVS_STORE_WIFI_NAMESPACE, "sta", "ap"};
inline constexpr std::array kRadio{NVS_STORE_RADIO_NAMESPACE, "cfg", "espnow"};
inline constexpr std::array kLog{NVS_STORE_LOG_NAMESPACE, "cfg"};
inline constexpr std::array kBoot{NVS_STORE_BOOT_NAMESPACE, "last_st", "pass", "gnss_dirty",
                                  "rst_cnt"};
inline constexpr std::array kUi{NVS_STORE_UI_NAMESPACE, "oled", "led", "btn"};
inline constexpr std::array kPower{NVS_STORE_POWER_NAMESPACE, "auto_off", "chg"};
inline constexpr std::array kOta{NVS_STORE_OTA_NAMESPACE, "srv", "req"};
inline constexpr std::array kProf{
    NVS_STORE_PROF_NAMESPACE, "meta", "p0", "p1", "p2", "p3", "p4", "p5", "p6", "p7"};
inline constexpr std::array kSys{NVS_STORE_SYS_NAMESPACE, "tz", "unit", "reboot"};
inline constexpr std::array kAuth{NVS_STORE_AUTH_NAMESPACE, "nav_act"};
} // namespace reserved

struct PairPolicyRecord {
    static constexpr uint8_t kBytes = 6U;
    uint8_t ver = 1U;
    uint8_t rsv = 0U;
    uint8_t lenLo = kBytes;
    uint8_t lenHi = 0U;
    uint8_t phone0x44Confirm{};
    uint8_t factoryBypass{};

    /** @brief 编码配对策略。 @param cfg: 当前策略。 @retval 小端记录。 @note 纯函数。 */
    [[nodiscard]] static constexpr PairPolicyRecord encode(PairPolicy cfg) noexcept
    {
        return {.phone0x44Confirm = cfg.phone0x44Confirm, .factoryBypass = cfg.factoryBypass};
    }

    /** @brief 校验配对策略。 @retval 非法记录整体回退默认值。 @note 纯函数。 */
    [[nodiscard]] constexpr PairPolicy decode() const noexcept
    {
        return ver == 1U && rsv == 0U && lenLo == kBytes && lenHi == 0U && phone0x44Confirm <= 1U &&
                       factoryBypass <= 1U
                   ? PairPolicy{phone0x44Confirm != 0U, factoryBypass != 0U}
                   : PairPolicy{};
    }
};
static_assert(sizeof(PairPolicyRecord) == PairPolicyRecord::kBytes);
inline constexpr fw::StoreKey kPairPolicyKey{.ns = NVS_STORE_LINK_NAMESPACE,
                                             .key = "pair_pol",
                                             .type = fw::StoreType::kBlob,
                                             .maxSize = sizeof(PairPolicyRecord),
                                             .help = "Bluetooth pairing policy"};

struct NetLostRecord {
    static constexpr uint8_t kBytes = 9U;
    uint8_t ver = 1U;
    uint8_t rsv = 0U;
    uint8_t lenLo = kBytes;
    uint8_t lenHi = 0U;
    uint8_t enable{};
    uint8_t thresholdLo{};
    uint8_t thresholdHi{};
    uint8_t beep{};
    uint8_t mask{};

    /** @brief 编码断网告警记录。 @param cfg: 已校验的配置。 @retval 小端记录。 @note 纯函数。 */
    [[nodiscard]] static constexpr NetLostRecord encode(NetLostConfig cfg) noexcept
    {
        return {.enable = cfg.enable,
                .thresholdLo = static_cast<uint8_t>(cfg.thresholdS & UINT8_MAX), // 低八位。
                .thresholdHi = static_cast<uint8_t>(cfg.thresholdS >> 8U),       // u16 高八位。
                .beep = cfg.beep,
                .mask = cfg.monitorMask};
    }

    /** @brief 校验记录并还原配置。 @retval 非法记录返回默认配置。 @note 纯函数。 */
    [[nodiscard]] constexpr NetLostConfig decode() const noexcept
    {
        // 两个 u8 拼成 u16，范围 0..65535。
        const auto seconds = static_cast<uint16_t>(thresholdLo | (unsigned{thresholdHi} << 8U));
        const NetLostConfig cfg{enable != 0U, seconds, beep != 0U, mask};
        return ver == 1U && rsv == 0U && lenLo == kBytes && lenHi == 0U && enable <= 1U &&
                       beep <= 1U && cfg.valid()
                   ? cfg
                   : NetLostConfig{};
    }
};
static_assert(sizeof(NetLostRecord) == NetLostRecord::kBytes);
inline constexpr fw::StoreKey kNetLostKey{.ns = NVS_STORE_ALARM_NAMESPACE,
                                          .key = "net_lost",
                                          .type = fw::StoreType::kBlob,
                                          .maxSize = sizeof(NetLostRecord),
                                          .help = "Network loss alarm"};

// 固定使用线路字节，避免结构体填充进入 NVS。
struct SpeakerRecord {
    static constexpr uint8_t kBytes = kCfgRecordHeaderBytes + SPK_PARAMS_LEN;
    uint8_t ver{1U};
    uint8_t reserved{};
    uint8_t lenLo{kBytes};
    uint8_t lenHi{};
    std::array<uint8_t, SPK_PARAMS_LEN> payload{};
};
static_assert(sizeof(SpeakerRecord) == SpeakerRecord::kBytes);
inline constexpr fw::StoreKey kSpeakerKey{.ns = NVS_STORE_ALARM_NAMESPACE,
                                          .key = "spk",
                                          .type = fw::StoreType::kBlob,
                                          .maxSize = sizeof(SpeakerRecord),
                                          .help = "Speaker settings"};

struct HttpRecord {
    static constexpr uint8_t kVersion = 1U;
    static constexpr uint16_t kBytes = 50U;
    uint8_t ver = kVersion;
    uint8_t rsv = 0U;
    // u16 总长小端存储，拆成低高字节避免结构体填充。
    uint8_t lenLo = static_cast<uint8_t>(kBytes & UINT8_MAX);
    uint8_t lenHi = static_cast<uint8_t>(kBytes >> 8U); // 高字节范围为 0..255，窄化无损。
    core::PhoneJsonServerConfig base{};
    core::PhoneJsonServerExt ext{core::kPhoneJsonServerExtVersion};
};
static_assert(sizeof(HttpRecord) == HttpRecord::kBytes && HttpRecord::kBytes <= kCfgRecordMaxBytes);

inline constexpr fw::StoreKey kHttpRecordKey{.ns = NVS_STORE_HTTP_NAMESPACE,
                                             .key = "srv",
                                             .type = fw::StoreType::kBlob,
                                             .maxSize = sizeof(HttpRecord),
                                             .help = "JSON server settings"};

template <size_t Width> struct NtripFieldsOf {
    std::array<char, cellular::kNtripHostBytes> host{};
    std::array<char, cellular::kNtripNameBytes> mount{};
    std::array<char, Width> user{};
    std::array<char, Width> pass{};
    // u16 默认端口拆成两个字节，掩码与右移后均不超过 255。
    uint8_t portLo = static_cast<uint8_t>(cellular::kNtripDefaultPort & UINT8_MAX);
    uint8_t portHi = static_cast<uint8_t>(cellular::kNtripDefaultPort >> 8U); // 高字节 0..255。
    uint8_t enable = 0U;
    uint8_t interval = cellular::kNtripDefaultGgaSeconds;
    uint8_t source = 0U;
};
using NtripFields = NtripFieldsOf<cellular::kNtripPhoneFieldBytes + 1U>;
using NtripFieldsV3 = NtripFieldsOf<cellular::kNtripCredBytes>;
inline constexpr size_t kNtripV1Bytes = 135U;
static_assert(sizeof(NtripFields) == kNtripV1Bytes);

struct NtripRecordV2 {
    static constexpr uint8_t kVersion = 2U;
    static constexpr uint16_t kBytes = 140U;
    uint8_t ver = kVersion;
    uint8_t rsv = 0U;
    // u16 总长小端存储，拆成低高字节避免结构体填充。
    uint8_t lenLo = static_cast<uint8_t>(kBytes & UINT8_MAX);
    uint8_t lenHi = static_cast<uint8_t>(kBytes >> 8U); // 高字节范围为 0..255，窄化无损。
    NtripFields fields{};
    uint8_t tls = 0U;
};
static_assert(sizeof(NtripRecordV2) == NtripRecordV2::kBytes);
struct NtripRecord {
    static constexpr uint8_t kVersion = 3U;
    static constexpr uint16_t kBytes = 236U;
    uint8_t ver = kVersion;
    uint8_t rsv = 0U;
    uint8_t lenLo = kBytes;
    uint8_t lenHi = 0U;
    NtripFieldsV3 fields{};
    uint8_t tls = 0U;
    uint8_t rev2 = 0U;
    // 0x12 v1 追加。235 B 旧 v3 记录缺此尾字节，decodeRecord 补默认 1（保持严格校验）。
    uint8_t caCustom = 1U;
};
static_assert(sizeof(NtripRecord) == NtripRecord::kBytes &&
              NtripRecord::kBytes <= kCfgRecordMaxBytes);

inline constexpr fw::StoreKey kNtripRecordKey{.ns = NVS_STORE_NTRIP_NAMESPACE,
                                              .key = "cfg",
                                              .type = fw::StoreType::kBlob,
                                              .maxSize = sizeof(NtripRecord),
                                              .help = "NTRIP settings"};

/** @brief 校验 HTTP 扩展字段。 @param ext: 保存的扩展。 @return 版本与开关有效。 */
[[nodiscard]] inline bool validHttpExt(const core::PhoneJsonServerExt &ext) noexcept
{
    return ext[0U] == core::kPhoneJsonServerExtVersion && ext[1U] <= 1U &&
           ext[2U] <= core::kPhoneJsonServerCaCustom;
}

/** @brief 校验 NTRIP 原有字段。 @param record: 待校验字段。 @return 字段范围与结尾有效。 */
template <size_t Width>
[[nodiscard]] inline bool validNtripFields(const NtripFieldsOf<Width> &record) noexcept
{
    return record.enable <= 1U && record.interval <= cellular::kNtripMaxGgaSeconds &&
           // RtcmSourceMode 底层类型为 uint8_t，枚举值范围 0..2，转换无损。
           record.source <= static_cast<uint8_t>(cellular::RtcmSourceMode::kNtrip) &&
           (record.portLo != 0U || record.portHi != 0U) && record.host.back() == '\0' &&
           record.mount.back() == '\0' && record.user.back() == '\0' && record.pass.back() == '\0';
}

/** @brief 校验 HTTP 记录的扩展字段。 @param record: 待校验记录。 @return 合法。 */
[[nodiscard]] inline bool validRecord(const HttpRecord &record) noexcept
{
    return validHttpExt(record.ext);
}

/** @brief 校验 NTRIP 记录的原有字段与 TLS 开关。 @param record: 待校验记录。 @return 合法。 */
[[nodiscard]] inline bool validRecord(const NtripRecordV2 &record) noexcept
{
    return validNtripFields(record.fields) && record.tls <= 1U;
}

/** @brief 校验 v3 配置及开关。 @param record: 保存的记录。 @return 字段有效。 */
[[nodiscard]] inline bool validRecord(const NtripRecord &record) noexcept
{
    return validNtripFields(record.fields) && record.tls <= 1U && record.rev2 <= 1U &&
           record.caCustom <= 1U;
}

/** @brief 将旧布局的凭证零扩展到 64 字节。 @param old: 已校验字段。 @return v3 字段。 */
[[nodiscard]] inline NtripFieldsV3 expandNtrip(const NtripFields &old) noexcept
{
    NtripFieldsV3 fields{.host = old.host,
                         .mount = old.mount,
                         .portLo = old.portLo,
                         .portHi = old.portHi,
                         .enable = old.enable,
                         .interval = old.interval,
                         .source = old.source};
    std::ranges::copy(old.user, fields.user.begin());
    std::ranges::copy(old.pass, fields.pass.begin());
    return fields;
}

/** @brief 读取定长或较短的同版记录，缺失的尾部沿用默认值。
 * @param bytes: NVS 实际字节。 @param[out] record: 成功时的解析结果。
 * @return 记录头（4 字节：ver/rsv/u16 len LE）、实际长度和已有字段均有效。 */
template <typename Record>
[[nodiscard]] bool decodeRecord(std::span<const uint8_t> bytes, Record &record) noexcept
{
    if (bytes.size() < kCfgRecordHeaderBytes || bytes.size() > sizeof(Record) ||
        bytes[0U] != Record::kVersion || bytes[1U] != 0U) {
        return false;
    }
    // 两个互不重叠的字节按小端拼接，范围为 0..65535，转换无损。
    const auto declared = static_cast<uint16_t>(static_cast<uint32_t>(bytes[2U]) |
                                                (static_cast<uint32_t>(bytes[3U]) << 8U));
    if (declared != bytes.size()) {
        return false;
    }
    auto full = std::bit_cast<std::array<uint8_t, sizeof(Record)>>(Record{});
    std::ranges::copy(bytes.subspan(kCfgRecordHeaderBytes),
                      std::span{full}.subspan(kCfgRecordHeaderBytes).begin());
    const auto decoded = std::bit_cast<Record>(full);
    if (!validRecord(decoded)) {
        return false;
    }
    record = decoded;
    return true;
}

/** @brief 兼容旧记录，下一次保存统一写 v3。
 * @param bytes: NVS 数据。 @param[out] record: 规范化记录。 @return 解码成功。 */
[[nodiscard]] inline bool decodeRecord(std::span<const uint8_t> bytes, NtripRecord &record) noexcept
{
    if (!bytes.empty() && bytes.front() == NtripRecordV2::kVersion) {
        NtripRecordV2 old{};
        if (!decodeRecord(bytes, old)) {
            return false;
        }
        record = {.fields = expandNtrip(old.fields), .tls = old.tls};
        return true;
    }
    return decodeRecord<NtripRecord>(bytes, record);
}

} // namespace app::store
