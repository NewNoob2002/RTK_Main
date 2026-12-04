// MQTT 设置的独立 NVS 记录。启动期单线程读取，kLink 存储命令可等待 NVS；无堆分配。
#include "modules/storage/StorageModule.hpp"

#include <bit>
#include <cstring>

#include "AppContext.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "settings/Registry.hpp"

namespace app {
namespace {

struct MqttRecord final {
    std::array<char, 64U> host{};
    std::array<char, 64U> pass{};
    std::array<uint8_t, 2U> port{};
    std::array<uint8_t, 2U> interval{};
    uint8_t flags = 0U;
    uint8_t enable = 0U;
};
constexpr size_t kMqttRecordBytes = 134U;
static_assert(sizeof(MqttRecord) == kMqttRecordBytes);
// mqtt_v1 的 TLS 字节原值为 0/1，沿用 bit0，bit1 保存 CA 选择。
constexpr uint8_t kTlsFlag = 1U;
constexpr uint8_t kCaCustomFlag = 1U << 1U;
constexpr uint8_t kKnownFlags = kTlsFlag | kCaCustomFlag;

constexpr fw::StoreKey kRecordKey{.ns = "rtk",
                                  .key = "mqtt_v1",
                                  .type = fw::StoreType::kBlob,
                                  .maxSize = sizeof(MqttRecord),
                                  .help = "MQTT settings"};

/** @brief 保存一次完整记录。 @param cfg: 新配置。 @retval ESP_OK 或 NVS 错误。 @note kLink，可等待 NVS。 */
esp_err_t save(const mqtt::Config &cfg) noexcept
{
    // 两个标志位都在一个字节内。
    const auto flags =
        static_cast<uint8_t>((cfg.tls ? kTlsFlag : 0U) | (cfg.caCustom ? kCaCustomFlag : 0U));
    const MqttRecord record{
        cfg.host,
        cfg.pass,
        {static_cast<uint8_t>(cfg.port & 255U), static_cast<uint8_t>(cfg.port >> 8U)},
        {static_cast<uint8_t>(cfg.interval & 255U), static_cast<uint8_t>(cfg.interval >> 8U)},
        flags,
        static_cast<uint8_t>(cfg.enable)};
    return store::writeBlob(kRecordKey, std::bit_cast<std::array<uint8_t, sizeof(record)>>(record));
}

/** @brief 校验 NVS 恢复的 AT 字段。 @param id: 注册键。 @param value: 含结尾 NUL 的记录字段。 @retval 可安全使用。 @note 纯函数。 */
bool validField(settings::KeyId id, const std::array<char, 64U> &value) noexcept
{
    const auto *spec = settings::keyAt(id);
    return value.back() == '\0' && spec != nullptr &&
           settings::validRegisteredText(*spec, value.data());
}

} // namespace

/** @brief 加载 MQTT 组记录，缺失或损坏时保留默认值。 @note 启动任务，可等待 NVS。 */
void StorageModule::loadMqttConfig() noexcept
{
    if (!ctx().data.netConfig.read().available || !ctx().bootConfig.userNvsReady ||
        ctx().bootConfig.safeDefaults) {
        return;
    }
    std::array<uint8_t, sizeof(MqttRecord)> raw{};
    size_t used = 0U;
    if (store::readBlob(kRecordKey, raw, used) != ESP_OK || used != raw.size()) {
        return;
    }
    const auto r = std::bit_cast<MqttRecord>(raw);
    // 两个 uint8_t 分别是低字节和高字节，拼接后完整落在 uint16_t 内。
    const auto port = static_cast<uint16_t>(r.port[0] | (r.port[1] << 8U));
    const auto interval = static_cast<uint16_t>(r.interval[0] | (r.interval[1] << 8U));
    if ((r.flags & kKnownFlags) != r.flags || r.enable > 1U || port == 0U || interval == 0U ||
        interval > mqtt::kMaxIntervalS || !validField(settings::KeyId::kMqttHost, r.host) ||
        !validField(settings::KeyId::kMqttPass, r.pass)) {
        return;
    }
    ctx().data.mqttConfig.write({.host = r.host,
                                 .pass = r.pass,
                                 .port = port,
                                 .interval = interval,
                                 .tls = (r.flags & kTlsFlag) != 0U,
                                 .enable = r.enable != 0U,
                                 .caCustom = (r.flags & kCaCustomFlag) != 0U});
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
    const auto patch = data.mqttPatch.read();
    if (token == 0U || token != patch.token ||
        token != data.ntripToken.load(std::memory_order_acquire)) {
        result.status = fw::Result::kTimeout;
        return;
    }
    auto cfg = data.mqttConfig.read();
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
    result.status = fw::Result::kIoError;
    if (save(cfg) == ESP_OK) {
        data.mqttConfig.write(cfg);
        result.status = fw::Result::kOk;
    }
}

} // namespace app
