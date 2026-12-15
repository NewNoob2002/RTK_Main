// 跨域配置序号独立于 Web 刷新计数。启动期恢复，kLink 与 kIo 在提交成功后记账。
#include "modules/storage/StorageModule.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "fw/Log.hpp"
#include "nvs.h"

namespace app {
namespace {
constexpr fw::StoreKey kCfgRevKey{.ns = NVS_STORE_SYS_NAMESPACE,
                                  .key = "cfg_rev",
                                  .type = fw::StoreType::kU32,
                                  .maxSize = sizeof(uint32_t),
                                  .help = "Configuration revision"};
} // namespace

/** @brief 启动时从系统用户域恢复序号。 @param ready: 用户 NVS 是否就绪。 @note 仅启动任务，可阻塞。 */
void StorageModule::loadCfgRev(bool ready) noexcept
{
    uint32_t revision{};
    if (ready) {
        const auto status = store::readValue(kCfgRevKey, revision);
        if (status != ESP_OK && status != ESP_ERR_NVS_NOT_FOUND) {
            FW_LOGW(fw::TraceCat::kStore, "cfg_rev read failed: %s", esp_err_to_name(status));
        }
    }
    cfg_retry_.store(false);
    cfg_rev_.store(revision);
}

void StorageModule::cfgChanged(settings::CfgGroup group, settings::Caller src) noexcept
{
    const uint32_t revision = cfg_rev_.fetch_add(1U) + 1U;
    saveCfgRev();
    if (cfg_hook_ != nullptr) {
        cfg_hook_(revision, group, src);
    }
}

/** @brief 保存当前序号，写失败后由 kLink 限频补写。 @note kIo、kLink 可并发，NVS 可阻塞。 */
void StorageModule::saveCfgRev() noexcept
{
    // 业务记录已经提交，序号写失败不能回滚它或重复通知。并发旧写若后完成，补写最新值。
    uint32_t target = cfgRev();
    for (;;) {
        const auto status = store::writeValue(kCfgRevKey, target);
        if (status != ESP_OK) {
            if (!cfg_retry_.exchange(true)) {
                FW_LOGE(fw::TraceCat::kStore, "cfg_rev save failed: %s", esp_err_to_name(status));
            }
            return;
        }
        cfg_retry_.store(false);
        const auto latest = cfgRev();
        if (target == latest) {
            return;
        }
        target = latest;
    }
}

} // namespace app
