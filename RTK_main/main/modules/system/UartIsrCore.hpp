// 在 core1 上安装 UART 驱动，使 UART 中断分配到 core1，远离 core0 上的蓝牙/Wi-Fi 长临界区。
// 线程：仅启动期单线程调用，阻塞等待临时安装任务完成；非 ISR 安全。
// 堆档位：启动期一次性（临时任务 3 KiB 栈在自删除后由 Idle 回收，无常驻 DRAM 占用）。
#pragma once

#include "driver/uart.h"

#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif

namespace app::uart_core {

#if defined(ESP_PLATFORM) && !defined(CONFIG_FREERTOS_UNICORE)
namespace detail {

constexpr BaseType_t kUartIsrCore = 1;
constexpr uint32_t kInstallTaskStackBytes = 3072U;
constexpr UBaseType_t kInstallTaskPriority = 20U;

struct InstallReq {
    uart_port_t port{UART_NUM_0};
    int rx{0};
    int tx{0};
    int qlen{0};
    QueueHandle_t *queue{nullptr};
    int flags{0};
    esp_err_t result{ESP_FAIL};
    SemaphoreHandle_t done{nullptr};
};

/**
 * @brief 在目标核上执行 uart_driver_install 并通知调用方后自删除。
 * @param arg: 指向调用方栈上 InstallReq 的指针，调用方阻塞等待 done 信号量期间保持有效。
 * @note 仅由 installOnCore1 启动的临时核心绑定任务执行，非 ISR 安全。
 */
inline void installTask(void *arg) noexcept
{
    // installOnCore1 在 xSemaphoreTake(done) 返回前保持 req 生命周期，恢复原始类型安全。
    auto *req = static_cast<InstallReq *>(arg);
    req->result =
        uart_driver_install(req->port, req->rx, req->tx, req->qlen, req->queue, req->flags);
    (void)xSemaphoreGive(req->done);
    vTaskDelete(nullptr);
}

} // namespace detail
#endif

/**
 * @brief 在 core1 执行 uart_driver_install，确保 UART 中断绑定到 core1；单核或主机直接安装。
 * @param port: 待安装的 UART 端口号。
 * @param rx: RX 环形缓冲区大小（字节）。
 * @param tx: TX 环形缓冲区大小（字节）。
 * @param qlen: 驱动事件队列深度。
 * @param queue: 可选驱动事件队列输出句柄指针。
 * @param flags: 透传给 esp_intr_alloc 的中断标志（如 ESP_INTR_FLAG_IRAM）。
 * @retval ESP_OK 驱动安装成功。
 * @retval ESP_ERR_NO_MEM 临时任务创建失败或信号量创建失败。
 * @retval 其他 uart_driver_install 返回的 IDF 错误码。
 * @note 仅启动期单线程调用，阻塞；非 ISR 安全。
 */
[[nodiscard]] inline esp_err_t installOnCore1(uart_port_t port, int rx, int tx, int qlen,
                                              QueueHandle_t *queue, int flags) noexcept
{
#if !defined(ESP_PLATFORM) || defined(CONFIG_FREERTOS_UNICORE)
    return uart_driver_install(port, rx, tx, qlen, queue, flags);
#else
    if (xPortGetCoreID() == detail::kUartIsrCore) {
        return uart_driver_install(port, rx, tx, qlen, queue, flags);
    }
    StaticSemaphore_t sem{};
    const SemaphoreHandle_t done = xSemaphoreCreateBinaryStatic(&sem);
    if (done == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    detail::InstallReq req{port, rx, tx, qlen, queue, flags, ESP_FAIL, done};
    // 临时安装任务显式绑 core1，使 esp_intr_alloc 在 core1 分配 UART ISR，避免 core0 射频临界区阻塞。
    if (xTaskCreatePinnedToCore(&detail::installTask, "uart_inst", detail::kInstallTaskStackBytes,
                                &req, detail::kInstallTaskPriority, nullptr,
                                detail::kUartIsrCore) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    (void)xSemaphoreTake(req.done, portMAX_DELAY);
    return req.result;
#endif
}

} // namespace app::uart_core
