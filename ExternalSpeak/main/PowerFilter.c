// ExternalSpeak 发声期间电池采样冻结与停响冷却滤波器实现。
// 无平台依赖，不分配堆；由调用者串行驱动。
#include "PowerFilter.h"

#include <stddef.h>

void power_filter_init(power_filter_t *filter, power_status_t initial)
{
    if (filter == NULL) {
        return;
    }
    filter->status = initial;
    filter->last_active_ms = 0U;
    filter->initialized = true;
    filter->cooldown_active = false;
}

power_status_t power_filter_update(power_filter_t *filter, uint32_t now, bool audio_active,
                                   power_status_t sample)
{
    if (filter == NULL) {
        return sample;
    }
    if (!filter->initialized) {
        power_filter_init(filter, sample);
        return filter->status;
    }
    bool freeze = false;
    if (audio_active) {
        filter->last_active_ms = now;
        filter->cooldown_active = true;
        freeze = true;
    } else if (filter->cooldown_active) {
        if ((uint32_t)(now - filter->last_active_ms) < POWER_FILTER_COOLDOWN_MS) {
            freeze = true;
        } else {
            filter->cooldown_active = false;
        }
    }
    if (freeze && filter->status.battery_pct != POWER_BATTERY_UNKNOWN) {
        filter->status.on_mv = sample.on_mv;
        filter->status.usb_present = sample.usb_present;
        filter->status.charging = sample.charging;
    } else {
        filter->status = sample;
    }
    return filter->status;
}
