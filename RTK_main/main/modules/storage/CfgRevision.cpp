// 跨域配置序号独立于 Web 刷新计数。启动期恢复，kLink 与 kIo 在提交成功后记账。
#include "modules/storage/StorageModule.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "fw/Log.hpp"
#include "freertos/FreeRTOS.h"
#include "nvs.h"

namespace app {
namespace {
constexpr fw::StoreKey kCfgRevKey{.ns = NVS_STORE_SYS_NAMESPACE,
                                  .key = "cfg_rev",
                                  .type = fw::StoreType::kU32,
                                  .maxSize = sizeof(uint32_t),
                                  .help = "Configuration revision"};
constinit portMUX_TYPE s_cfg_event_mux = portMUX_INITIALIZER_UNLOCKED;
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
    notifyCfg(revision, group, src);
    if (cfg_hook_ != nullptr) {
        cfg_hook_(revision, group, src);
    }
}

void StorageModule::cfgChanged(settings::CfgGroup first, settings::CfgGroup second,
                               settings::Caller src) noexcept
{
    if (first == second) {
        cfgChanged(first, src);
        return;
    }
    const uint32_t revision = cfg_rev_.fetch_add(1U) + 1U;
    saveCfgRev();
    notifyCfg(revision, first, src);
    notifyCfg(revision, second, src);
    if (cfg_hook_ != nullptr) {
        cfg_hook_(revision, first, src);
        cfg_hook_(revision, second, src);
    }
}

/** @brief 向 kNet 的 dev.cfg 邮箱追加一条事件。 @param revision: 同一提交的 cfg_rev。 @param group: 配置组。 @param src: 来源。 @note kIo/kLink，短临界区。 */
void StorageModule::notifyCfg(uint32_t revision, settings::CfgGroup group,
                              settings::Caller src) noexcept
{
    taskENTER_CRITICAL(&s_cfg_event_mux);
    if (cfg_event_count_ >= cfg_events_.size()) {
        // 环形下标在 cfg_events_ 大小范围内，窄化安全。
        cfg_event_head_ = static_cast<uint8_t>((cfg_event_head_ + 1U) % cfg_events_.size());
        --cfg_event_count_;
    }
    if (cfg_event_seq_ == 0U) {
        cfg_event_seq_ = 1U;
    }
    const size_t next = (cfg_event_head_ + cfg_event_count_) % cfg_events_.size();
    // next 由取模得到，必小于 cfg_events_ 大小，窄化安全。
    const uint8_t tail = static_cast<uint8_t>(next);
    cfg_events_[tail] = {.seq = cfg_event_seq_,
                         .cfgRev = revision,
                         .group = group,
                         .src = src,
                         .reason = mqtt::CfgApplyReason::kNone,
                         .hasApplied = false,
                         .applied = false};
    cfg_event_seq_ = cfg_event_seq_ == UINT32_MAX ? 1U : cfg_event_seq_ + 1U;
    ++cfg_event_count_;
    taskEXIT_CRITICAL(&s_cfg_event_mux);
}

/** @brief 追加一条带 applied/reason 的承载组结果事件。 @param revision: cfg_rev。 @param group: 组。 @param src: 来源。 @param applied: 是否提交成功。 @param reason: 失败原因。 @note kLink 或测试，短临界区。 */
void StorageModule::notifyCfgResult(uint32_t revision, settings::CfgGroup group,
                                    settings::Caller src, bool applied,
                                    mqtt::CfgApplyReason reason) noexcept
{
    taskENTER_CRITICAL(&s_cfg_event_mux);
    if (cfg_event_count_ >= cfg_events_.size()) {
        // 环形下标在 cfg_events_ 大小范围内，窄化安全。
        cfg_event_head_ = static_cast<uint8_t>((cfg_event_head_ + 1U) % cfg_events_.size());
        --cfg_event_count_;
    }
    if (cfg_event_seq_ == 0U) {
        cfg_event_seq_ = 1U;
    }
    const size_t next = (cfg_event_head_ + cfg_event_count_) % cfg_events_.size();
    // next 由取模得到，必小于 cfg_events_ 大小，窄化安全。
    const uint8_t tail = static_cast<uint8_t>(next);
    const auto wireReason =
        applied || reason != mqtt::CfgApplyReason::kNone ? reason : mqtt::CfgApplyReason::kAborted;
    cfg_events_[tail] = {.seq = cfg_event_seq_,
                         .cfgRev = revision,
                         .group = group,
                         .src = src,
                         .reason = wireReason,
                         .hasApplied = true,
                         .applied = applied};
    cfg_event_seq_ = cfg_event_seq_ == UINT32_MAX ? 1U : cfg_event_seq_ + 1U;
    ++cfg_event_count_;
    taskEXIT_CRITICAL(&s_cfg_event_mux);
}

bool StorageModule::peekCfgEvent(mqtt::CfgEvent &out) noexcept
{
    taskENTER_CRITICAL(&s_cfg_event_mux);
    const bool present = cfg_event_count_ != 0U;
    if (present) {
        out = cfg_events_[cfg_event_head_];
    }
    taskEXIT_CRITICAL(&s_cfg_event_mux);
    return present;
}

void StorageModule::ackCfgEvent(uint32_t seq) noexcept
{
    taskENTER_CRITICAL(&s_cfg_event_mux);
    if (cfg_event_count_ != 0U && cfg_events_[cfg_event_head_].seq == seq) {
        // 环形下标在 cfg_events_ 大小范围内，窄化安全。
        cfg_event_head_ = static_cast<uint8_t>((cfg_event_head_ + 1U) % cfg_events_.size());
        --cfg_event_count_;
    }
    taskEXIT_CRITICAL(&s_cfg_event_mux);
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
