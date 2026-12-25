// 启动早期配置与失败计数，启动任务写入，放行后供模块和控制台读取。
#pragma once

#include <cstdint>

#include "esp_err.h"

namespace app {

struct AppContext;

/** 启动加载结果，零初始化便于 AppContext 放入 .bss。 */
struct StoreLoadCounts {
    uint32_t saved = 0U;
    uint32_t defaults = 0U;
    uint32_t failed = 0U;
};

/** 早期配置快照，启动结束后只读。 */
struct BootConfig {
    uint32_t traceMask = 0U;
    uint32_t hexMask = 0U;
    uint32_t logLevels = 0U;
    uint32_t gnssBaud = 0U; // 0 代表未配置用户波特率，启动后切到 RTK_GNSS_TARGET_BAUD。
    StoreLoadCounts debugCounts{};
    StoreLoadCounts baudCounts{};
    uint16_t reportSeconds = 0U;
    uint8_t previousFailures = 0U;
    bool safeDefaults = false;
    bool userNvsReady = false;
    esp_err_t nvsStatus = ESP_OK; // 初始化步骤记录，板型识别与电源保持之后使用。
    bool newerLayout = false;     // 检测到高于当前固件支持的 cfg 布局版本，禁止破坏性删改未知记录
    bool netEnable = false;       // net.enable 已确认的启动值
};

/** @brief 记录本次启动并应用早期配置。
 * @param app: 当前应用上下文。 @param nvsStatus: NVS 初始化结果。
 * @note 在启动迁移之后调用，可阻塞，非 ISR。 */
void loadEarlyConfig(AppContext &app, esp_err_t nvsStatus) noexcept;

/**
 * @brief 连续运行达到配置时长后标记本次启动稳定，保留故障复位结算使用的计数。
 * @param nowMs: 当前单调时钟毫秒值（rtos::nowMs）。
 * @note 仅 kLink 调用，写 NVS 时可阻塞，非 ISR。恢复模式不标记稳定。
 */
void pollBootStable(uint32_t nowMs) noexcept;

/**
 * @brief 充电待机确认按键唤醒后保留失败计数，避免软件复位退出恢复档。
 * @note 仅 kLink 的电源模块在取得重启权后调用，可阻塞，非 ISR。
 */
void prepareBootGuardStandbyWake() noexcept;

} // namespace app
