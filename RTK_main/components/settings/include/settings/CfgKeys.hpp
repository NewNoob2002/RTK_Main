// ADR-0030：冻结 KeySpec 的伴随元数据和追加编号。
#pragma once
#include "settings/NtripKeys.hpp"
#include "fw/Command.hpp"

namespace settings {
enum class CfgGroup : uint8_t { kNone, kNtrip, kGnss, kReport, kNetLost, kSpk, kBearer };
enum class MqttMode : uint8_t { kNone, kRw, kStaged, kRo };
struct CfgMeta {
    CfgGroup group{};
    MqttMode mqtt{};
};

inline constexpr unsigned kNtripRev2Raw = 44U;
static_assert(static_cast<unsigned>(kNtripRev2) == kNtripRev2Raw);
inline constexpr auto kNetLostEnable = static_cast<KeyId>(45U);
inline constexpr auto kNetLostThreshold = static_cast<KeyId>(46U);
inline constexpr auto kNetLostBeep = static_cast<KeyId>(47U);
inline constexpr auto kNetLostMask = static_cast<KeyId>(48U);
inline constexpr auto kSpkVolume = static_cast<KeyId>(49U);
inline constexpr auto kSpkMute = static_cast<KeyId>(50U);
inline constexpr auto kSpkDelay = static_cast<KeyId>(51U);
inline constexpr auto kSpkLostVolume = static_cast<KeyId>(52U);
inline constexpr auto kSpkLostTone = static_cast<KeyId>(53U);
inline constexpr auto kSpkLed = static_cast<KeyId>(54U);
inline constexpr auto kSpkVibrate = static_cast<KeyId>(55U);
inline constexpr auto kFactoryPn = static_cast<KeyId>(56U);
inline constexpr auto kFactoryHwRev = static_cast<KeyId>(57U);
inline constexpr size_t kHwRevMax = 12U; // 硬件版本最大字符数（ADR-0032 §2）
inline constexpr size_t kPnDigits = 13U; // 产品编码位数（ADR-0032 §2）
// 单次 cfg.set 同组全部可写键以最大长度编码时的总值字节预算（由 Registry.cpp 编译期静态断言校验）。
inline constexpr size_t kMaxCfgValueBytes = 352U;

/** @brief 查询 ADR-0030 白名单。 @param id: 注册编号。 @retval 未登记默认拒绝。 @note 纯函数。 */
[[nodiscard]] constexpr CfgMeta cfgMeta(KeyId id) noexcept
{
    if (id == KeyId::kGnssRate || id == KeyId::kGnssGgaGateMinSats) {
        return {CfgGroup::kGnss, MqttMode::kRw};
    }
    if ((id >= KeyId::kNtripEnable && id <= KeyId::kRtcmSource) || id == kNtripTls ||
        id == kNtripRev2) {
        return {CfgGroup::kNtrip, MqttMode::kRw};
    }
    if (id == KeyId::kMqttInterval) {
        return {CfgGroup::kReport, MqttMode::kRw};
    }
    if ((id >= KeyId::kNetApn && id <= KeyId::kNetPass) || id == KeyId::kNetAuth ||
        (id >= KeyId::kMqttHost && id <= KeyId::kMqttPass) || id == kMqttClientId ||
        id == kMqttUser) {
        return {CfgGroup::kBearer, MqttMode::kStaged};
    }
    if (id >= kNetLostEnable && id <= kNetLostMask) {
        return {CfgGroup::kNetLost, MqttMode::kRw};
    }
    if (id >= kSpkVolume && id <= kSpkVibrate) {
        return {CfgGroup::kSpk, MqttMode::kRw};
    }
    constexpr auto kCutoff = static_cast<KeyId>(static_cast<unsigned>(KeyId::kCount) + 1U);
    if ((id >= KeyId::kGnssOutGga && id <= KeyId::kGnssConstGal) || id == KeyId::kGnssPpp ||
        id == KeyId::kGnssSatTrack || id == kCutoff || id == KeyId::kNetEnable ||
        id == KeyId::kMqttEnable) {
        return {CfgGroup::kNone, MqttMode::kRo};
    }
    return {};
}

/** @brief 判断是否依赖蜂窝模块。 @param id: 注册编号。 @retval 是否属于原网络键区间。 */
[[nodiscard]] constexpr bool cellularKey(KeyId id) noexcept
{
    return id >= KeyId::kNetEnable && id <= kNtripRev2;
}

// 告警补丁只携带本次设置的字段，执行器按最新快照合并。末字节留给后端标记调用方。
inline constexpr uint8_t kSetNetLost = 15U;
inline constexpr uint8_t kSetSpeaker = 16U;
inline constexpr uint8_t kSetPn = 18U;
inline constexpr uint8_t kSetHwRev = 19U;
inline constexpr size_t kSpeakerFields =
    static_cast<size_t>(kSpkVibrate) - static_cast<size_t>(kSpkVolume) + 1U;
struct AlarmPatch {
    std::array<uint16_t, kSpeakerFields> values{};
    uint16_t mask{};
};
static_assert(sizeof(AlarmPatch) < fw::kCommandArgBytes);

/** @brief 取后端随命令传递的配置来源。 @param cmd: 设置命令。 @retval 来源身份。 */
[[nodiscard]] constexpr Caller cfgCaller(const fw::Command &cmd) noexcept
{
    return static_cast<Caller>(cmd.args.back());
}
} // namespace settings
