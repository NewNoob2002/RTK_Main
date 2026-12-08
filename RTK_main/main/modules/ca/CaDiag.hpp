// CA 只读采样诊断：仅 ESP 平台的 DEV 控制台档位编译，其余档位与主机测试为空实现。
// 数据由 httpd / BT 作业任务 / 校验路径写入，经 `sys tasks` 读出，不新增通道。
#pragma once

#include <cstdint>

#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif

#if defined(ESP_PLATFORM) && defined(CONFIG_RTK_CONSOLE_PROFILE_DEV)
#define RTK_CA_DIAG
#include <atomic>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace app::ca::diag {
inline constexpr uint32_t kUnset = UINT32_MAX;

/** @brief 各采样点的最小值/最近值；单写者字，读者仅控制台，宽松序即可。 */
struct Samples {
    std::atomic<uint32_t> workerStackFree{kUnset};     ///< BT 作业任务栈剩余最小值（B）
    std::atomic<uint32_t> mqttWorkerStackFree{kUnset}; ///< MQTT CA3 作业任务栈剩余最小值（B）
    std::atomic<uint32_t> httpdStackFree{kUnset};  ///< httpd 完成 CA 上传处理后的栈剩余最小值（B）
    std::atomic<uint32_t> parseHeapBefore{kUnset}; ///< 最近一次解析前内部堆空闲（B）
    std::atomic<uint32_t> parseHeapAfter{kUnset};  ///< 最近一次解析后内部堆空闲（B）
    std::atomic<uint32_t> parseHeapPeak{0};        ///< 单次解析内部堆占用峰值估计的最大值（B）
};

inline constinit Samples s_samples{};

/** @brief 记录当前任务栈剩余的历史最小值。 @param slot: 目标采样槽。 @note 任意任务。 */
inline void noteStack(std::atomic<uint32_t> &slot) noexcept
{
    const auto free = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    auto old = slot.load(std::memory_order_relaxed);
    while (free < old && !slot.compare_exchange_weak(old, free, std::memory_order_relaxed)) {
    }
}

/** @brief 解析前后的内部堆采样，以解析前空闲量减全局最低水位作峰值上界的保守估计。 */
class HeapProbe {
public:
    /** @brief 记录解析前的内部堆空闲。 @note 任意非 ISR 任务。 */
    HeapProbe() noexcept : before_(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)) {}
    HeapProbe(const HeapProbe &) = delete;
    HeapProbe &operator=(const HeapProbe &) = delete;
    /** @brief 记录解析后的空闲与峰值估计；最低水位可能来自本次解析之前或其他任务。
     * @note 任意非 ISR 任务。 */
    ~HeapProbe()
    {
        const auto after = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        const auto low =
            static_cast<uint32_t>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        s_samples.parseHeapBefore.store(before_, std::memory_order_relaxed);
        s_samples.parseHeapAfter.store(after, std::memory_order_relaxed);
        const uint32_t peak = before_ > low ? before_ - low : 0U;
        auto old = s_samples.parseHeapPeak.load(std::memory_order_relaxed);
        while (peak > old && !s_samples.parseHeapPeak.compare_exchange_weak(
                                 old, peak, std::memory_order_relaxed)) {
        }
    }

private:
    uint32_t before_;
};
} // namespace app::ca::diag
#endif
