// 验证 ExternalSpeak 发声期间电池冻结、停响冷却窗、未知初值透传与时间回绕。
// 单线程主机测试，串行驱动独立状态实例。
#include "PowerFilter.h"

#include <assert.h>
#include <stddef.h>

/**
 * @brief 构造测试用电源采样
 * @param on_mv: U3 检测电压（mV）
 * @param battery_mv: 电池电压（mV）
 * @param battery_pct: 电量百分比
 * @param usb_present: USB 在位标志
 * @param charging: 充电标志
 * @retval 构造好的电源状态
 */
static power_status_t make_sample(int on_mv, int battery_mv, uint8_t battery_pct, bool usb_present,
                                  bool charging)
{
    const power_status_t s = {
        .on_mv = on_mv,
        .battery_mv = battery_mv,
        .battery_pct = battery_pct,
        .usb_present = usb_present,
        .charging = charging,
    };
    return s;
}

/** @brief 验证静音透传、鸣响冻结 VBAT 但刷新 USB/充电/ON_OFF、以及停响 3.5 s 冷却边界。 */
static void test_freeze_and_cooldown(void)
{
    power_filter_t filter = {0};
    power_filter_init(&filter, make_sample(4100, 3940, 80U, false, false));

    // 静音正常更新。
    power_status_t out =
        power_filter_update(&filter, 100U, false, make_sample(4090, 3860, 70U, false, false));
    assert(out.battery_mv == 3860 && out.battery_pct == 70U && out.on_mv == 4090);

    // 鸣响/提示音发声期间：模拟功放拉低 VBAT 至 3500 mV (20%)，同时插入 USB 开始充电。
    // 电池电压与百分比保持空闲读数，on_mv/usb_present/charging 立即更新。
    out = power_filter_update(&filter, 1000U, true, make_sample(4150, 3500, 20U, true, true));
    assert(out.battery_mv == 3860 && out.battery_pct == 70U);
    assert(out.on_mv == 4150 && out.usb_present && out.charging);

    // 模拟鸣响期间 DBG1 TELEMETRY_GET 触发多次采样：不得污染冻结态。
    out = power_filter_update(&filter, 1050U, true, make_sample(4140, 3420, 8U, true, true));
    assert(out.battery_mv == 3860 && out.battery_pct == 70U && out.on_mv == 4140);

    // 停响后 3499 ms 仍在冷却窗内（以最后一次发声时刻 1050 ms 起算）：继续冻结。
    out = power_filter_update(&filter, 1050U + POWER_FILTER_COOLDOWN_MS - 1U, false,
                              make_sample(4050, 3600, 30U, false, false));
    assert(out.battery_mv == 3860 && out.battery_pct == 70U);
    assert(out.on_mv == 4050 && !out.usb_present && !out.charging);

    // 满 3500 ms 冷却到期：解冻并采用新读数。
    out = power_filter_update(&filter, 1050U + POWER_FILTER_COOLDOWN_MS, false,
                              make_sample(4040, 3840, 68U, false, false));
    assert(out.battery_mv == 3840 && out.battery_pct == 68U && out.on_mv == 4040);

    // 冷却期内再次发声应重新续期。
    out = power_filter_update(&filter, 5000U, true, make_sample(4000, 3400, 6U, false, false));
    assert(out.battery_mv == 3840 && out.battery_pct == 68U);
    out = power_filter_update(&filter, 6000U, false, make_sample(4000, 3500, 16U, false, false));
    assert(out.battery_mv == 3840 && out.battery_pct == 68U);
    out = power_filter_update(&filter, 6500U, true, make_sample(4000, 3450, 11U, false, false));
    assert(out.battery_mv == 3840 && out.battery_pct == 68U);
    out = power_filter_update(&filter, 6500U + POWER_FILTER_COOLDOWN_MS - 1U, false,
                              make_sample(4000, 3550, 21U, false, false));
    assert(out.battery_mv == 3840 && out.battery_pct == 68U);
    out = power_filter_update(&filter, 6500U + POWER_FILTER_COOLDOWN_MS, false,
                              make_sample(4000, 3830, 67U, false, false));
    assert(out.battery_mv == 3830 && out.battery_pct == 67U);
}

/** @brief 验证未知初值不锁死、未显式初始化兜底及空指针安全。 */
static void test_unknown_and_init_guards(void)
{
    power_filter_t filter = {0};
    power_filter_init(&filter, make_sample(4000, -1, POWER_BATTERY_UNKNOWN, false, false));
    // 初值未知时即便正在发声也接受首个有效采样，避免一直停在 UNKNOWN。
    power_status_t out =
        power_filter_update(&filter, 100U, true, make_sample(4000, 3750, 60U, false, false));
    assert(out.battery_mv == 3750 && out.battery_pct == 60U);
    // 拿到有效读数后，继续发声期间冻结。
    out = power_filter_update(&filter, 200U, true, make_sample(4000, 3400, 6U, false, false));
    assert(out.battery_mv == 3750 && out.battery_pct == 60U);

    // 未调用 init 时首次 update 自动初始化。
    power_filter_t uninit = {0};
    out = power_filter_update(&uninit, 0U, true, make_sample(4100, 3900, 75U, false, false));
    assert(out.battery_mv == 3900 && out.battery_pct == 75U);

    // NULL 指针兜底透传。
    power_filter_init(NULL, make_sample(0, 0, 0U, false, false));
    out = power_filter_update(NULL, 0U, true, make_sample(4100, 3700, 53U, true, false));
    assert(out.battery_mv == 3700 && out.battery_pct == 53U && out.usb_present);
}

/** @brief 验证冷却计时跨越 uint32_t 回绕。 */
static void test_wrap(void)
{
    power_filter_t filter = {0};
    power_filter_init(&filter, make_sample(4100, 3940, 80U, false, false));
    const uint32_t t0 = UINT32_MAX - 500U;
    power_status_t out =
        power_filter_update(&filter, t0, true, make_sample(4100, 3450, 11U, false, false));
    assert(out.battery_mv == 3940 && out.battery_pct == 80U);
    out = power_filter_update(&filter, t0 + POWER_FILTER_COOLDOWN_MS - 1U, false,
                              make_sample(4100, 3500, 16U, false, false));
    assert(out.battery_mv == 3940 && out.battery_pct == 80U);
    out = power_filter_update(&filter, t0 + POWER_FILTER_COOLDOWN_MS, false,
                              make_sample(4100, 3920, 77U, false, false));
    assert(out.battery_mv == 3920 && out.battery_pct == 77U);
}

/** @brief 执行全部主机用例 @retval 0 全部通过 */
int main(void)
{
    test_freeze_and_cooldown();
    test_unknown_and_init_guards();
    test_wrap();
    return 0;
}
