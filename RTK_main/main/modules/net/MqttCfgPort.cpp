// G6-2 配置端口：把 kNet 的 cfg.* 读写与 dev.cfg 事件接到设置服务、存储邮箱和配对策略快照。
#include "modules/net/MqttCfg.hpp"

#include "AppContext.hpp"
#include "modules/storage/StorageModule.hpp"
#include "settings/Registry.hpp"

namespace app::mqtt {
namespace {

/** @brief 读取设置快照；gnss.out.* 走动态输出目录并按枚举整数（毫秒）返回。 @param ctx: AppContext。 @param id: 键编号。 @param[out] out: 值。 @retval 可读。 */
bool getSetting(void *ctx, settings::KeyId id, settings::Value &out) noexcept
{
    const auto &service = static_cast<AppContext *>(ctx)->settings;
    if (settings::isLegacyGnssOutput(id)) {
        const auto *spec = settings::keyAt(id);
        if (spec == nullptr || !service.get(spec->name, out)) {
            return false;
        }
        out.kind = settings::ValueKind::kInt;
        return true;
    }
    return service.get(id, out);
}

/** @brief 查询设置取值域；gnss.out.* 走动态输出目录与 cfg.get 保持同一单位与枚举。 @param ctx: AppContext。 @param id: 键编号。 @param[out] out: 域。 @retval 已找到键。 */
bool getDomain(void *ctx, settings::KeyId id, settings::Domain &out) noexcept
{
    const auto &service = static_cast<AppContext *>(ctx)->settings;
    if (settings::isLegacyGnssOutput(id)) {
        const auto *spec = settings::keyAt(id);
        return spec != nullptr && service.domain(spec->name, out);
    }
    return service.domain(id, out);
}

/** @brief 读取配对策略虚拟只读键。 @param ctx: AppContext。 @param[out] phone: 0x44 配对确认。 @param[out] factory: 工厂旁路。 @retval 读取成功。 */
bool getPairPolicy(void *ctx, bool &phone, bool &factory) noexcept
{
    const auto policy = static_cast<AppContext *>(ctx)->data.pairPolicy.read();
    phone = policy.phone0x44Confirm;
    factory = policy.factoryBypass;
    return true;
}

/** @brief 读取跨重启配置序号。 @param ctx: AppContext。 @retval 当前 cfg_rev。 */
uint32_t getCfgRev(void *ctx) noexcept
{
    return static_cast<AppContext *>(ctx)->storage.cfgRev();
}

/** @brief 读取承载组候选快照。 @param ctx: AppContext。 @param[out] generation: 候选代次。 @param[out] out: MQTT 候选配置。 @param[out] netChanged: net.* 是否变化。 @param[out] mqttChanged: mqtt.* 是否变化。 @retval 存在候选。 */
bool getBearerCandidate(void *ctx, uint32_t &generation, mqtt::Config &out, bool &netChanged,
                        bool &mqttChanged) noexcept
{
    const auto candidate = static_cast<AppContext *>(ctx)->data.bearerCandidate.read();
    if (!candidate.valid || candidate.generation == 0U) {
        return false;
    }
    generation = candidate.generation;
    out = candidate.mqtt;
    netChanged = candidate.netChanged;
    mqttChanged = candidate.mqttChanged;
    return true;
}

/** @brief 投递承载组候选提交/回滚作业。 @param ctx: AppContext。 @param work: 作业。 @retval 已占用交接槽。 */
bool settleBearer(void *ctx, mqtt::BearerWork &work) noexcept
{
    return static_cast<AppContext *>(ctx)->storage.postBearerWork(work);
}

/** @brief 投递一条 cfg.set 到 kLink。 @param ctx: AppContext。 @param work: 作业。 @retval 已占用交接槽。 */
bool postCfg(void *ctx, CfgWork &work) noexcept
{
    return static_cast<AppContext *>(ctx)->storage.postCfgWork(work);
}

/** @brief 窥视 dev.cfg 邮箱队首。 @param ctx: AppContext。 @param[out] out: 事件。 @retval 队列非空。 */
bool peekCfg(void *ctx, CfgEvent &out) noexcept
{
    return static_cast<AppContext *>(ctx)->storage.peekCfgEvent(out);
}

/** @brief 确认已发布的 dev.cfg 事件。 @param ctx: AppContext。 @param seq: 事件序号。 */
void ackCfg(void *ctx, uint32_t seq) noexcept
{
    static_cast<AppContext *>(ctx)->storage.ackCfgEvent(seq);
}

} // namespace

CfgPort cfgPort() noexcept
{
    auto *ctx = &appContext();
    return {.ctx = ctx,
            .post = &postCfg,
            .get = &getSetting,
            .domain = &getDomain,
            .pairPolicy = &getPairPolicy,
            .cfgRev = &getCfgRev,
            .bearerConfig = &getBearerCandidate,
            .settleBearer = &settleBearer,
            .peekEvent = &peekCfg,
            .ackEvent = &ackCfg};
}

} // namespace app::mqtt
