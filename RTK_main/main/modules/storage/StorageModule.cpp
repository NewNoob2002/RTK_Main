// 存储模块实现：启动加载 SN/白名单与目录中的键表、白名单变化去抖写回、SN 保存命令（只在 kLink 任务或启动前调用）。
// 通用键表的 NVS 读写在 StoreKeys.cpp。
#include "modules/storage/StorageModule.hpp"
#include "def/SpeakerStatus.hpp"
#include "app/PowerRequests.hpp"
#include "AppContext.hpp"
#include <algorithm>
#include <bit>
#include <array>
#include <charconv>
#include <cinttypes>
#include <cstring>
#include <string_view>
#include "board/BoardProfile.hpp"
#include "def/GnssSubDef.hpp"
#include "def/StorageDef.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "modules/net/NetStore.hpp"
#include "modules/net/StagedApply.hpp"
#include "modules/storage/CfgRecords.hpp"
#include "modules/storage/StoreCatalog.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "modules/storage/StorePins.hpp"
#include "rtos/EspStatus.hpp"
#include "sdkconfig.h"
#include "settings/Registry.hpp"

extern "C" {
#include "nvs.h"
}

namespace app {
namespace {
#if RTK_CELLULAR_ENABLED
constinit portMUX_TYPE s_cfg_work_mux = portMUX_INITIALIZER_UNLOCKED;
constinit std::array<settings::FieldWrite, mqtt::kMaxCfgItems> s_cfg_fields{};

/** @brief 承载组暂存/结算的大对象草稿区。 @note 仅 kLink 顺序使用、不可重入；放静态区是因为 G6-5 HIL 实测 stageBearer 帧 1184 B 叠加 NVS 写导致 kLink 3584 B 栈溢出。 */
struct BearerScratch {
    ApnConfig oldApn{};
    ApnConfig apn{};
    mqtt::Config oldMqtt{};
    mqtt::Config mqtt{};
    mqtt::BearerCandidate candidate{};
};
constinit BearerScratch s_bearer{};

/** @brief NTRIP 组写的大对象草稿区。 @note 仅 kLink 顺序使用、不可重入；放静态区以消除 setNtripGroupCmd 在蓝牙 kLink 栈上的大栈帧。 */
struct NtripScratch {
    NtripPatch patch{};
    cellular::NtripConfig previous{};
    cellular::NtripConfig cfg{};
    store::NtripRecord record{};
    std::array<uint8_t, sizeof(store::NtripRecord)> raw{};
};
constinit NtripScratch s_ntrip{};

/** @brief 把候选中的承载字段覆盖到正式 MQTT 配置副本。 @param from: 候选配置。 @param[in,out] to: 正式配置副本，其余字段保持。 @note 纯函数。 */
void copyBearerFields(const mqtt::Config &from, mqtt::Config &to) noexcept
{
    to.host = from.host;
    to.port = from.port;
    to.tls = from.tls;
    to.pass = from.pass;
    to.clientId = from.clientId;
    to.user = from.user;
}

/** @brief 把设置服务提交错误映射为 cfg 协议码。 @param error: 设置服务错误码。 @retval 协议结果码。 */
uint8_t cfgCodeFromError(settings::Error error) noexcept
{
    switch (error) {
    case settings::Error::kOk:
        return mqtt::kCfgCodeOk;
    case settings::Error::kBusy:
    case settings::Error::kTimeout:
        return mqtt::kCfgCodeBusy;
    case settings::Error::kBadValue:
        return mqtt::kCfgCodeRange;
    case settings::Error::kLocked:
        return mqtt::kCfgCodeUnauthorized;
    case settings::Error::kUnsupported:
    case settings::Error::kUnknownKey:
        return mqtt::kCfgCodeUnsupported;
    case settings::Error::kFailed:
    default:
        return mqtt::kCfgCodeStorage;
    }
}

constexpr int32_t kCfgBadRequestDetail = 2;

/** @brief 校验 cfg.set 切换 TLS 时是否同单携带 host 与 port。 @param request: 交接请求。 @param tlsId: TLS 键。 @param hostId: host 键。 @param portId: port 键。 @param currentTls: 当前正式 TLS 状态。 @retval 约束满足。 @note 纯函数。 */
bool cfgTlsSwitchValid(const mqtt::CfgRequest &request, settings::KeyId tlsId,
                       settings::KeyId hostId, settings::KeyId portId, bool currentTls) noexcept
{
    bool hasTls = false;
    bool hasHost = false;
    bool hasPort = false;
    uint16_t tlsOffset = 0U;
    for (size_t i = 0U; i < request.count; ++i) {
        const auto id = request.items[i].id;
        if (id == tlsId) {
            hasTls = true;
            tlsOffset = request.items[i].offset;
        } else if (id == hostId) {
            hasHost = true;
        } else if (id == portId) {
            hasPort = true;
        }
    }
    if (!hasTls || tlsOffset >= request.values.size()) {
        return true;
    }
    const bool nextTls = request.values[tlsOffset] == '1';
    return nextTls == currentTls || (hasHost && hasPort);
}

/** @brief 写入承载组双写提交标记（含目标 cfg_rev，供掉电前滚防重增）。 @param candidate: 候选元信息。 @param targetRev: 提交完成后目标 cfg_rev。 @retval 写入成功。 @note 仅 kLink，可阻塞。 */
bool writeBearerCommitMarker(const mqtt::BearerCandidate &candidate, uint32_t targetRev) noexcept
{
    const unsigned bits = (candidate.netChanged ? store::BearerCommitMarker::kNetFlag : 0U) |
                          (candidate.mqttChanged ? store::BearerCommitMarker::kMqttFlag : 0U);
    // kNetFlag/kMqttFlag 仅占低 2 位，窄化安全。
    const auto flags = static_cast<uint8_t>(bits);
    const store::BearerCommitMarker marker{
        .flags = flags, .generation = candidate.generation, .targetRev = targetRev};
    const auto raw = std::bit_cast<std::array<uint8_t, sizeof(marker)>>(marker);
    return store::writeBlob(store::kBearerCommitKey, raw) == ESP_OK;
}

/**
 * @brief 读取承载组双写提交标记，兼容旧版 8 B（v1）记录，并区分缺键与读错。
 * @param[out] out: 有效标记。
 * @param[out] hasTargetRev: true 表示 v2 含 targetRev。
 * @param[out] ioError: true 表示读取发生瞬态存储错误（不得误清标记或候选）。
 * @retval true 存在且有效。
 * @note 启动期，可阻塞。
 */
bool readBearerCommitMarker(store::BearerCommitMarker &out, bool &hasTargetRev,
                            bool &ioError) noexcept
{
    hasTargetRev = false;
    ioError = false;
    std::array<uint8_t, sizeof(store::BearerCommitMarker)> raw{};
    size_t len = 0U;
    const auto status = store::readBlob(store::kBearerCommitKey, raw, len);
    if (status != ESP_OK) {
        ioError = status != ESP_ERR_NVS_NOT_FOUND && status != ESP_ERR_NVS_INVALID_LENGTH &&
                  status != ESP_ERR_NVS_TYPE_MISMATCH;
        return false;
    }
    const auto marker = std::bit_cast<store::BearerCommitMarker>(raw);
    if (len == sizeof(store::BearerCommitMarker)) {
        if (!marker.valid()) {
            return false;
        }
        out = marker;
        hasTargetRev = true;
        return true;
    }
    if (len == store::BearerCommitMarker::kV1Bytes && marker.validV1()) {
        out = marker;
        return true;
    }
    return false;
}

/** @brief 把设置服务轮询结果映射为 cfg 协议码。 @param state: 轮询状态。 @param result: 命令结果。 @retval 协议结果码。 */
uint8_t cfgCodeFromResult(settings::PollState state, const fw::CommandResult &result) noexcept
{
    if (state != settings::PollState::kDone) {
        return mqtt::kCfgCodeStorage;
    }
    switch (result.status) {
    case fw::Result::kOk:
        return mqtt::kCfgCodeOk;
    case fw::Result::kBusy:
        return mqtt::kCfgCodeBusy;
    case fw::Result::kInvalidArg:
        return result.detail == kCfgBadRequestDetail ? mqtt::kCfgCodeBadRequest
                                                     : mqtt::kCfgCodeRange;
    case fw::Result::kNotSupported:
        return mqtt::kCfgCodeUnsupported;
    case fw::Result::kIoError:
        return result.detail == kGnssApplyFailDetail ? mqtt::kCfgCodeApplyFail
                                                     : mqtt::kCfgCodeStorage;
    case fw::Result::kInvalidState:
        return result.detail == kCfgConflictDetail ? mqtt::kCfgCodeConflict : mqtt::kCfgCodeStorage;
    case fw::Result::kTimeout:
    case fw::Result::kNoSpace:
    case fw::Result::kNotFound:
    default:
        return mqtt::kCfgCodeStorage;
    }
}

/** @brief 把交接作业的键值复制为设置服务字段视图。 @param work: 交接作业。 @retval 字段数。 */
size_t stageCfgFields(const mqtt::CfgWork &work) noexcept
{
    const std::span values{work.request.values};
    for (size_t i = 0U; i < work.request.count; ++i) {
        const auto &item = work.request.items[i];
        const auto slice = values.subspan(item.offset, item.len);
        s_cfg_fields[i] = {.id = item.id, .value = std::string_view{slice.data(), slice.size()}};
    }
    return work.request.count;
}

/** @brief 将已校验文本写入定长 NUL 结尾字段。 @param field: 目标字段。 @param text: 文本。 @note 纯函数。 */
template <size_t N>
void assignBearerText(std::array<char, N> &field, std::string_view text) noexcept
{
    field.fill('\0');
    std::copy(text.begin(), text.end(), field.begin());
}

/** @brief 把与 SN 相同的身份归一化为空（固件回落 SN）。 @param field: 身份字段。 @param sn: 设备 SN。 @note 纯函数。 */
template <size_t N>
void normalizeBearerIdentity(std::array<char, N> &field, std::string_view sn) noexcept
{
    if (std::string_view{field.data()} == sn) {
        field.fill('\0');
    }
}

/** @brief 比较承载组 APN 字段。 @param left: 候选。 @param right: 正式记录。 @retval 完全相同。 @note 纯函数。 */
bool apnBearerEqual(const ApnConfig &left, const ApnConfig &right) noexcept
{
    return left.apn == right.apn && left.user == right.user && left.pass == right.pass &&
           left.auth == right.auth && left.configured == right.configured;
}

/** @brief 比较承载组 MQTT 字段（不含 interval/enable/caCustom）。 @param left: 候选。 @param right: 正式记录。 @retval 完全相同。 @note 纯函数。 */
bool mqttBearerEqual(const mqtt::Config &left, const mqtt::Config &right) noexcept
{
    return left.host == right.host && left.port == right.port && left.tls == right.tls &&
           left.pass == right.pass && left.clientId == right.clientId && left.user == right.user;
}

/** @brief 把单条 bearer 键写入对应 APN/MQTT 候选副本。 @param id: 注册键。 @param text: 原值文本。 @param canonical: 规范值。 @param sn: 设备 SN。 @param[in,out] apn: APN 候选。 @param[in,out] mqtt: MQTT 候选。 @param[in,out] hasNet: 含 net.*。 @param[in,out] hasMqtt: 含 mqtt.*。 @retval 字段已受理。 */
bool applyBearerItem(settings::KeyId id, std::string_view text,
                     const settings::CanonicalValue &canonical, std::string_view sn, ApnConfig &apn,
                     mqtt::Config &mqtt, bool &hasNet, bool &hasMqtt) noexcept
{
    if (id == settings::KeyId::kNetApn) {
        hasNet = true;
        assignBearerText(apn.apn, text);
        return true;
    }
    if (id == settings::KeyId::kNetUser) {
        hasNet = true;
        assignBearerText(apn.user, text);
        return true;
    }
    if (id == settings::KeyId::kNetPass) {
        hasNet = true;
        assignBearerText(apn.pass, text);
        return true;
    }
    if (id == settings::KeyId::kNetAuth) {
        hasNet = true;
        // 取值域已限制 0..3，窄化安全。
        apn.auth = static_cast<uint8_t>(canonical.number);
        return true;
    }
    if (id == settings::KeyId::kMqttHost) {
        hasMqtt = true;
        assignBearerText(mqtt.host, text);
        return true;
    }
    if (id == settings::KeyId::kMqttPort) {
        hasMqtt = true;
        // 取值域已限制 1..65535，窄化安全。
        mqtt.port = static_cast<uint16_t>(canonical.number);
        return true;
    }
    if (id == settings::kMqttUser) {
        hasMqtt = true;
        assignBearerText(mqtt.user, text);
        normalizeBearerIdentity(mqtt.user, sn);
        return true;
    }
    if (id == settings::KeyId::kMqttPass) {
        hasMqtt = true;
        assignBearerText(mqtt.pass, text);
        return true;
    }
    if (id == settings::kMqttClientId) {
        hasMqtt = true;
        assignBearerText(mqtt.clientId, text);
        normalizeBearerIdentity(mqtt.clientId, sn);
        return true;
    }
    if (id == settings::KeyId::kMqttTls) {
        hasMqtt = true;
        mqtt.tls = canonical.number != 0;
        return true;
    }
    return false;
}

// 不内联：CanonicalValue 等局部量须在后续 NVS 写之前出栈，降低 kLink 峰值栈。
/** @brief 把协议 cfg.set 的 bearer 字段合并到正式快照副本。 @param service: 设置服务。 @param request: 候选字段。 @param sn: 设备 SN。 @param[in,out] apn: APN 候选。 @param[in,out] mqtt: MQTT 候选。 @param[out] hasNet: 含 net.*。 @param[out] hasMqtt: 含 mqtt.*。 @retval 全部字段合法。 @note 仅 kLink。 */
[[gnu::noinline]] bool mergeBearerFields(const settings::Service &service,
                                         const mqtt::CfgRequest &request, std::string_view sn,
                                         ApnConfig &apn, mqtt::Config &mqtt, bool &hasNet,
                                         bool &hasMqtt) noexcept
{
    hasNet = false;
    hasMqtt = false;
    const std::span<const char> values{request.values};
    for (size_t i = 0U; i < request.count; ++i) {
        const auto &item = request.items[i];
        const auto *spec = settings::keyAt(item.id);
        if (spec == nullptr || settings::cfgMeta(item.id).group != settings::CfgGroup::kBearer ||
            static_cast<size_t>(item.offset) + item.len > values.size()) {
            return false;
        }
        settings::Domain dom{};
        if (!service.domain(item.id, dom) || !dom.supported) {
            return false;
        }
        const auto slice = values.subspan(item.offset, item.len);
        const std::string_view text{slice.data(), slice.size()};
        settings::CanonicalValue canonical{};
        const bool valid =
            spec->type == settings::KeyKind::kText
                ? settings::validRegisteredText(*spec, text)
                : settings::validateValue(*spec, dom, text, canonical) == settings::Error::kOk;
        if (!valid || !applyBearerItem(item.id, text, canonical, sn, apn, mqtt, hasNet, hasMqtt)) {
            return false;
        }
    }
    if (hasNet) {
        apn.configured = true;
    }
    return hasNet || hasMqtt;
}
#endif // RTK_CELLULAR_ENABLED

static_assert(settings::kSetNetLost == verb(StorageVerb::kSetNetLost));
static_assert(settings::kSetSpeaker == verb(StorageVerb::kSetSpeaker));
/** @brief 恢复配对策略记录。 @param boot: 启动策略。 @retval 已验证配置或默认值。 @note 仅启动任务，非 ISR。 */
[[nodiscard]] store::PairPolicy loadPairPolicy(const BootConfig &boot) noexcept
{
    std::array<uint8_t, sizeof(store::PairPolicyRecord)> raw{};
    size_t used = 0U;
    if (boot.userNvsReady && !boot.safeDefaults &&
        store::readBlob(store::kPairPolicyKey, raw, used) == ESP_OK && used == raw.size()) {
        return std::bit_cast<store::PairPolicyRecord>(raw).decode();
    }
    return {};
}

/** @brief 恢复断网告警记录。 @param boot: 启动策略。 @retval 已验证配置或默认值。 @note 仅启动任务，非 ISR。 */
[[nodiscard]] store::NetLostConfig loadNetLost(const BootConfig &boot) noexcept
{
    std::array<uint8_t, sizeof(store::NetLostRecord)> raw{};
    size_t used = 0U;
    if (boot.userNvsReady && !boot.safeDefaults &&
        store::readBlob(store::kNetLostKey, raw, used) == ESP_OK && used == raw.size()) {
        return std::bit_cast<store::NetLostRecord>(raw).decode();
    }
    return {};
}

/** @brief 读取并校验 `alarm/spk` 记录。 @param boot: 启动配置。 @param[out] cfg: 成功时写入参数。
 * @retval true 记录存在且版本、长度、载荷均有效。 @note 启动任务，可阻塞。 */
bool readSpeakerRecord(const BootConfig &boot, spk_params_t &cfg) noexcept
{
    std::array<uint8_t, sizeof(store::SpeakerRecord)> raw{};
    size_t used{};
    if (!boot.userNvsReady || boot.safeDefaults ||
        store::readBlob(store::kSpeakerKey, raw, used) != ESP_OK || used != raw.size()) {
        return false;
    }
    const auto rec = std::bit_cast<store::SpeakerRecord>(raw);
    return rec.ver == 1U && rec.reserved == 0U && rec.lenLo == store::SpeakerRecord::kBytes &&
           rec.lenHi == 0U && spk_decode_params(rec.payload.data(), rec.payload.size(), &cfg);
}

/** @brief 加载喇叭参数。 @param boot: 启动配置。 @retval 有效配置或协议默认值。 @note 启动任务，可阻塞。 */
spk_params_t loadSpeaker(const BootConfig &boot) noexcept
{
    spk_params_t cfg = SPK_DEFAULTS;
    spk_params_t stored{};
    if (readSpeakerRecord(boot, stored)) {
        cfg = stored;
    }
    return cfg;
}

/** @brief P2 是否显式设置过喇叭参数（`alarm/spk` 记录存在且有效，与 loadSpeaker 同一校验）。 @param boot: 启动配置。 @retval true 显式设置过。 @note 启动任务，可阻塞。 */
bool hasSpeakerParams(const BootConfig &boot) noexcept
{
    spk_params_t ignored{};
    return readSpeakerRecord(boot, ignored);
}
constexpr uint32_t kDebounceMs = 500;
constexpr uint32_t kRetryMaxMs = 30000;
using WhitelistRaw = std::array<std::array<uint8_t, core::kAddrLen>, kMaxAlarms>;
static_assert(sizeof(WhitelistRaw) == kMaxAlarms * NVS_STORE_ADDR_LEN);

#if defined(CONFIG_RTK_BOOT_VERBOSE) && CONFIG_RTK_BOOT_VERBOSE
constexpr bool kBootVerbose = true;
#else
constexpr bool kBootVerbose = false;
#endif

/**
 * @brief 显示两个分区的 NVS 条目用量。
 * @note 仅启动任务，可等待 NVS 和日志输出，非 ISR。
 */
void logNvsUsage() noexcept
{
    for (const char *partition : {NVS_STORE_SYSTEM_PARTITION, NVS_STORE_CFG_PARTITION}) {
        nvs_stats_t stats{};
        const auto err = nvs_get_stats(partition, &stats);
        if (err == ESP_OK) {
            FW_LOGI(fw::TraceCat::kStore, "NVS %s: used %zu of %zu entries", partition,
                    stats.used_entries, stats.total_entries);
        } else {
            FW_LOGW(fw::TraceCat::kStore, "NVS %s usage unavailable: %s", partition,
                    esp_err_to_name(err));
        }
    }
}

/**
 * @brief 读取目录中有显示名的缓存值。
 * @param group: 目录组。
 * @param name: 要显示的键名。
 * @retval 静态显示名，缺失、不可读或没有名称时为 nullptr。
 * @note 仅启动任务，可阻塞，非 ISR。
 */
const char *cachedName(const StoreGroup &group, std::string_view name) noexcept
{
    for (const fw::StoreKey &key : group.keys) {
        if (key.key == name) {
            uint32_t value = 0U;
            if (store::readValue(key, value) == ESP_OK) {
                return group.valueName(key.key, value);
            }
            break;
        }
    }
    return nullptr;
}

/**
 * @brief 输出目录组的加载摘要，GNSS 缓存附家族和型号名。
 * @param group: 目录组。
 * @param counts: 该组加载结果。
 * @note 仅启动任务，可阻塞，非 ISR。
 */
void logLoadSummary(const StoreGroup &group, const StoreLoadCounts &counts) noexcept
{
    // 组名来自目录的短常量，转换为 printf 精度无损。
    if (group.valueName != nullptr && counts.saved != 0U) {
        const char *family = cachedName(group, "family");
        const char *model = cachedName(group, "model");
        if (family != nullptr || model != nullptr) {
            FW_LOGI(fw::TraceCat::kStore, "%.*s: %" PRIu32 " saved, %" PRIu32 " default (%s, %s)",
                    static_cast<int>(group.name.size()), group.name.data(), counts.saved,
                    counts.defaults, family != nullptr ? family : "-",
                    model != nullptr ? model : "-");
            return;
        }
    }
    FW_LOGI(fw::TraceCat::kStore, "%.*s: %" PRIu32 " saved, %" PRIu32 " default",
            static_cast<int>(group.name.size()), group.name.data(), counts.saved, counts.defaults);
}
/**
 * @brief 在内存白名单中执行单条添加或删除（不含 NVS 写入）
 * @param list: 待修改的白名单状态
 * @param addr: 目标 6 字节 MAC
 * @param add: true 添加，false 删除
 * @retval kOk 列表已更新
 * @retval kInvalidState 添加时地址已存在
 * @retval kNoSpace 添加时列表已满
 * @retval kNotFound 删除时地址不存在
 * @note 纯内存操作，不阻塞，非 ISR。
 */
fw::Result mutateWhitelist(LinkStatus &list, const core::BtAddr &addr, bool add) noexcept
{
    const auto entries = std::span{list.whitelist}.first(list.whitelistCount);
    const auto found = std::ranges::find(entries, addr);
    if (add) {
        if (found != entries.end()) {
            return fw::Result::kInvalidState;
        }
        if (list.whitelistCount >= kMaxAlarms) {
            return fw::Result::kNoSpace;
        }
        list.whitelist[list.whitelistCount++] = addr;
        return fw::Result::kOk;
    }
    if (found == entries.end()) {
        return fw::Result::kNotFound;
    }
    // found 落在 [begin, end) 内，索引差值非负且小于 kMaxAlarms。
    const auto removeIdx = static_cast<size_t>(found - entries.begin());
    for (size_t i = removeIdx + 1U; i < list.whitelistCount; ++i) {
        list.whitelist[i - 1U] = list.whitelist[i];
    }
    --list.whitelistCount;
    list.whitelist[list.whitelistCount] = core::BtAddr{};
    return fw::Result::kOk;
}

} // namespace

fw::Result StorageModule::whitelistLoad(std::span<const uint8_t> in) noexcept
{
    if (in.size() > kMaxAlarms * core::kAddrLen || in.size() % core::kAddrLen != 0U) {
        return fw::Result::kInvalidArg;
    }
    whitelist_.whitelistCount = in.size() / core::kAddrLen;
    for (size_t i = 0; i < whitelist_.whitelistCount; ++i) {
        std::memcpy(whitelist_.whitelist[i].bytes.data(), in.subspan(i * core::kAddrLen).data(),
                    core::kAddrLen);
    }
    return fw::Result::kOk;
}

fw::Result StorageModule::whitelistSave(std::span<uint8_t> out, size_t &len) const noexcept
{
    len = whitelist_.whitelistCount * core::kAddrLen;
    if (out.size() < len) {
        return fw::Result::kNoSpace;
    }
    for (size_t i = 0; i < whitelist_.whitelistCount; ++i) {
        std::memcpy(out.subspan(i * core::kAddrLen).data(), whitelist_.whitelist[i].bytes.data(),
                    core::kAddrLen);
    }
    return fw::Result::kOk;
}

fw::Result StorageModule::snLoad(std::span<const uint8_t> in) noexcept
{
    if (in.empty() || in.size() > NVS_STORE_SN_MAX ||
        std::find_if(in.begin(), in.end(),
                     [](uint8_t c) { return c == 0U || c == '\r' || c == '\n'; }) != in.end()) {
        return fw::Result::kInvalidArg;
    }
    sn_.fill('\0');
    std::memcpy(sn_.data(), in.data(), in.size());
    return fw::Result::kOk;
}

fw::Result StorageModule::snSave(std::span<uint8_t> out, size_t &len) const noexcept
{
    len = std::strlen(sn_.data());
    if (out.size() < len) {
        return fw::Result::kNoSpace;
    }
    std::memcpy(out.data(), sn_.data(), len);
    return fw::Result::kOk;
}

void StorageModule::loadWhitelist() noexcept
{
    WhitelistRaw raw{};
    size_t count = 0;
    // 冻结 C API 使用指向 6 B 行的指针；std::array 布局由 static_assert 保证。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast, cppcoreguidelines-avoid-c-arrays): 冻结 C ABI
    auto *rows = reinterpret_cast<uint8_t (*)[NVS_STORE_ADDR_LEN]>(raw.data());
    const esp_err_t error = nvs_store_get_alarms(rows, kMaxAlarms, &count);
    if (error != ESP_OK || count > kMaxAlarms) {
        const auto failure = (error != ESP_OK) ? error : ESP_ERR_INVALID_SIZE;
        FW_LOGW(fw::TraceCat::kStore, "Whitelist unavailable: %s, using empty list",
                esp_err_to_name(failure));
        return;
    }
    /* 按冻结的逐行字节布局反序列化，失败保持空表。 */
    std::array<uint8_t, sizeof(raw)> bytes{};
    std::memcpy(bytes.data(), raw.data(), count * core::kAddrLen);
    const auto loaded = whitelistLoad(std::span{bytes}.first(count * core::kAddrLen));
    if (!fw::isOk(loaded)) {
        FW_LOGW(fw::TraceCat::kStore, "Whitelist invalid, using empty list");
    } else {
        FW_LOGI(fw::TraceCat::kStore, "Whitelist loaded, %zu entries", count);
    }
}

void StorageModule::loadSn() noexcept
{
    std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
    status_.snError = nvs_store_get_sn(sn.data(), sn.size());
    if (status_.snError == ESP_OK) {
        std::array<uint8_t, NVS_STORE_SN_MAX + 1U> bytes{};
        std::memcpy(bytes.data(), sn.data(), sn.size());
        if (!fw::isOk(snLoad(std::span{bytes}.first(std::strlen(sn.data()))))) {
            status_.snError = ESP_ERR_INVALID_ARG;
        }
    }
    if (status_.snError == ESP_OK) {
        FW_LOGI(fw::TraceCat::kStore, "SN loaded: %s", sn_.data());
    } else if (status_.snError == ESP_ERR_NVS_NOT_FOUND) {
        FW_LOGI(fw::TraceCat::kStore, "SN not set, name derived from BT MAC");
    } else {
        FW_LOGW(fw::TraceCat::kStore, "SN unavailable: %s, name derived from BT MAC",
                esp_err_to_name(status_.snError));
    }
}

void StorageModule::loadKeyTables() noexcept
{
    const auto &boot = ctx().bootConfig;
    for (const StoreGroup &group : storeCatalog()) {
        const StoreLoadCounts counts = loadBootGroup(group);
        logLoadSummary(group, counts);
        if (!kBootVerbose && counts.failed == 0U) {
            continue;
        }
        const store::StoreGroupReader saved(group, boot.safeDefaults || !boot.userNvsReady);
        for (size_t index = 0U; index < group.keys.size(); ++index) {
            std::array<char, store::kKeyLineBytes> line{};
            saved.format(line, index);
            FW_LOGI(fw::TraceCat::kStore, "%s", line.data());
        }
    }
}

StoreLoadCounts StorageModule::loadBootGroup(const StoreGroup &group) noexcept
{
    const auto &boot = ctx().bootConfig;
    if (boot.safeDefaults || !boot.userNvsReady) {
        return {.defaults = static_cast<uint32_t>(group.keys.size())}; // 固件目录只含少量键。
    }
    if (group.name == "debug") {
        return boot.debugCounts;
    }
    if (group.name == "gnss.config" && !group.keys.empty()) {
        // baud 已由 earlyConfig 读取。
        const auto later = loadKeys({group.record, 1U});
        return {later.saved + boot.baudCounts.saved, later.defaults + boot.baudCounts.defaults,
                later.failed + boot.baudCounts.failed};
    }
    return group.record != nullptr ? loadKeys({group.record, 1U}) : loadKeys(group.keys);
}

namespace {

/**
 * @brief 发布已加载的 PN，并读取、发布硬件版本
 * @param data: 数据中心。
 * @param pn: 已加载的 PN。
 * @note  启动前单线程，非 ISR；同步读 NVS。
 */
void publishProductIdentity(data::DataCenter &data, const core::PhonePn &pn) noexcept
{
    data.phonePn.write(pn);
    std::array<char, NVS_STORE_HW_REV_MAX + 1U> hwRev{};
    // 失败时函数已清空缓冲，空串即使用板型默认版本。
    static_cast<void>(nvs_store_get_hw_rev(hwRev.data(), hwRev.size()));
    data.hwRev.write(hwRev);
}

} // namespace

/**
 * @brief  加载 SN、白名单与后期模块键，沿用早期 NVS 初始化结果
 * @retval fw::Result::kOk 总是（加载失败使用缺省值）
 * @note   启动前单线程，非 ISR；同步读 NVS，幂等。
 */
fw::Result StorageModule::init() noexcept
{
    if (initialized_) {
        return fw::Result::kOk;
    }
    retry_ms_ = kRetryInitialMs;
    whitelist_.policy = policyFromConfig();
    net_view_.navProbeAllowed = true;
    logNvsUsage();
    loadSn();
    if (!ctx().bootConfig.userNvsReady || ctx().bootConfig.safeDefaults) {
        // 出厂 PN 和 SN 一样可在用户配置降级时从系统备份读取。
        const esp_err_t pn = nvs_store_get_pn(phone_pn_.data());
        if (pn != ESP_OK) {
            phone_pn_.fill(0U);
        }
    }
    if (ctx().bootConfig.userNvsReady) {
        loadWhitelist();
    }
    loadKeyTables();
    /* 保持 LinkStatus、SystemStatus、初始化标记、StoreStatus 的写入顺序。 */
    ctx().data.linkStatus.write(whitelist_);
    SystemStatus system{};
    system.sn = sn_;
    ctx().data.systemStatus.write(system);
    publishSettingsSn();
    ctx().data.phoneHeight.write(phone_height_);
    publishProductIdentity(ctx().data, phone_pn_);
    ctx().data.pairPolicy.write(loadPairPolicy(ctx().bootConfig));
    ctx().data.netLostConfig.write(loadNetLost(ctx().bootConfig));
    ctx().data.speakerParams.write(loadSpeaker(ctx().bootConfig));
    ctx().data.speakerParamsExplicit.store(hasSpeakerParams(ctx().bootConfig),
                                           std::memory_order_release);
    loadCfgRev(ctx().bootConfig.userNvsReady);
    publishNetConfig();
    loadNtripConfig();
    loadMqttConfig();
    if (ctx().bootConfig.userNvsReady) {
        recoverBearerCommit();
    }
    ctx().data.bearerCandidate.write({});
    ctx().data.bearerApnCandidate.write({});
    bearer_generation_ = 0U;
    mqtt::staged::reset();
#if defined(ESP_PLATFORM) && RTK_FENCE_ENABLED
    if (ctx().bootMode == board::BootMode::kNormal && ctx().bootConfig.userNvsReady &&
        !ctx().bootConfig.safeDefaults) {
        const auto result = ctx().fence.init();
        if (!fw::isOk(result)) {
            return result;
        }
    }
#endif
    initialized_ = true;
    status_.btPairNext = bt_pair_next_;
    ctx().data.storeStatus.write(status_);
    return fw::Result::kOk;
}

void StorageModule::markWhitelistDirty(std::span<const core::BtAddr> list, uint32_t nowMs) noexcept
{
    /* 新变化只重启去抖，不缩短已有失败的退避窗口。 */
    whitelist_.whitelistCount = std::min(list.size(), kMaxAlarms);
    std::copy_n(list.begin(), whitelist_.whitelistCount, whitelist_.whitelist.begin());
    pending_ = true;
    changed_ms_ = nowMs;
    status_.whitelistPending = true;
    traceStore(StoreTrace::kDebounce, kDebounceMs, whitelist_.whitelistCount);
    ctx().data.storeStatus.write(status_);
}

/** @brief 启动围栏子模块。 @retval 启动结果。 @note 仅 kLink。 */
fw::Result StorageModule::start() noexcept
{
#if defined(ESP_PLATFORM) && RTK_FENCE_ENABLED
    if (ctx().bootMode == board::BootMode::kNormal) {
        return ctx().fence.start();
    }
#endif
    return fw::Result::kOk;
}

/**
 * @brief 推进用户设置的去抖与写入重试。
 * @param nowMs: 执行器时间戳。
 * @retval false 等待下一轮时钟推进。
 * @note 仅 kLink，写 NVS 可阻塞，非 ISR。
 */
bool StorageModule::poll(uint32_t nowMs) noexcept
{
    serveCfg();
    serveBearer();
#if defined(ESP_PLATFORM) && RTK_FENCE_ENABLED
    if (ctx().bootMode == board::BootMode::kNormal) {
        ctx().fence.poll(nowMs);
    }
#else
    static_cast<void>(nowMs);
#endif
    if (!store::canStartWrite()) {
        return false;
    }
    pollPhoneBlobs(rtos::nowMs());
    const uint32_t now = rtos::nowMs();
    pollNetEnable();
    if (cfg_retry_.load() && now - cfg_retry_ms_ >= kRetryInitialMs) {
        cfg_retry_ms_ = now;
        saveCfgRev();
    }
    if (!pending_ || (!powerSave_ && now - changed_ms_ < kDebounceMs) ||
        (attempted_ && now - attempt_ms_ < retry_ms_)) {
        return false;
    }
    const store::WriteGuard guard;
    if (!guard.active()) {
        return false;
    }
    /* 完成去抖和退避后，同步序列化并写入白名单。 */
    WhitelistRaw raw{};
    size_t len = 0;
    std::array<uint8_t, kMaxAlarms * core::kAddrLen> out{};
    const auto serialized = whitelistSave(out, len);
    if (!fw::isOk(serialized)) {
        FW_LOGE(fw::TraceCat::kStore, "whitelist not saved, serialization failed (%s)",
                fw::toString(serialized));
        return false;
    }
    std::memcpy(raw.data(), out.data(), len);
    // 冻结 C API 的连续 6 B 行布局与 raw 相同。
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast, cppcoreguidelines-avoid-c-arrays): 冻结 C ABI
    const esp_err_t error = nvs_store_set_alarms(
        reinterpret_cast<const uint8_t (*)[NVS_STORE_ADDR_LEN]>(raw.data()), len / core::kAddrLen);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast, cppcoreguidelines-avoid-c-arrays)
    recordWhitelistSave(error, len / core::kAddrLen);
    return false;
}

/** @brief 校验当前 MQTT 写入命令的 if_rev 是否仍匹配。 @param cmd: 正在执行的命令。 @retval true 版本已冲突。 @note 仅 kLink。 */
bool StorageModule::cfgIfRevMismatch(const fw::Command &cmd) const noexcept
{
    uint32_t expected = 0U;
    return cfgExpectedRev(settings::cfgCaller(cmd), expected) && expected != cfgRev();
}

#if RTK_CELLULAR_ENABLED
/** @brief 投递一条已解析的 cfg.set 到 kLink 交接槽。 @param work: 保持到 done 的作业。 @retval 已占用交接槽。 @note 仅 kNet。 */
bool StorageModule::postCfgWork(mqtt::CfgWork &work) noexcept
{
    taskENTER_CRITICAL(&s_cfg_work_mux);
    const bool free = cfg_pending_ == nullptr && cfg_active_ == nullptr;
    if (free) {
        work.done.store(false, std::memory_order_relaxed);
        work.outcome = {};
        cfg_pending_ = &work;
    }
    taskEXIT_CRITICAL(&s_cfg_work_mux);
    return free;
}

/** @brief 投递一条承载组结算作业到 kLink。 @param work: 保持到 done 的作业。 @retval 已占用交接槽。 @note 仅 kNet。 */
bool StorageModule::postBearerWork(mqtt::BearerWork &work) noexcept
{
    taskENTER_CRITICAL(&s_cfg_work_mux);
    const bool free = bearer_pending_ == nullptr && bearer_active_ == nullptr;
    if (free) {
        work.done.store(false, std::memory_order_relaxed);
        work.ok = false;
        bearer_pending_ = &work;
    }
    taskEXIT_CRITICAL(&s_cfg_work_mux);
    return free;
}

/** @brief 清除承载组双写提交标记；擦除失败时置脏标记以阻断后续覆盖写。 @note 启动期或 kLink，可阻塞。 */
void StorageModule::clearBearerCommitMarker() noexcept
{
    bearer_commit_dirty_ = store::eraseBlob(store::kBearerCommitKey) != ESP_OK;
}

/** @brief 后续承载/MQTT 写入前清除遗留提交标记与候选，防止重启前滚用旧候选覆盖新配置。 @retval true 标记已清或本无遗留，false NVS 擦除失败。 @note 仅 kLink，可阻塞。 */
bool StorageModule::clearStaleBearerCommit() noexcept
{
    if (!bearer_commit_dirty_) {
        return true;
    }
    if (store::eraseBlob(store::kBearerCommitKey) != ESP_OK) {
        return false;
    }
    bearer_commit_dirty_ = false;
    static_cast<void>(net_store::clearCandidate());
    clearMqttCandidate();
    return true;
}

/** @brief 执行承载组提交标记指示的候选前滚。 @param flags: 标记位。 @param targetRev: 目标 cfg_rev。 @param hasTargetRev: true 表示 v2 含目标 cfg_rev。 @retval true 前滚成功或候选缺失/无效（可清理标记），false 读写 NVS 失败需保留现场。 @note 仅启动任务，可阻塞。 */
bool StorageModule::rollForwardBearerCommit(uint8_t flags, uint32_t targetRev,
                                            bool hasTargetRev) noexcept
{
    const bool needNet = (flags & store::BearerCommitMarker::kNetFlag) != 0U;
    const bool needMqtt = (flags & store::BearerCommitMarker::kMqttFlag) != 0U;
    net_store::Config netCand{};
    bool netIoError = false;
    if (needNet && !net_store::loadCandidate(netCand, &netIoError)) {
        return !netIoError;
    }
    bool mqttIoError = false;
    if (needMqtt && !loadMqttCandidate(s_bearer.oldMqtt, &mqttIoError)) {
        return !mqttIoError;
    }
    const bool writeNet = needNet && !apnBearerEqual(ctx().data.apnConfig.read(), netCand.apn);
    s_bearer.mqtt = ctx().data.mqttConfig.read();
    const bool writeMqtt = needMqtt && !mqttBearerEqual(s_bearer.mqtt, s_bearer.oldMqtt);
    if (writeNet && net_store::save({.apn = netCand.apn, .enable = net_view_.enable}) != ESP_OK) {
        return false;
    }
    if (writeMqtt) {
        copyBearerFields(s_bearer.oldMqtt, s_bearer.mqtt);
        if (!writeMqttRecord(s_bearer.mqtt)) {
            return false;
        }
    }
    if (writeNet) {
        publishApn(netCand.apn);
    }
    if (writeMqtt) {
        ctx().data.mqttConfig.write(s_bearer.mqtt);
    }
    // v2 标记按目标 cfg_rev 判定（已达目标则说明掉电发生在 saveCfgRev 之后，不再重复递增）；
    // 旧版 8 B v1 标记无 targetRev，仅在确实补写了正式记录时递增。
    const bool needRev =
        hasTargetRev ? (static_cast<int32_t>(cfgRev() - targetRev) < 0) : (writeNet || writeMqtt);
    if (needRev) {
        static_cast<void>(cfg_rev_.fetch_add(1U));
        saveCfgRev();
    }
    return true;
}

/** @brief 上电检查承载组提交标记：若存在未完成的双写提交则前滚候选，读错保留现场，否则清除遗留候选。 @note 仅启动任务，可阻塞。 */
void StorageModule::recoverBearerCommit() noexcept
{
    bearer_commit_dirty_ = false;
    store::BearerCommitMarker marker{};
    bool hasTargetRev = false;
    bool ioError = false;
    if (!ctx().bootConfig.safeDefaults && net_view_.available) {
        const bool present = readBearerCommitMarker(marker, hasTargetRev, ioError);
        if (ioError) {
            bearer_commit_dirty_ = true;
            FW_LOGW(fw::TraceCat::kStore, "bearer commit marker read failed, preserving state");
            return;
        }
        if (present) {
            if (!rollForwardBearerCommit(marker.flags, marker.targetRev, hasTargetRev)) {
                bearer_commit_dirty_ = true;
                FW_LOGW(fw::TraceCat::kStore, "bearer commit recovery deferred due to NVS error");
                return;
            }
        }
    }
    clearBearerCommitMarker();
    static_cast<void>(net_store::clearCandidate());
    clearMqttCandidate();
}

/** @brief 在 kLink 校验 TLS 组合约束与 if_rev，并提交 cfg.set 到设置服务或 bearer 暂存。 @param work: 当前作业。 @note 仅 kLink。 */
void StorageModule::submitCfgWork(mqtt::CfgWork &work) noexcept
{
    if (work.request.count == 0U) {
        finishCfg(mqtt::kCfgCodeBadRequest);
        return;
    }
    const auto group = settings::cfgMeta(work.request.items[0].id).group;
    if (group == settings::CfgGroup::kNtrip &&
        !cfgTlsSwitchValid(work.request, settings::kNtripTls, settings::KeyId::kNtripHost,
                           settings::KeyId::kNtripPort, ctx().data.ntripConfig.read().tls)) {
        finishCfg(mqtt::kCfgCodeBadRequest);
        return;
    }
    if (group == settings::CfgGroup::kBearer) {
        if (!cfgTlsSwitchValid(work.request, settings::KeyId::kMqttTls, settings::KeyId::kMqttHost,
                               settings::KeyId::kMqttPort, ctx().data.mqttConfig.read().tls)) {
            finishCfg(mqtt::kCfgCodeBadRequest);
            return;
        }
        stageBearer(work);
        return;
    }
    if (work.request.hasIfRev && work.request.ifRev != cfgRev()) {
        finishCfg(mqtt::kCfgCodeConflict);
        return;
    }
    const size_t count = stageCfgFields(work);
    settings::Ticket ticket{};
    const auto error = ctx().settings.setNetGroup(
        std::span<const settings::FieldWrite>{s_cfg_fields.data(), count}, settings::Caller::kMqtt,
        ticket);
    if (error != settings::Error::kOk) {
        finishCfg(cfgCodeFromError(error));
        return;
    }
    cfg_ticket_ = ticket;
    cfg_stage_ = 1U;
}

/** @brief 在 kLink 中异步提交一条 cfg.set 并轮询设置服务。 @note 仅 kLink。 */
void StorageModule::serveCfg() noexcept
{
    if (cfg_active_ == nullptr) {
        mqtt::CfgWork *work = nullptr;
        taskENTER_CRITICAL(&s_cfg_work_mux);
        work = cfg_pending_;
        cfg_pending_ = nullptr;
        if (work != nullptr) {
            cfg_active_ = work;
        }
        taskEXIT_CRITICAL(&s_cfg_work_mux);
        if (work == nullptr) {
            return;
        }
        cfg_stage_ = 0U;
        cfg_ticket_ = {};
    }
    if (cfg_stage_ == 0U) {
        submitCfgWork(*cfg_active_);
        if (cfg_stage_ == 0U) {
            return;
        }
    }
    fw::CommandResult result{};
    const auto state = ctx().settings.poll(cfg_ticket_, result);
    if (state == settings::PollState::kPending) {
        return;
    }
    finishCfg(cfgCodeFromResult(state, result));
}

/** @brief 暂存一条 bearer cfg.set 候选，正式记录保持生效。 @param work: 已通过 TLS 组合校验的作业。 @note 仅 kLink，可阻塞。 */
void StorageModule::stageBearer(mqtt::CfgWork &work) noexcept
{
    const uint32_t nextGen = (bearer_generation_ + 1U) & mqtt::staged::kGenerationMask;
    const uint32_t generation = nextGen == 0U ? 1U : nextGen;
    if (!mqtt::staged::tryClaim(mqtt::StagedKind::kBearer, generation)) {
        finishCfg(mqtt::kCfgCodeBusy);
        return;
    }
    const auto abortClaim = [this, generation](uint8_t code) noexcept {
        mqtt::staged::deactivate(mqtt::StagedKind::kBearer, generation);
        finishCfg(code);
    };
    if (work.request.hasIfRev && work.request.ifRev != cfgRev()) {
        abortClaim(mqtt::kCfgCodeConflict);
        return;
    }
    auto &data = ctx().data;
    auto &scratch = s_bearer;
    scratch.oldApn = data.apnConfig.read();
    scratch.oldMqtt = data.mqttConfig.read();
    scratch.apn = scratch.oldApn;
    scratch.mqtt = scratch.oldMqtt;
    bool hasNet = false;
    bool hasMqtt = false;
    if (!mergeBearerFields(ctx().settings, work.request,
                           std::string_view{sn_.data(), std::strlen(sn_.data())}, scratch.apn,
                           scratch.mqtt, hasNet, hasMqtt)) {
        abortClaim(mqtt::kCfgCodeRange);
        return;
    }
    const bool netChanged = hasNet && !apnBearerEqual(scratch.apn, scratch.oldApn);
    const bool mqttChanged = hasMqtt && !mqttBearerEqual(scratch.mqtt, scratch.oldMqtt);
    if (!netChanged && !mqttChanged) {
        abortClaim(mqtt::kCfgCodeOk);
        return;
    }
    if (!clearStaleBearerCommit()) {
        abortClaim(mqtt::kCfgCodeStorage);
        return;
    }
    const bool netOk =
        !netChanged || net_store::saveCandidate(
                           {.apn = scratch.apn, .enable = data.netConfig.read().enable}) == ESP_OK;
    if (!netOk || (mqttChanged && !writeMqttCandidate(scratch.mqtt))) {
        static_cast<void>(net_store::clearCandidate());
        clearMqttCandidate();
        abortClaim(mqtt::kCfgCodeStorage);
        return;
    }
    bearer_generation_ = generation;
    data.bearerApnCandidate.write(scratch.apn);
    scratch.candidate = {.mqtt = scratch.mqtt,
                         .generation = generation,
                         .netChanged = netChanged,
                         .mqttChanged = mqttChanged,
                         .valid = true};
    data.bearerCandidate.write(scratch.candidate);
    finishCfg(mqtt::kCfgCodeOk, true, generation);
}

/** @brief 在 kLink 执行承载组候选提交或回滚。 @note 仅 kLink，可阻塞 NVS。 */
void StorageModule::serveBearer() noexcept
{
    if (bearer_active_ == nullptr) {
        mqtt::BearerWork *work = nullptr;
        taskENTER_CRITICAL(&s_cfg_work_mux);
        work = bearer_pending_;
        bearer_pending_ = nullptr;
        if (work != nullptr) {
            bearer_active_ = work;
        }
        taskEXIT_CRITICAL(&s_cfg_work_mux);
        if (work == nullptr) {
            return;
        }
    }
    auto *work = bearer_active_;
    const uint32_t generation = work->generation;
    const bool releaseStaged = completeBearer(*work);
    taskENTER_CRITICAL(&s_cfg_work_mux);
    bearer_active_ = nullptr;
    taskEXIT_CRITICAL(&s_cfg_work_mux);
    work->done.store(true, std::memory_order_release);
    if (releaseStaged) {
        mqtt::staged::deactivate(mqtt::StagedKind::kBearer, generation);
    }
}

/** @brief 把已验证的承载组候选写入正式 NVS 记录，双写前先落盘提交标记以支持掉电前滚。 @param candidate: 候选元信息。 @param apnCandidate: 候选 APN。 @param committedMqtt: 合并后的正式 MQTT 配置。 @param[out] keepRecovery: 恢复失败时保留提交标记与候选供下次重启前滚。 @retval 全部正式写入成功。 @note 仅 kLink。 */
bool StorageModule::persistBearerRecords(const mqtt::BearerCandidate &candidate,
                                         const ApnConfig &apnCandidate,
                                         const mqtt::Config &committedMqtt,
                                         bool &keepRecovery) noexcept
{
    keepRecovery = false;
    const auto &data = ctx().data;
    s_bearer.oldApn = data.apnConfig.read();
    const auto oldNet = data.netConfig.read();
    const bool twoRecords = candidate.netChanged && candidate.mqttChanged;
    if (twoRecords && !writeBearerCommitMarker(candidate, cfgRev() + 1U)) {
        return false;
    }
    bool wroteNet = false;
    if (candidate.netChanged) {
        if (net_store::save({.apn = apnCandidate, .enable = oldNet.enable}) != ESP_OK) {
            if (twoRecords) {
                clearBearerCommitMarker();
            }
            return false;
        }
        wroteNet = true;
    }
    if (candidate.mqttChanged && !writeMqttRecord(committedMqtt)) {
        if (wroteNet &&
            net_store::save({.apn = s_bearer.oldApn, .enable = oldNet.enable}) != ESP_OK) {
            FW_LOGE(fw::TraceCat::kStore, "bearer rollback: net record restore failed");
            keepRecovery = twoRecords;
            // 回滚失败后保留标记与候选供立即重启前滚；置脏标记使后续承载/MQTT 写先清旧标记。
            bearer_commit_dirty_ = twoRecords;
            return false;
        }
        if (twoRecords) {
            clearBearerCommitMarker();
        }
        return false;
    }
    return true;
}

/** @brief 结算承载组候选：成功提交正式记录并 +1 cfg_rev，失败/回滚清除候选。 @param work: 结算作业。 @retval true 匹配代次，调用方须在 done 之后释放 BUSY。 @note 仅 kLink。 */
bool StorageModule::completeBearer(mqtt::BearerWork &work) noexcept
{
    auto &data = ctx().data;
    auto &scratch = s_bearer;
    scratch.candidate = data.bearerCandidate.read();
    const auto &candidate = scratch.candidate;
    if (!candidate.valid || candidate.generation != work.generation) {
        // 迟到的结算不得覆盖之后的新候选或正式结果。
        work.ok = false;
        work.reason = mqtt::CfgApplyReason::kAborted;
        return false;
    }
    const auto clearCandidates = [this, &data](bool clearNvs) noexcept {
        if (clearNvs) {
            clearBearerCommitMarker();
            static_cast<void>(net_store::clearCandidate());
            clearMqttCandidate();
        }
        data.bearerCandidate.write({});
        data.bearerApnCandidate.write({});
    };
    if (!work.apply) {
        clearCandidates(true);
        const auto reason = work.reason == mqtt::CfgApplyReason::kNone
                                ? mqtt::CfgApplyReason::kAborted
                                : work.reason;
        notifyCfgResult(cfgRev(), settings::CfgGroup::kBearer, settings::Caller::kMqtt, false,
                        reason);
        work.ok = true;
        work.reason = reason;
        return true;
    }
    const auto &apnCandidate = (scratch.apn = data.bearerApnCandidate.read());
    auto &committedMqtt = (scratch.mqtt = data.mqttConfig.read());
    copyBearerFields(candidate.mqtt, committedMqtt);
    bool keepRecovery = false;
    if (!persistBearerRecords(candidate, apnCandidate, committedMqtt, keepRecovery)) {
        clearCandidates(!keepRecovery);
        notifyCfgResult(cfgRev(), settings::CfgGroup::kBearer, settings::Caller::kMqtt, false,
                        mqtt::CfgApplyReason::kStorage);
        work.ok = false;
        work.reason = mqtt::CfgApplyReason::kStorage;
        return true;
    }
    if (candidate.netChanged) {
        publishApn(apnCandidate);
    }
    if (candidate.mqttChanged) {
        data.mqttConfig.write(committedMqtt);
    }
    const uint32_t revision = cfg_rev_.fetch_add(1U) + 1U;
    saveCfgRev();
    notifyCfgResult(revision, settings::CfgGroup::kBearer, settings::Caller::kMqtt, true,
                    mqtt::CfgApplyReason::kNone);
    if (cfg_hook_ != nullptr) {
        cfg_hook_(revision, settings::CfgGroup::kBearer, settings::Caller::kMqtt);
    }
    clearCandidates(true);
    work.ok = true;
    work.reason = mqtt::CfgApplyReason::kNone;
    return true;
}

/** @brief 把 cfg.set 结果写回 kNet 作业并释放交接槽。 @param code: 线格式结果码。 @param staged: 是否承载组暂存。 @param generation: 候选代次。 @note 仅 kLink。 */
void StorageModule::finishCfg(uint8_t code, bool staged, uint32_t generation) noexcept
{
    auto *work = cfg_active_;
    if (work == nullptr) {
        return;
    }
    auto &out = work->outcome;
    out = {};
    out.code = code;
    out.cfgRev = cfgRev();
    out.staged = staged;
    out.generation = generation;
    if ((code == mqtt::kCfgCodeRange || code == mqtt::kCfgCodeUnauthorized ||
         code == mqtt::kCfgCodeApplyFail) &&
        work->request.count != 0U) {
        auto id = work->request.items[0].id;
        if (code == mqtt::kCfgCodeApplyFail) {
            for (size_t i = 0U; i < work->request.count; ++i) {
                if (work->request.items[i].id == settings::KeyId::kGnssRate) {
                    id = settings::KeyId::kGnssRate;
                    break;
                }
            }
        }
        out.errKind = 1U;
        // KeyId 底层为 uint8_t，保留完整编号。
        out.errKey = static_cast<uint8_t>(id);
        const auto *spec = settings::keyAt(id);
        if (spec != nullptr) {
            // Owner 底层为 uint8_t，保留完整归属。
            out.errOwner = static_cast<uint8_t>(spec->owner);
        }
    }
    taskENTER_CRITICAL(&s_cfg_work_mux);
    cfg_active_ = nullptr;
    taskEXIT_CRITICAL(&s_cfg_work_mux);
    work->done.store(true, std::memory_order_release);
    cfg_stage_ = 0U;
    cfg_ticket_ = {};
}
#else
/** @brief 4G 未编入时的空实现：拒绝 MQTT cfg.set 作业。 @param work: 忽略的作业。 @retval 恒 false。 */
bool StorageModule::postCfgWork([[maybe_unused]] mqtt::CfgWork &work) noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现：拒绝承载组结算作业。 @param work: 忽略的作业。 @retval 恒 false。 */
bool StorageModule::postBearerWork([[maybe_unused]] mqtt::BearerWork &work) noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现：无承载组候选需要恢复。 */
void StorageModule::recoverBearerCommit() noexcept {}
/** @brief 4G 未编入时的空实现：无 MQTT cfg.set 轮询。 */
void StorageModule::serveCfg() noexcept {}
/** @brief 4G 未编入时的空实现：无承载组结算轮询。 */
void StorageModule::serveBearer() noexcept {}
/** @brief 4G 未编入时的空实现：不加载 MQTT 配置。 */
void StorageModule::loadMqttConfig() noexcept {}
/** @brief 4G 未编入时的空实现：MQTT 组写回不支持。 @param cmd: 忽略的命令。 @param[out] result: 写入 kNotSupported。 */
void StorageModule::setMqttGroupCmd([[maybe_unused]] const fw::Command &cmd,
                                    fw::CommandResult &result) noexcept
{
    result.status = fw::Result::kNotSupported;
}
#endif // RTK_CELLULAR_ENABLED

void StorageModule::recordWhitelistSave(esp_err_t error, size_t count) noexcept
{
    /* 使用写入完成时间计算重试，保持失败倍增和状态发布顺序。 */
    attempt_ms_ = rtos::nowMs();
    status_.whitelistError = error;
    if (error == ESP_OK) {
        pending_ = false;
        attempted_ = false;
        retry_ms_ = kRetryInitialMs;
        status_.retryMs = 0;
        traceStore(StoreTrace::kSave, static_cast<uint32_t>(fw::Result::kOk),
                   static_cast<uint32_t>(count));
    } else {
        retry_ms_ = attempted_ ? std::min(retry_ms_ * 2U, kRetryMaxMs) : kRetryInitialMs;
        attempted_ = true;
        ++status_.failures;
        status_.retryMs = retry_ms_;
        traceStore(StoreTrace::kSave, static_cast<uint32_t>(fw::Result::kIoError),
                   static_cast<uint32_t>(error));
        traceStore(StoreTrace::kRetry, retry_ms_, status_.failures);
        FW_LOGW(fw::TraceCat::kStore, "whitelist save failed (%s), retry in %u ms",
                esp_err_to_name(error), static_cast<unsigned>(retry_ms_));
    }
    status_.whitelistPending = pending_;
    ctx().data.storeStatus.write(status_);
}

fw::Result StorageModule::loadPhoneHeight(void *, std::span<const uint8_t> in) noexcept
{
    if (in.size() != core::AntennaHeight{}.size() ||
        !core::validAntennaHeight(in.first<core::kAntennaHeightBytes>())) {
        return fw::Result::kInvalidArg;
    }
    auto &storage = appContext().storage;
    std::copy(in.begin(), in.end(), storage.phone_height_.begin());
    storage.phone_height_state_.known = true;
    appContext().data.phoneHeight.write(storage.phone_height_);
    return fw::Result::kOk;
}

fw::Result StorageModule::loadPhonePpp(void *, std::span<const uint8_t> in) noexcept
{
    if (in.size() != 1U || in.front() > 1U) {
        return fw::Result::kInvalidArg;
    }
    appContext().data.gnssPppEnabled.write(in.front() != 0U);
    return fw::Result::kOk;
}

fw::Result StorageModule::loadPhoneSatCfg(void *, std::span<const uint8_t> in) noexcept
{
    const auto decoded = core::decodeSatTrackConfig(in);
    if (!decoded.has_value()) {
        return fw::Result::kInvalidArg;
    }
    appContext().data.gnssSatTrack.write(decoded);
    return fw::Result::kOk;
}

fw::Result StorageModule::loadPhonePn(void *, std::span<const uint8_t> in) noexcept
{
    if (in.size() != core::kPhonePnBytes) {
        return fw::Result::kInvalidArg;
    }
    auto &storage = appContext().storage;
    std::copy(in.begin(), in.end(), storage.phone_pn_.begin());
    storage.phone_pn_state_.known = true;
    appContext().data.phonePn.write(storage.phone_pn_);
    return fw::Result::kOk;
}

fw::Result StorageModule::loadPhoneHttp(void *, std::span<const uint8_t> in) noexcept
{
    store::HttpRecord record{};
    if (!store::decodeRecord(in, record)) {
        return fw::Result::kInvalidArg;
    }
    auto &storage = appContext().storage;
    storage.phone_json_srv_ = record.base;
    storage.phone_json_ext_ = record.ext;
    storage.phone_http_state_.known = true;
    return fw::Result::kOk;
}

fw::Result StorageModule::loadBtPairNext(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.size() != 1U || in.front() > 1U) {
        return fw::Result::kInvalidArg;
    }
    appContext().storage.bt_pair_next_ = (in.front() != 0U);
    return fw::Result::kOk;
}

std::string_view StorageModule::sn() const noexcept
{
    return std::string_view{sn_.data(), std::strlen(sn_.data())};
}

bool StorageModule::consumeBtPairNext() noexcept
{
    if (!bt_pair_next_ || (context_ == nullptr)) {
        return false;
    }
    const auto &boot = ctx().bootConfig;
    if (!boot.userNvsReady || boot.safeDefaults) {
        FW_LOGW(fw::TraceCat::kStore, "bt.pair_next clear skipped: user NVS unavailable");
        return false;
    }
    // 先确认 NVS 清零持久化，再清 RAM 标志并允许开窗，防止掉电/写失败导致跨重启重复开窗。
    const esp_err_t error = store::writeValue(store::kBtPairNextKey, 0U);
    if (error != ESP_OK) {
        FW_LOGW(fw::TraceCat::kStore, "bt.pair_next clear failed (%s); pairing window deferred",
                esp_err_to_name(error));
        return false;
    }
    bt_pair_next_ = false;
    status_.btPairNext = false;
    ctx().data.storeStatus.write(status_);
    return true;
}

bool StorageModule::setPhoneBlob(std::span<uint8_t> dst, DebouncedState &state,
                                 std::span<const uint8_t> value, uint32_t nowMs) noexcept
{
    const auto &boot = ctx().bootConfig;
    const store::WriteGuard guard;
    if (!boot.userNvsReady || boot.safeDefaults || !guard.active() ||
        (dst.size() != value.size())) {
        return false;
    }
    if (!state.known || !std::equal(dst.begin(), dst.end(), value.begin())) {
        state.known = true;
        std::copy(value.begin(), value.end(), dst.begin());
        state.pending = true;
        state.changedMs = nowMs;
        traceStore(StoreTrace::kDebounce, kDebounceMs);
    }
    return true;
}

void StorageModule::pollPhoneBlob(const fw::StoreKey &key, std::span<const uint8_t> data,
                                  DebouncedState &state, uint32_t nowMs, const char *label) noexcept
{
    if (!state.pending || !store::canStartWrite() ||
        (!powerSave_ && nowMs - state.changedMs < kDebounceMs) ||
        (nowMs - state.attemptMs < state.retryMs)) {
        return;
    }
    const auto error = store::writeBlob(key, data);
    if (error == ESP_OK) {
        state.pending = false;
        state.retryMs = 0U;
        traceStore(StoreTrace::kSave, static_cast<uint32_t>(fw::Result::kOk), 1U);
    } else {
        state.attemptMs = rtos::nowMs();
        state.retryMs =
            state.retryMs == 0U ? kRetryInitialMs : std::min(state.retryMs * 2U, kRetryMaxMs);
        FW_LOGW(fw::TraceCat::kStore, "%s save failed (%s)", label, esp_err_to_name(error));
    }
}

void StorageModule::pollPhoneBlobs(uint32_t nowMs) noexcept
{
    pollPhoneBlob(store::kPhoneHeightKey, phone_height_, phone_height_state_, nowMs,
                  "antenna height");
    pollPhoneBlob(store::kPhonePnKey, phone_pn_, phone_pn_state_, nowMs, "pn");
    if (phone_http_state_.pending) {
        const store::HttpRecord record{.base = phone_json_srv_, .ext = phoneJsonServerExt()};
        const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(record)>>(record);
        pollPhoneBlob(store::kHttpRecordKey, bytes, phone_http_state_, nowMs, "json server");
    }
}

bool StorageModule::setPhoneHeight(const core::AntennaHeight &height, uint32_t nowMs) noexcept
{
    if (!setPhoneBlob(phone_height_, phone_height_state_, height, nowMs)) {
        return false;
    }
    ctx().data.phoneHeight.write(phone_height_);
    return true;
}

core::PhoneSnPn StorageModule::phoneSnPn() const noexcept
{
    core::PhoneSnPn out{};
    const size_t snLen = std::min(std::strlen(sn_.data()), core::kPhoneSnBytes);
    std::memcpy(out.data(), sn_.data(), snLen);
    std::copy(phone_pn_.begin(), phone_pn_.end(),
              std::span<uint8_t>{out}.subspan(core::kPhoneSnBytes).begin());
    return out;
}

bool StorageModule::setPhoneJsonServer(const core::PhoneJsonServerConfig &cfg,
                                       uint32_t nowMs) noexcept
{
    return setPhoneBlob(phone_json_srv_, phone_http_state_, cfg, nowMs);
}

bool StorageModule::setPhoneJsonServerExt(const core::PhoneJsonServerExt &ext,
                                          uint32_t nowMs) noexcept
{
    return store::validHttpExt(ext) && setPhoneBlob(phone_json_ext_, phone_http_state_, ext, nowMs);
}

esp_err_t StorageModule::flushWhitelist(uint32_t nowMs) noexcept
{
    if (!store::canStartWrite()) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 显式命令跳过去抖和退避，并返回实际后端结果。 */
    changed_ms_ = nowMs - kDebounceMs;
    attempted_ = false;
    static_cast<void>(poll(nowMs));
    return status_.whitelistError;
}

bool StorageModule::hasPendingWrites() const noexcept
{
    return pending_ || phone_height_state_.pending || phone_pn_state_.pending ||
           phone_http_state_.pending;
}

void StorageModule::expeditePendingWrites() noexcept
{
    powerSave_ = true;
    attempted_ = false;
    phone_height_state_.retryMs = 0U;
    phone_pn_state_.retryMs = 0U;
    phone_http_state_.retryMs = 0U;
}

void StorageModule::formatPendingSummary(std::span<char> out) const noexcept
{
    if (out.empty()) {
        return;
    }
    out[0] = '\0';
    size_t pos = 0U;
    const auto appendItem = [&out, &pos](std::string_view name) noexcept {
        if (pos + 1U >= out.size()) {
            return;
        }
        if (pos > 0U) {
            out[pos++] = ',';
        }
        const size_t avail = out.size() - 1U - pos;
        const size_t n = std::min(avail, name.size());
        std::copy_n(name.begin(), n, out.subspan(pos).begin());
        pos += n;
        out[pos] = '\0';
    };
    if (pending_) {
        appendItem("whitelist");
    }
    if (phone_height_state_.pending) {
        appendItem("phone.height");
    }
    if (phone_pn_state_.pending) {
        appendItem("phone.pn");
    }
    if (phone_http_state_.pending) {
        appendItem("phone.json_srv");
    }
    if (pos == 0U) {
        appendItem("none");
    }
}

void StorageModule::publishSettingsSn() noexcept
{
    ctx().data.settingsSn.write(sn_);
}

void StorageModule::saveSn(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    const store::WriteGuard guard;
    if (!guard.active()) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto previous = sn_;
    result.status = snLoad(std::span{cmd.args}.first(cmd.argLen));
    if (!fw::isOk(result.status)) {
        return;
    }
    /* 先验证并编码，失败时还原模块内的原 SN。 */
    std::array<uint8_t, NVS_STORE_SN_MAX + 1U> encoded{};
    size_t len = 0;
    result.status = snSave(encoded, len);
    if (!fw::isOk(result.status)) {
        sn_ = previous;
        return;
    }
    /* 同步写入后端，回执和 StoreStatus 保留相同错误码。 */
    std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
    std::memcpy(sn.data(), encoded.data(), len);
    const esp_err_t error = nvs_store_set_sn(sn.data());
    status_.snError = error;
    result.detail = error;
    result.status = error == ESP_OK ? fw::Result::kOk : fw::Result::kIoError;
    if (error == ESP_OK) {
        publishSettingsSn();
        ctx().data.configRev.fetch_add(1U, std::memory_order_release);
    } else {
        sn_ = previous;
        FW_LOGE(fw::TraceCat::kStore, "serial number save failed (%s), previous value kept",
                esp_err_to_name(error));
    }
    ctx().data.storeStatus.write(status_);
}

esp_err_t StorageModule::writeWhitelistNow() const noexcept
{
    WhitelistRaw raw{};
    size_t len = 0U;
    std::array<uint8_t, kMaxAlarms * core::kAddrLen> out{};
    const auto serialized = whitelistSave(out, len);
    if (!fw::isOk(serialized)) {
        FW_LOGE(fw::TraceCat::kStore, "whitelist not saved, serialization failed (%s)",
                fw::toString(serialized));
        return ESP_ERR_INVALID_SIZE;
    }
    std::memcpy(raw.data(), out.data(), len);
    // 冻结 C API 的连续 6 B 行布局与 raw 相同。
    // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast, cppcoreguidelines-avoid-c-arrays): 冻结 C ABI
    return nvs_store_set_alarms(reinterpret_cast<const uint8_t (*)[NVS_STORE_ADDR_LEN]>(raw.data()),
                                len / core::kAddrLen);
    // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast, cppcoreguidelines-avoid-c-arrays)
}

void StorageModule::editWhitelistCmd(const fw::Command &cmd, bool add,
                                     fw::CommandResult &result) noexcept
{
    if (cmd.argLen != core::kAddrLen) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const store::WriteGuard guard;
    if (!guard.active()) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto &boot = ctx().bootConfig;
    if (!boot.userNvsReady || boot.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    core::BtAddr addr{};
    std::copy_n(cmd.args.begin(), core::kAddrLen, addr.bytes.begin());
    const LinkStatus previous = whitelist_;
    result.status = mutateWhitelist(whitelist_, addr, add);
    if (!fw::isOk(result.status)) {
        return;
    }
    const esp_err_t error = writeWhitelistNow();
    status_.whitelistError = error;
    result.detail = error;
    if (error != ESP_OK) {
        whitelist_ = previous;
        result.status = fw::Result::kIoError;
        FW_LOGE(fw::TraceCat::kStore, "whitelist command save failed (%s), previous list kept",
                esp_err_to_name(error));
        ctx().data.storeStatus.write(status_);
        return;
    }
    pending_ = false;
    attempted_ = false;
    retry_ms_ = kRetryInitialMs;
    status_.whitelistPending = false;
    status_.retryMs = 0U;
    ctx().data.linkStatus.write(whitelist_);
    ctx().data.storeStatus.write(status_);
    result.status = fw::Result::kOk;
}

void StorageModule::setPairNextCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if ((cmd.argLen != 1U) || (cmd.args[0] > 1U)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const store::WriteGuard guard;
    if (!guard.active()) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto &boot = ctx().bootConfig;
    if (!boot.userNvsReady || boot.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    const uint32_t value = cmd.args[0];
    const esp_err_t error = store::writeValue(store::kBtPairNextKey, value);
    result.detail = error;
    if (error != ESP_OK) {
        result.status = fw::Result::kIoError;
        FW_LOGE(fw::TraceCat::kStore, "bt.pair_next save failed (%s)", esp_err_to_name(error));
        return;
    }
    bt_pair_next_ = (value != 0U);
    status_.btPairNext = bt_pair_next_;
    ctx().data.storeStatus.write(status_);
    result.status = fw::Result::kOk;
}

void StorageModule::setHeightCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (cmd.argLen != core::kAntennaHeightBytes) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    core::AntennaHeight height{};
    std::copy_n(cmd.args.begin(), core::kAntennaHeightBytes, height.begin());
    if (!core::validAntennaHeight(height)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const auto &boot = ctx().bootConfig;
    if (!boot.userNvsReady || boot.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    if (!setPhoneHeight(height, rtos::nowMs())) {
        result.status = fw::Result::kBusy;
        return;
    }
    result.status = fw::Result::kOk;
}

#if RTK_CELLULAR_ENABLED
namespace {

/** @brief 保存完整记录，写前对称校验并以一次 NVS 提交实现组写。 @param cfg: 新配置。 @retval ESP_OK、ESP_ERR_INVALID_ARG 或 NVS 错误。 @note 仅 kLink 顺序调用，复用静态草稿区避免在 NVS 提交前叠加栈帧。 */
[[gnu::noinline]] esp_err_t saveNtrip(const cellular::NtripConfig &cfg) noexcept
{
    static constexpr store::NtripRecord kEmptyRecord{};
    auto &record = s_ntrip.record;
    record = kEmptyRecord;
    record.fields.host = cfg.host;
    record.fields.mount = cfg.mount;
    record.fields.user = cfg.user;
    record.fields.pass = cfg.pass;
    record.fields.portLo = static_cast<uint8_t>(cfg.port & UINT8_MAX); // 保留低 8 位。
    record.fields.portHi = static_cast<uint8_t>(cfg.port >> 8U);       // u16 的高 8 位。
    record.fields.enable = static_cast<uint8_t>(cfg.enable);           // bool 转换为 0 或 1。
    record.fields.interval = cfg.ggaIntervalS;
    record.fields.source = static_cast<uint8_t>(cfg.source); // 枚举底层为 u8。
    record.tls = static_cast<uint8_t>(cfg.tls);              // bool 转换为 0 或 1。
    record.rev2 = static_cast<uint8_t>(cfg.rev2);            // bool 转换为 0 或 1。
    record.caCustom = static_cast<uint8_t>(cfg.caCustom);    // bool 转换为 0 或 1。
    if (!store::validRecord(record)) {
        return ESP_ERR_INVALID_ARG;
    }
    std::memcpy(s_ntrip.raw.data(), &record, sizeof(record));
    return store::writeBlob(store::kNtripRecordKey, s_ntrip.raw);
}

/** @brief 合并 NTRIP 基础字段。 @param patch: 已校验补丁。 @param[in,out] cfg: 当前配置。 */
void applyNtripRecordPatch(const NtripPatch &patch, cellular::NtripConfig &cfg) noexcept
{
    const auto &value = patch.value;
    if ((patch.mask & 1U) != 0U) {
        cfg.enable = value.enable;
    }
    if ((patch.mask & 2U) != 0U) {
        cfg.host = value.host;
    }
    if ((patch.mask & 4U) != 0U) {
        cfg.port = value.port;
    }
    if ((patch.mask & 8U) != 0U) {
        cfg.mount = value.mount;
    }
    if ((patch.mask & 16U) != 0U) {
        cfg.user = value.user;
    }
    if ((patch.mask & 32U) != 0U) {
        cfg.pass = value.pass;
    }
    if ((patch.mask & 64U) != 0U) {
        cfg.ggaIntervalS = value.ggaIntervalS;
    }
    if ((patch.mask & 128U) != 0U) {
        cfg.source = value.source;
    }
}

} // namespace

void StorageModule::loadNtripConfig() noexcept
{
    if (!ctx().data.netConfig.read().available || !ctx().bootConfig.userNvsReady ||
        ctx().bootConfig.safeDefaults) {
        return;
    }
    std::array<uint8_t, sizeof(store::NtripRecord)> raw{};
    size_t used = 0U;
    cellular::NtripConfig cfg{};
    store::NtripRecord record{};
    if (store::readBlob(store::kNtripRecordKey, raw, used) == ESP_OK &&
        store::decodeRecord(std::span{raw}.first(used), record)) {
        const auto &fields = record.fields;
        cfg = {
            .enable = fields.enable != 0U,
            .host = fields.host,
            // 两个 8 位字段拼接，范围为 0..65535。
            .port = static_cast<uint16_t>(fields.portLo | (fields.portHi << 8U)),
            .mount = fields.mount,
            .user = fields.user,
            .pass = fields.pass,
            .ggaIntervalS = fields.interval,
            .source = static_cast<cellular::RtcmSourceMode>(fields.source),
            .tls = record.tls != 0U,
            .rev2 = record.rev2 != 0U,
            .caCustom = record.caCustom != 0U,
        };
    }
    ctx().data.ntripConfig.write(cfg);
}

/** @brief 在 kLink 实际提交 NTRIP 前复检 MQTT 来源的 TLS 组合约束与 if_rev。 @param cmd: 设置命令。 @param patch: NTRIP 补丁。 @param previous: 当前正式配置。 @param[out] result: 失败结果。 @retval true 通过检查。 @note 仅 kLink。 */
bool StorageModule::checkNtripMqttPreconditions(const fw::Command &cmd, const NtripPatch &patch,
                                                const cellular::NtripConfig &previous,
                                                fw::CommandResult &result) const noexcept
{
    if (settings::cfgCaller(cmd) != settings::Caller::kMqtt) {
        return true;
    }
    constexpr uint16_t kNtripHostPortMask = 2U | 4U;
    if ((patch.mask & kNtripTlsPatch) != 0U && patch.value.tls != previous.tls &&
        (patch.mask & kNtripHostPortMask) != kNtripHostPortMask) {
        result.status = fw::Result::kInvalidArg;
        result.detail = kCfgBadRequestDetail;
        return false;
    }
    if (cfgIfRevMismatch(cmd)) {
        result.status = fw::Result::kInvalidState;
        result.detail = kCfgConflictDetail;
        return false;
    }
    return true;
}

/**
 * @brief 合并暂存补丁并单次提交 NTRIP 完整记录，成功后发布新快照。
 * @param cmd: 携带事务令牌的设置命令。
 * @param[out] result: 执行结果（kOk / kInvalidArg / kIoError / kTimeout / kInvalidState）。
 * @note 仅 kLink 任务调用，写 NVS 可阻塞，非 ISR。
 */
void StorageModule::setNtripGroupCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    auto &data = ctx().data;
    if (!ctx().bootConfig.userNvsReady || ctx().bootConfig.safeDefaults ||
        !data.netConfig.read().available || cmd.argLen != sizeof(uint32_t)) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    uint32_t token = 0U;
    std::memcpy(&token, cmd.args.data(), sizeof(token));
    auto &scratch = s_ntrip;
    scratch.patch = data.ntripPatch.read();
    if (token == 0U || token != scratch.patch.token ||
        token != data.ntripToken.load(std::memory_order_acquire)) {
        result.status = fw::Result::kTimeout;
        return;
    }
    constexpr uint16_t kKnownMask = 0xFFU | kNtripPhoneExtPatch;
    if (scratch.patch.mask == 0U || (scratch.patch.mask & ~kKnownMask) != 0U) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    scratch.previous = data.ntripConfig.read();
    if (!checkNtripMqttPreconditions(cmd, scratch.patch, scratch.previous, result)) {
        return;
    }
    scratch.cfg = scratch.previous;
    // TLS、Rev2 与基础字段在同一事务中合并，
    // 整条记录只写一次 NVS，避免 TLS 开关与地址分两次生效。
    applyNtripRecordPatch(scratch.patch, scratch.cfg);
    if ((scratch.patch.mask & kNtripTlsPatch) != 0U) {
        scratch.cfg.tls = scratch.patch.value.tls;
    }
    if ((scratch.patch.mask & kNtripRev2Patch) != 0U) {
        scratch.cfg.rev2 = scratch.patch.value.rev2;
    }
    if ((scratch.patch.mask & kNtripCaCustomPatch) != 0U) {
        scratch.cfg.caCustom = scratch.patch.value.caCustom;
    }
    if (scratch.previous == scratch.cfg) {
        result.status = fw::Result::kOk;
        return;
    }
    const esp_err_t saved = saveNtrip(scratch.cfg);
    if (saved != ESP_OK) {
        result.status = store::mapStoreError(saved);
        return;
    }
    data.ntripConfig.write(scratch.cfg);
    scratch.previous.caCustom = scratch.cfg.caCustom;
    if (scratch.previous != scratch.cfg) {
        cfgChanged(settings::CfgGroup::kNtrip, settings::cfgCaller(cmd));
    }
    result.status = fw::Result::kOk;
}

/**
 * @brief 由当前 NVS 配置重建并发布 net.* 视图到 DataCenter
 * @note 仅 kStorage 执行器任务（含 init）调用；不分配堆。
 */
void StorageModule::publishNetConfig() noexcept
{
    net_view_ = NetConfigView{};
    net_view_.available = board::hasFeature(board::current(), board::Feature::kCellular);
    const auto cfg = ctx().bootConfig.userNvsReady && !ctx().bootConfig.safeDefaults
                         ? net_store::load()
                         : net_store::Config{};
    net_view_.enable = cfg.enable;
    publishApn(cfg.apn);
}

/** @brief 发布已保存的 APN 和公开视图。 @param apn: 已提交设置。 @note 仅 kLink。 */
void StorageModule::publishApn(const ApnConfig &apn) noexcept
{
    net_view_.apn = apn.apn;
    net_view_.user = apn.user;
    net_view_.passSet = apn.pass[0] != '\0';
    net_view_.auth = apn.auth == kAutoApnAuth ? (apn.user[0] == '\0' ? 0U : 1U) : apn.auth;
    ctx().data.apnConfig.write(apn);
    ctx().data.netConfig.write(net_view_);
}

/** @brief 一次提交 4G 开关和 APN。 @param patch: 待写字段。 @param src: 设置来源。 @param navStandby: 关闭后允许 Nav 待机。 @retval 提交结果。 @note 仅 kLink。 */
fw::Result StorageModule::commitApn(const ApnPatch &patch, settings::Caller src,
                                    bool navStandby) noexcept
{
    const auto previous = ctx().data.apnConfig.read();
    auto apn = previous;
    if ((patch.mask & 1U) != 0U) {
        apn.apn = patch.value.apn;
    }
    if ((patch.mask & 2U) != 0U) {
        apn.user = patch.value.user;
    }
    if ((patch.mask & 4U) != 0U) {
        apn.pass = patch.value.pass;
    }
    if ((patch.mask & 8U) != 0U) {
        apn.auth = patch.value.auth;
    }
    apn.configured = apn.configured || patch.mask != 0U;
    const bool enable = patch.hasEnable ? patch.enable : net_view_.enable;
    const bool changed = apn.apn != previous.apn || apn.user != previous.user ||
                         apn.pass != previous.pass || apn.auth != previous.auth;
    // 同值也要刷新尚未就绪的拨号令牌，防止接受旧 Ready。
    const bool save = changed || patch.hasEnable || previous.configured != apn.configured;
    if (save && !clearStaleBearerCommit()) {
        return fw::Result::kIoError;
    }
    const esp_err_t saved = save ? net_store::save({.apn = apn, .enable = enable}) : ESP_OK;
    if (saved != ESP_OK) {
        return store::mapStoreError(saved);
    }
    // Ready 只确认运行状态。新令牌确保旧 APN 的 Ready 不会清除当前待拨号状态。
    if (!enable) {
        net_view_.enableToken = 0U;
    } else if (!net_view_.enable || (patch.mask != 0U && net_view_.enableToken != 0U)) {
        renewEnableToken();
    }
    if (patch.hasEnable) {
        net_view_.enable = enable;
        net_view_.navProbeAllowed = navStandby;
        ++net_view_.enableRevision;
    }
    publishApn(apn);
    if (changed) {
        cfgChanged(settings::CfgGroup::kBearer, src);
    }
    if (patch.hasEnable) {
        ctx().data.uiEvents.notifyWake();
    }
    return fw::Result::kOk;
}

/** @brief 校验 APN 事务凭据。 @param cmd: 携带凭据的命令。 @retval 提交结果。 @note 仅 kLink。 */
fw::Result StorageModule::applyApnGroup(const fw::Command &cmd) noexcept
{
    if (cmd.argLen != sizeof(uint32_t)) {
        return fw::Result::kInvalidArg;
    }
    uint32_t token = 0U;
    std::memcpy(&token, cmd.args.data(), sizeof(token));
    auto &data = ctx().data;
    const auto patch = data.apnPatch.read();
    if (token == 0U || token != patch.token ||
        token != data.ntripToken.load(std::memory_order_acquire)) {
        return fw::Result::kTimeout;
    }
    if (patch.hasEnable && !patch.enable) {
        const bool navStandby = token == data.navDisableToken;
        data.navDisableToken = 0U;
        // Nav 关闭请求只提交开关，保留现有 APN 和认证方式。
        return commitApn({.hasEnable = true, .enable = false}, settings::cfgCaller(cmd),
                         navStandby);
    }
    if (patch.mask != 0U && mqtt::staged::anyBusy()) {
        return fw::Result::kBusy;
    }
    return commitApn(patch, settings::cfgCaller(cmd));
}

/** @brief 为待确认启用分配新凭据，拒收旧 APN 或已取消请求的 Ready。 @note 仅 kLink。 */
void StorageModule::renewEnableToken() noexcept
{
    ++enable_seq_;
    if (enable_seq_ == 0U) {
        ++enable_seq_;
    }
    net_view_.enableToken = enable_seq_;
}

/** @brief 确认当前启用请求的 PDP 已就绪。 @note 仅 kLink。 */
void StorageModule::pollNetEnable() noexcept
{
    auto &data = ctx().data;
    if (net_view_.enableToken == 0U ||
        data.netReadyToken.load(std::memory_order_acquire) != net_view_.enableToken) {
        return;
    }
    net_view_.enableToken = 0U;
    data.netConfig.write(net_view_);
    data.configRev.fetch_add(1U, std::memory_order_release);
    data.uiEvents.notifyWake();
}

void StorageModule::setNetCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (!board::hasFeature(board::current(), board::Feature::kCellular)) {
        result.status = fw::Result::kNotSupported;
        return;
    }
    const auto &boot = ctx().bootConfig;
    if (!boot.userNvsReady || boot.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    const auto verbId = static_cast<StorageVerb>(cmd.verb);
    if (verbId == StorageVerb::kSetApnGroup) {
        result.status = applyApnGroup(cmd);
        return;
    }
    if (verbId == StorageVerb::kSetNetEnable) {
        if (cmd.argLen != 1U || cmd.args[0] > 1U) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
        result.status =
            commitApn({.hasEnable = true, .enable = cmd.args[0] != 0U}, settings::cfgCaller(cmd));
        return;
    }
    if (mqtt::staged::anyBusy()) {
        result.status = fw::Result::kBusy;
        return;
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): 命令参数字节按文本只读视图。
    const std::string_view text(reinterpret_cast<const char *>(cmd.args.data()), cmd.argLen);
    if (!net_store::validText(text)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    ApnPatch patch{};
    const auto index =
        static_cast<unsigned>(verbId) - static_cast<unsigned>(StorageVerb::kSetNetApn);
    // 此分支只由三个连续的文本设置动词进入，索引 0..2。
    const std::array targets{&patch.value.apn, &patch.value.user, &patch.value.pass};
    std::copy(text.begin(), text.end(), targets[index]->begin());
    patch.mask = static_cast<uint8_t>(1U << index);
    result.status = commitApn(patch, settings::cfgCaller(cmd));
}
#else
/** @brief 4G 未编入时的空实现：不加载 NTRIP 配置。 */
void StorageModule::loadNtripConfig() noexcept {}
/** @brief 4G 未编入时的空实现：NTRIP 组写回不支持。 @param cmd: 忽略的命令。 @param[out] result: 写入 kNotSupported。 */
void StorageModule::setNtripGroupCmd([[maybe_unused]] const fw::Command &cmd,
                                     fw::CommandResult &result) noexcept
{
    result.status = fw::Result::kNotSupported;
}
/** @brief 4G 未编入时的空实现：发布不可用的 net.* 视图。 */
void StorageModule::publishNetConfig() noexcept
{
    net_view_ = NetConfigView{};
    ctx().data.netConfig.write(net_view_);
}
/** @brief 4G 未编入时的空实现：无 PDP 启用确认。 */
void StorageModule::pollNetEnable() noexcept {}
/** @brief 4G 未编入时的空实现：4G 设置回不支持。 @param cmd: 忽略的命令。 @param[out] result: 写入 kNotSupported。 */
void StorageModule::setNetCmd([[maybe_unused]] const fw::Command &cmd,
                              fw::CommandResult &result) noexcept
{
    result.status = fw::Result::kNotSupported;
}
#endif // RTK_CELLULAR_ENABLED

void StorageModule::setSnPnCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (cmd.argLen != core::kPhoneSnPnBytes) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const auto &boot = ctx().bootConfig;
    if (!boot.userNvsReady || boot.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    const auto snField = std::span<const uint8_t>{cmd.args}.first(core::kPhoneSnBytes);
    const auto pnField =
        std::span<const uint8_t>{cmd.args}.subspan(core::kPhoneSnBytes, core::kPhonePnBytes);
    size_t snLen = 0U;
    while ((snLen < snField.size()) && (snField[snLen] != 0U)) {
        ++snLen;
    }
    constexpr uint8_t kMinPrintableAscii = 0x20U;
    constexpr uint8_t kMaxPrintableAscii = 0x7EU;
    for (const uint8_t ch : pnField) {
        if (ch == 0U) {
            break;
        }
        if ((ch < kMinPrintableAscii) || (ch > kMaxPrintableAscii)) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
    }
    // 先暂存 PN 去抖状态，避免 saveSn 落盘后 setPhoneBlob 失败导致 SN/PN 失步；saveSn 失败时回滚 RAM。
    const core::PhonePn prevPn = phone_pn_;
    const DebouncedState prevPnState = phone_pn_state_;
    if (!setPhoneBlob(phone_pn_, phone_pn_state_, pnField, rtos::nowMs())) {
        result.status = fw::Result::kBusy;
        return;
    }
    fw::Command snCmd{};
    snCmd.target = id(ModuleKind::kStorage);
    snCmd.verb = verb(StorageVerb::kSaveSn);
    // snLen <= core::kPhoneSnBytes(16) <= fw::kCommandArgBytes(32)，缩窄安全。
    snCmd.argLen = static_cast<uint8_t>(snLen);
    std::copy_n(snField.begin(), snLen, snCmd.args.begin());
    saveSn(snCmd, result);
    if (!fw::isOk(result.status)) {
        phone_pn_ = prevPn;
        phone_pn_state_ = prevPnState;
        return;
    }
    ctx().data.phonePn.write(phone_pn_);
    result.status = fw::Result::kOk;
}

void StorageModule::setPnCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    const auto text = std::span<const uint8_t>{cmd.args}.first(cmd.argLen);
    const bool digits =
        std::ranges::all_of(text, [](uint8_t byte) noexcept { return byte >= '0' && byte <= '9'; });
    if (!digits || (!text.empty() && text.size() != settings::kPnDigits)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    // 恢复模式也允许改写：写错 PN 导致启动失败时，这是唯一的修正途径。
    if (!ctx().bootConfig.userNvsReady) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    const store::WriteGuard guard;
    if (!guard.active()) {
        result.status = fw::Result::kBusy;
        return;
    }
    core::PhonePn next{};
    std::ranges::copy(text, next.begin());
    // 与 SN 一样同步落盘：成功应答即表示已保存，随后立即重启也不丢失。
    const esp_err_t error = store::writeBlob(store::kPhonePnKey, next);
    result.detail = error;
    if (error != ESP_OK) {
        result.status = fw::Result::kIoError;
        FW_LOGE(fw::TraceCat::kStore, "part number save failed (%s), previous value kept",
                esp_err_to_name(error));
        return;
    }
    phone_pn_ = next;
    phone_pn_state_ = {.known = true}; // 作废手机 0x08 尚未落盘的旧值，避免稍后覆盖本次写入。
    ctx().data.phonePn.write(phone_pn_);
    result.status = fw::Result::kOk;
}

void StorageModule::setHwRevCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    const auto text = std::span<const uint8_t>{cmd.args}.first(cmd.argLen);
    std::array<char, settings::kHwRevMax + 1U> next{};
    static_assert(settings::kHwRevMax == NVS_STORE_HW_REV_MAX);
    if (text.size() >= next.size() ||
        !std::ranges::all_of(text, [](uint8_t ch) noexcept { return ch >= '!' && ch <= '~'; })) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    if (!ctx().bootConfig.userNvsReady) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    const store::WriteGuard guard;
    if (!guard.active()) {
        result.status = fw::Result::kBusy;
        return;
    }
    std::ranges::copy(text, next.begin());
    const esp_err_t error = nvs_store_set_hw_rev(next.data());
    result.detail = error;
    if (error != ESP_OK) {
        result.status = fw::Result::kIoError;
        FW_LOGE(fw::TraceCat::kStore, "hardware version save failed (%s), previous value kept",
                esp_err_to_name(error));
        return;
    }
    ctx().data.hwRev.write(next);
    result.status = fw::Result::kOk;
}

static_assert(verb(StorageVerb::kSaveSn) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kSaveSn) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kWhitelistAdd) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kWhitelistAdd) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kWhitelistDel) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kWhitelistDel) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kSetPairNext) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kSetPairNext) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kSetHeight) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kSetHeight) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kSetPn) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kSetPn) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kSetHwRev) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kSetHwRev) != StorageModule::kEraseFactory &&
                  verb(StorageVerb::kSetSnPn) != StorageModule::kEraseUser &&
                  verb(StorageVerb::kSetSnPn) != StorageModule::kEraseFactory,
              "StorageVerb values must not collide with kEraseUser/kEraseFactory");

void StorageModule::onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (cmd.argLen > cmd.args.size()) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    if (cmd.verb == kSaveFence) {
        result.status = cmd.argLen == 0U ? fw::Result::kOk : fw::Result::kInvalidArg;
        return;
    }
    if (cmd.verb == kEraseUserForWeb) {
        if (!power::s_power_requests.claimRestart()) {
            result.status = fw::Result::kBusy;
            return;
        }
        eraseForReset(cmd, result);
        if (!fw::isOk(result.status)) {
            power::s_power_requests.releaseAction();
        }
        return;
    }
    if (cmd.verb == kEraseUser || cmd.verb == kEraseFactory) {
        eraseForReset(cmd, result);
        return;
    }
    if (cmd.verb == verb(StorageVerb::kSetPins)) {
        board::pins::Items items{};
        if (cmd.argLen != items.size() + 1U || cmd.args[items.size()] > 1U) {
            result.status = fw::Result::kInvalidArg;
            result.detail = store::packPinStatus({board::pins::Error::kBadValue});
            return;
        }
        std::ranges::copy(std::span{cmd.args}.first(items.size()), items.begin());
        const auto status = store::setPins(ctx().pinDefaults, items, cmd.args[items.size()] != 0U);
        result.status =
            status.error == board::pins::Error::kNone ? fw::Result::kOk : fw::Result::kInvalidArg;
        result.detail = store::packPinStatus(status);
        return;
    }
    if (cmd.verb == verb(StorageVerb::kSaveSn)) {
        saveSn(cmd, result);
        return;
    }
    if (cmd.verb == verb(StorageVerb::kSetPn)) {
        setPnCmd(cmd, result);
    } else if (cmd.verb == verb(StorageVerb::kSetHwRev)) {
        setHwRevCmd(cmd, result);
    } else {
        dispatchSetting(cmd, result);
    }
    if (fw::isOk(result.status)) {
        ctx().data.configRev.fetch_add(1U, std::memory_order_release);
    }
}

/** @brief 执行设置命令。 @param cmd: 已校验参数长度的命令。 @param[out] result: 命令结果。 @note 仅 kLink。 */
void StorageModule::dispatchSetting(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    // verb 来源为 uint8_t，与 StorageVerb 底层类型相同；未知动词由 default 拒绝。
    switch (static_cast<StorageVerb>(cmd.verb)) {
    case StorageVerb::kWhitelistAdd:
        editWhitelistCmd(cmd, true, result);
        break;
    case StorageVerb::kWhitelistDel:
        editWhitelistCmd(cmd, false, result);
        break;
    case StorageVerb::kSetPairNext:
        setPairNextCmd(cmd, result);
        break;
    case StorageVerb::kSetHeight:
        setHeightCmd(cmd, result);
        break;
    case StorageVerb::kSetSnPn:
        setSnPnCmd(cmd, result);
        return;
    case StorageVerb::kSetSpeakerTone: {
        if (cmd.argLen != 2U || cmd.args[0] >= SPK_LEVELS || cmd.args[1] >= 4U) {
            result.status = fw::Result::kInvalidArg;
            break;
        }
        // 与远程设置在同一执行器合并，避免整条旧快照覆盖新参数；以生效值为底（未显式设置时为喇叭回读值）。
        auto cfg = effectiveSpeaker();
        cfg.tones[cmd.args[0]] = cmd.args[1];
        result.status = saveSpeaker(cfg) ? fw::Result::kOk : fw::Result::kIoError;
        break;
    }
    case StorageVerb::kSetSpeaker:
    case StorageVerb::kSetNetLost:
        if (cfgIfRevMismatch(cmd)) {
            result.status = fw::Result::kInvalidState;
            result.detail = kCfgConflictDetail;
            break;
        }
        result.status = applyAlarm(cmd);
        break;
    case StorageVerb::kSetMqttGroup:
        if (cfgIfRevMismatch(cmd)) {
            result.status = fw::Result::kInvalidState;
            result.detail = kCfgConflictDetail;
            break;
        }
        setMqttGroupCmd(cmd, result);
        break;
    case StorageVerb::kSetNtripGroup:
        setNtripGroupCmd(cmd, result);
        break;
    case StorageVerb::kSetNetEnable:
    case StorageVerb::kSetNetApn:
    case StorageVerb::kSetNetUser:
    case StorageVerb::kSetNetPass:
    case StorageVerb::kSetApnGroup:
        setNetCmd(cmd, result);
        break;
    default:
        result.status = fw::Result::kInvalidArg;
        break;
    }
}

void StorageModule::eraseForReset(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (cmd.argLen != 0U) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    if (!store::closeWritesForErase()) {
        result.status = fw::Result::kBusy;
        return;
    }
    // 写入门关闭后逐个清空用户命名空间，保留出厂数据和迁移状态。
    esp_err_t error = nvs_store_erase_user();
    if (error == ESP_OK) {
        const spk_params_t defaults = SPK_DEFAULTS;
        ctx().data.speakerParams.write(defaults);
    }
    if (error == ESP_OK && cmd.verb == kEraseFactory) {
        error = nvs_store_erase_factory();
    }
    result.detail = error;
    result.status = error == ESP_OK ? fw::Result::kOk : fw::Result::kIoError;
    if (error != ESP_OK) {
        FW_LOGE(fw::TraceCat::kStore, "Factory reset erase failed: %s", esp_err_to_name(error));
        store::reopenWrites();
    }
}
/** @brief 在 kLink 合并已校验补丁并一次保存。 @param cmd: 告警命令。 @retval 执行结果。 @note NVS 可阻塞。 */
fw::Result StorageModule::applyAlarm(const fw::Command &cmd) noexcept
{
    settings::AlarmPatch patch{};
    if (cmd.argLen != sizeof(patch)) {
        return fw::Result::kInvalidArg;
    }
    std::memcpy(&patch, cmd.args.data(), sizeof(patch));
    const bool netLost = cmd.verb == settings::kSetNetLost;
    const auto first = netLost ? settings::kNetLostEnable : settings::kSpkVolume;
    const size_t count = netLost ? 4U : patch.values.size();
    if (patch.mask == 0U || patch.mask >= (1U << count)) {
        return fw::Result::kInvalidArg;
    }
    auto net = ctx().data.netLostConfig.read();
    // 喇叭单字段写入以生效值为底合并（未显式设置时为喇叭回读值，alarm_protocol.md §4.5）。
    auto spk = effectiveSpeaker();
    std::array<uint16_t, settings::kSpeakerFields> values{
        spk.volume, spk.mute_s, spk.delay_s, spk.lost_volume, spk.lost_tone, spk.led, spk.vibrate};
    if (netLost) {
        values = {net.enable, net.thresholdS, net.beep, net.monitorMask};
    }
    const auto original = values;
    for (size_t i = 0; i < count; ++i) {
        if ((patch.mask & (1U << i)) == 0U) {
            continue;
        }
        const auto id = static_cast<settings::KeyId>(static_cast<size_t>(first) + i);
        settings::Domain domain{};
        settings::keyAt(id)->domain({}, false, domain);
        if (patch.values[i] < domain.minValue || patch.values[i] > domain.maxValue) {
            return fw::Result::kInvalidArg;
        }
        values[i] = patch.values[i];
    }
    if (original == values) {
        return fw::Result::kOk;
    }
    // 注册表已逐字段检查宽度；保留未开放的三档 tones。
    const auto byte = [&](settings::KeyId key) {
        const auto i = static_cast<size_t>(key) - static_cast<size_t>(first);
        return static_cast<uint8_t>(values[i]); // 已验证字节字段范围 0..255。
    };
    if (netLost) {
        net = {values[0] != 0U, values[1], values[2] != 0U, byte(settings::kNetLostMask)};
        if (!saveNetLost(net)) {
            return fw::Result::kIoError;
        }
    } else {
        spk.volume = byte(settings::kSpkVolume);
        spk.mute_s = values[1];
        spk.delay_s = byte(settings::kSpkDelay);
        spk.lost_volume = byte(settings::kSpkLostVolume);
        spk.lost_tone = byte(settings::kSpkLostTone);
        spk.led = byte(settings::kSpkLed);
        spk.vibrate = byte(settings::kSpkVibrate);
        if (!saveSpeaker(spk)) {
            return fw::Result::kIoError;
        }
    }
    cfgChanged(settings::cfgMeta(first).group, settings::cfgCaller(cmd));
    return fw::Result::kOk;
}

bool StorageModule::savePairPolicy(store::PairPolicy cfg) noexcept
{
    const auto &boot = ctx().bootConfig;
    const store::WriteGuard guard;
    if (!boot.userNvsReady || boot.safeDefaults || !guard.active()) {
        return false;
    }
    const auto raw = std::bit_cast<std::array<uint8_t, sizeof(store::PairPolicyRecord)>>(
        store::PairPolicyRecord::encode(cfg));
    if (store::writeBlob(store::kPairPolicyKey, raw) != ESP_OK) {
        return false;
    }
    ctx().data.pairPolicy.write(cfg);
    return true;
}

spk_params_t StorageModule::effectiveSpeaker() noexcept
{
    const auto &data = ctx().data;
    return speaker_status::effectiveParams(
        data.speakerParamsExplicit.load(std::memory_order_acquire), data.speakerParams.read(),
        data.speakerStatus.read());
}

bool StorageModule::saveSpeaker(const spk_params_t &cfg) noexcept
{
    const auto &boot = ctx().bootConfig;
    const store::WriteGuard guard;
    store::SpeakerRecord rec{};
    if (!boot.userNvsReady || boot.safeDefaults || !guard.active() ||
        spk_encode_params(&cfg, rec.payload.data(), rec.payload.size()) == 0U) {
        return false;
    }
    const auto raw = std::bit_cast<std::array<uint8_t, sizeof(rec)>>(rec);
    if (store::writeBlob(store::kSpeakerKey, raw) != ESP_OK) {
        return false;
    }
    ctx().data.speakerParams.write(cfg);
    ctx().data.speakerParamsExplicit.store(true, std::memory_order_release);
    return true;
}

bool StorageModule::saveNetLost(store::NetLostConfig cfg) noexcept
{
    const auto &boot = ctx().bootConfig;
    const store::WriteGuard guard;
    if (!cfg.valid() || !boot.userNvsReady || boot.safeDefaults || !guard.active()) {
        return false;
    }
    const auto raw = std::bit_cast<std::array<uint8_t, sizeof(store::NetLostRecord)>>(
        store::NetLostRecord::encode(cfg));
    if (store::writeBlob(store::kNetLostKey, raw) != ESP_OK) {
        return false;
    }
    ctx().data.netLostConfig.write(cfg);
    return true;
}

} // namespace app
