// MQTT 设置的独立 NVS 记录。启动期单线程读取，kLink 存储命令可等待 NVS；无堆分配。
#include "modules/storage/StorageModule.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

#include "AppContext.hpp"
#include "modules/net/StagedApply.hpp"
#include "modules/storage/CfgRecords.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "settings/MqttKeys.hpp"
#include "settings/Registry.hpp"

namespace app {
namespace {

struct LegacyMqttRecord final {
    std::array<char, 64U> host{};
    std::array<char, 64U> pass{};
    std::array<uint8_t, 2U> port{};
    std::array<uint8_t, 2U> interval{};
    uint8_t flags = 0U;
    uint8_t enable = 0U;
    std::array<char, 16U> clientId{};
    std::array<char, 16U> user{};
};
static_assert(sizeof(LegacyMqttRecord) == store::kMqttLegacyBytes);

struct MqttRecord final {
    std::array<char, 64U> host{};
    std::array<char, 64U> pass{};
    std::array<uint8_t, 2U> port{};
    std::array<uint8_t, 2U> interval{};
    uint8_t flags = 0U;
    uint8_t enable = 0U;
    mqtt::Identity clientId{};
    mqtt::Identity user{};
};
static_assert(sizeof(MqttRecord) == store::kMqttRecordBytes);
// mqtt_v1 的 TLS 字节原值为 0/1，沿用 bit0，bit1 保存 CA 选择；旧版 bit2（tb）读取迁移时忽略。
constexpr uint8_t kTlsFlag = 1U;
constexpr uint8_t kCaCustomFlag = 1U << 1U;
constexpr uint8_t kLegacyTbFlag = 1U << 2U;
constexpr uint8_t kKnownFlags = kTlsFlag | kCaCustomFlag;
constexpr uint8_t kLegacyKnownFlags = kKnownFlags | kLegacyTbFlag;

/** @brief 本地 MQTT 组提交的大对象草稿区。 @note 仅 kLink 命令顺序使用、不可重入；G6-5 HIL 实测 setMqttGroupCmd 帧 960 B 叠加 cfg_rev NVS 写后 kLink 余栈仅 144 B，故移出栈。 */
struct MqttGroupScratch {
    MqttPatch patch{};
    mqtt::Config previous{};
    mqtt::Config cfg{};
};
constinit MqttGroupScratch s_mqtt_group{};

/** @brief 保存一次完整记录。 @param key: NVS 记录键。 @param cfg: 新配置。 @retval ESP_OK 或 NVS 错误。 @note kLink，可等待 NVS。 */
esp_err_t saveTo(const fw::StoreKey &key, const mqtt::Config &cfg) noexcept
{
    const auto flags =
        static_cast<uint8_t>((cfg.tls ? kTlsFlag : 0U) | (cfg.caCustom ? kCaCustomFlag : 0U));
    const MqttRecord record{
        cfg.host,
        cfg.pass,
        {static_cast<uint8_t>(cfg.port & 255U), static_cast<uint8_t>(cfg.port >> 8U)},
        {static_cast<uint8_t>(cfg.interval & 255U), static_cast<uint8_t>(cfg.interval >> 8U)},
        flags,
        static_cast<uint8_t>(cfg.enable),
        cfg.clientId,
        cfg.user};
    // 记录与字节副本各 266 B，字节副本放静态区（仅 kLink 顺序调用），避免叠加 NVS 写时 kLink 栈见底。
    static constinit std::array<uint8_t, sizeof(MqttRecord)> raw{};
    std::memcpy(raw.data(), &record, sizeof(record));
    return store::writeBlob(key, raw);
}

esp_err_t save(const mqtt::Config &cfg) noexcept
{
    return saveTo(store::kMqttRecordKey, cfg);
}

/** @brief 校验 NVS 恢复的 AT 字段。 @param id: 注册键。 @param value: 含结尾 NUL 的记录字段。 @retval 可安全使用。 @note 纯函数。 */
template <size_t N> bool validField(settings::KeyId id, const std::array<char, N> &value) noexcept
{
    const auto *spec = settings::keyAt(id);
    return value.back() == '\0' && spec != nullptr &&
           settings::validRegisteredText(*spec, value.data());
}

/** @brief 校验身份记录的文本和零填充。 @param id: 注册键。 @param value: NVS 字段。 @retval 字段有效。 @note 纯函数。 */
template <size_t N>
[[nodiscard]] bool validIdentityField(settings::KeyId id, const std::array<char, N> &value) noexcept
{
    const auto end = std::ranges::find(value, '\0');
    return std::all_of(end, value.end(), [](char ch) { return ch == '\0'; }) &&
           validField(id, value);
}

/** @brief 将显式 SN 归一化为空。 @param value: 已校验且以 NUL 结尾的身份。 @param sn: 当前 SN。 @retval 归一化后的身份。 @note 纯函数。 */
[[nodiscard]] mqtt::Identity normalize(mqtt::Identity value, std::string_view sn) noexcept
{
    if (value.data() == sn) {
        value.fill('\0');
    }
    return value;
}

/** @brief 解析并应用一条 NVS 记录。 @param r: 新版或迁移后的记录。 @param flagMask: 允许的标志位。 @param sn: 本机 SN。 @param[out] cfg: 输出配置。 @retval true 记录有效并已应用。 @note 纯函数。 */
bool applyRecord(const MqttRecord &r, uint8_t flagMask, std::string_view sn,
                 mqtt::Config &cfg) noexcept
{
    // 两个 uint8_t 分别是低字节和高字节，拼接后完整落在 uint16_t 内。
    const auto port = static_cast<uint16_t>(r.port[0] | (r.port[1] << 8U));
    const auto interval = static_cast<uint16_t>(r.interval[0] | (r.interval[1] << 8U));
    if ((r.flags & flagMask) != r.flags || r.enable > 1U || port == 0U || interval == 0U ||
        interval > mqtt::kMaxIntervalS || !validField(settings::KeyId::kMqttHost, r.host) ||
        !validField(settings::KeyId::kMqttPass, r.pass)) {
        return false;
    }
    cfg.host = r.host;
    cfg.pass = r.pass;
    cfg.port = port;
    cfg.interval = interval;
    cfg.tls = (r.flags & kTlsFlag) != 0U;
    cfg.enable = r.enable != 0U;
    cfg.caCustom = (r.flags & kCaCustomFlag) != 0U;
    // 任一身份损坏时，两项均保留默认的 SN 回落。
    if (validIdentityField(settings::kMqttClientId, r.clientId) &&
        validIdentityField(settings::kMqttUser, r.user)) {
        cfg.clientId = normalize(r.clientId, sn);
        cfg.user = normalize(r.user, sn);
    }
    return true;
}

/** @brief 加载完整 MQTT 记录，兼容 166 B 旧格式平滑迁移，可区分瞬态存储错误。 @param key: NVS 记录键。 @param cfg: 待更新的默认配置。 @param sn: 本机 SN。 @param[out] ioError: 非空时，瞬态 NVS I/O 错误置 true。 @retval true 已加载且校验通过。 @note 启动任务，可等待 NVS。 */
bool loadRecordFrom(const fw::StoreKey &key, mqtt::Config &cfg, std::string_view sn,
                    bool *ioError = nullptr) noexcept
{
    if (ioError != nullptr) {
        *ioError = false;
    }
    std::array<uint8_t, sizeof(MqttRecord)> raw{};
    size_t used = 0U;
    const esp_err_t status = store::readBlob(key, raw, used);
    if (status != ESP_OK) {
        if (ioError != nullptr) {
            *ioError = status != ESP_ERR_NVS_NOT_FOUND && status != ESP_ERR_NVS_INVALID_LENGTH &&
                       status != ESP_ERR_NVS_TYPE_MISMATCH;
        }
        return false;
    }
    if (used == sizeof(MqttRecord)) {
        return applyRecord(std::bit_cast<MqttRecord>(raw), kKnownFlags, sn, cfg);
    }
    if (used == sizeof(LegacyMqttRecord)) {
        std::array<uint8_t, sizeof(LegacyMqttRecord)> legacyRaw{};
        std::copy_n(raw.begin(), legacyRaw.size(), legacyRaw.begin());
        const auto legacy = std::bit_cast<LegacyMqttRecord>(legacyRaw);
        MqttRecord upgraded{.host = legacy.host,
                            .pass = legacy.pass,
                            .port = legacy.port,
                            .interval = legacy.interval,
                            .flags = legacy.flags,
                            .enable = legacy.enable};
        if (validIdentityField(settings::kMqttClientId, legacy.clientId) &&
            validIdentityField(settings::kMqttUser, legacy.user)) {
            std::copy(legacy.clientId.begin(), legacy.clientId.end(), upgraded.clientId.begin());
            std::copy(legacy.user.begin(), legacy.user.end(), upgraded.user.begin());
        }
        return applyRecord(upgraded, kLegacyKnownFlags, sn, cfg);
    }
    return false;
}

/** @brief 加载正式 MQTT 配置记录。 @param cfg: 待更新的默认配置。 @param sn: 本机 SN。 @note 启动任务，可等待 NVS。 */
void loadRecord(mqtt::Config &cfg, std::string_view sn) noexcept
{
    static_cast<void>(loadRecordFrom(store::kMqttRecordKey, cfg, sn));
}

} // namespace

/** @brief 加载 MQTT 组记录，缺失或损坏时保留默认值。 @note 启动任务，可等待 NVS。 */
void StorageModule::loadMqttConfig() noexcept
{
    if (!ctx().data.netConfig.read().available || !ctx().bootConfig.userNvsReady ||
        ctx().bootConfig.safeDefaults) {
        return;
    }
    mqtt::Config cfg{};
    loadRecord(cfg, sn_.data());
    ctx().data.mqttConfig.write(cfg);
}

/** @brief 写入正式 MQTT 记录。 @param cfg: 完整配置。 @retval true 已提交。 @note kLink，可阻塞。 */
bool StorageModule::writeMqttRecord(const mqtt::Config &cfg) noexcept
{
    return save(cfg) == ESP_OK;
}

/** @brief 写入 `mqtt/cfg_new` 候选记录。 @param cfg: 完整候选配置。 @retval true 已提交。 @note kLink，可阻塞。 */
bool StorageModule::writeMqttCandidate(const mqtt::Config &cfg) noexcept
{
    return saveTo(store::kMqttCandidateKey, cfg) == ESP_OK;
}

/** @brief 读取 `mqtt/cfg_new` 候选记录，可区分缺键/无效与瞬态存储错误。 @param[out] out: 有效候选配置。 @param[out] ioError: 非空时，瞬态 NVS I/O 错误置 true。 @retval true 读取且校验通过。 @note 启动或 kLink，可阻塞。 */
bool StorageModule::loadMqttCandidate(mqtt::Config &out, bool *ioError) noexcept
{
    out = {};
    return loadRecordFrom(store::kMqttCandidateKey, out, sn_.data(), ioError);
}

/** @brief 清除 `mqtt/cfg_new` 候选记录。 @note kLink 或启动，可阻塞。 */
void StorageModule::clearMqttCandidate() noexcept
{
    static_cast<void>(store::eraseBlob(store::kMqttCandidateKey));
}

/** @brief 通知一次本地 MQTT 提交涉及的配置组。 @param storage: 存储模块。 @param previous: 提交前配置。 @param cfg: 提交后配置。 @param src: 来源。 */
void notifyMqttChanges(StorageModule &storage, const mqtt::Config &previous,
                       const mqtt::Config &cfg, settings::Caller src) noexcept
{
    const bool bearerChanged = cfg.host != previous.host || cfg.port != previous.port ||
                               cfg.tls != previous.tls || cfg.pass != previous.pass ||
                               cfg.clientId != previous.clientId || cfg.user != previous.user;
    const bool reportChanged = cfg.interval != previous.interval;
    // 一次成功提交只推进一次 cfg_rev，bearer 与 report 各发一条 dev.cfg。
    if (bearerChanged && reportChanged) {
        storage.cfgChanged(settings::CfgGroup::kBearer, settings::CfgGroup::kReport, src);
    } else if (bearerChanged) {
        storage.cfgChanged(settings::CfgGroup::kBearer, src);
    } else if (reportChanged) {
        storage.cfgChanged(settings::CfgGroup::kReport, src);
    }
}

/** @brief 合并配置补丁，NVS 提交成功后才发布。 @param cmd: 含令牌的命令。 @param result: 执行结果。 @note kLink，可等待 NVS。 */
void StorageModule::setMqttGroupCmd(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    auto &data = ctx().data;
    if (!ctx().bootConfig.userNvsReady || ctx().bootConfig.safeDefaults ||
        !data.netConfig.read().available || cmd.argLen != sizeof(uint32_t)) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    uint32_t token = 0U;
    std::memcpy(&token, cmd.args.data(), sizeof(token));
    const auto &patch = (s_mqtt_group.patch = data.mqttPatch.read());
    if (token == 0U || token != patch.token ||
        token != data.ntripToken.load(std::memory_order_acquire)) {
        result.status = fw::Result::kTimeout;
        return;
    }
    if ((patch.mask & kMqttBearerPatch) != 0U && mqtt::staged::anyBusy()) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto &previous = (s_mqtt_group.previous = data.mqttConfig.read());
    auto &cfg = (s_mqtt_group.cfg = previous);
    const auto &v = patch.value;
    if ((patch.mask & 1U) != 0U) {
        cfg.enable = v.enable;
    }
    if ((patch.mask & 2U) != 0U) {
        cfg.host = v.host;
    }
    if ((patch.mask & 4U) != 0U) {
        cfg.port = v.port;
    }
    if ((patch.mask & 8U) != 0U) {
        cfg.tls = v.tls;
    }
    if ((patch.mask & 16U) != 0U) {
        cfg.pass = v.pass;
    }
    if ((patch.mask & 32U) != 0U) {
        cfg.interval = v.interval;
    }
    if ((patch.mask & kMqttCaCustomPatch) != 0U) {
        cfg.caCustom = v.caCustom;
    }
    const auto sn = data.settingsSn.read();
    if ((patch.mask & kMqttClientIdPatch) != 0U) {
        cfg.clientId = normalize(v.clientId, sn.data());
    }
    if ((patch.mask & kMqttUserPatch) != 0U) {
        cfg.user = normalize(v.user, sn.data());
    }
    if (cfg != previous && (!clearStaleBearerCommit() || save(cfg) != ESP_OK)) {
        result.status = fw::Result::kIoError;
        return;
    }
    data.mqttConfig.write(cfg);
    const auto src = settings::cfgCaller(cmd);
    notifyMqttChanges(*this, previous, cfg, src);
    result.status = fw::Result::kOk;
}

} // namespace app
