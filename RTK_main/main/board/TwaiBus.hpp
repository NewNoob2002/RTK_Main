// ESP-IDF v6.1.1 esp_twai 总线驱动封装（ADR-0032）：静态发送槽池、静态接收队列与自动 bus-off 恢复。
// init/open/close 仅任务上下文调用；send/recv 仅单执行器任务调用、非阻塞、零堆分配；ISR 回调不阻塞不打印。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "fw/Atomic.hpp"
#include "n2k/Types.hpp"

#if defined(ESP_PLATFORM)
#include "esp_twai.h"
#include "esp_twai_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#endif

namespace app::board {

/** TWAI 总线错误状态摘要（跨任务快照用）。 */
enum class TwaiState : uint8_t {
    kClosed = 0U,
    kActive,
    kWarning,
    kPassive,
    kBusOff,
};

/** TWAI 驱动统计快照。 */
struct TwaiStats {
    TwaiState state = TwaiState::kClosed;
    uint32_t txOk = 0U;
    uint32_t txErr = 0U;
    uint32_t rxDrop = 0U;
    uint32_t busErrors = 0U;
    uint32_t busOffCount = 0U;
    uint32_t recoverAttempts = 0U;
};

/**
 * @brief 返回 TWAI 状态短名
 * @param state: 总线状态枚举
 * @retval 静态字符串
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr const char *twaiStateName(TwaiState state) noexcept
{
    switch (state) {
    case TwaiState::kClosed:
        return "closed";
    case TwaiState::kActive:
        return "active";
    case TwaiState::kWarning:
        return "warning";
    case TwaiState::kPassive:
        return "passive";
    case TwaiState::kBusOff:
        return "bus_off";
    default:
        return "unknown";
    }
}

/** ESP32 片上 TWAI 驱动（250 kbps，29 位扩展帧）；供 N2kBlock 托管，不分配运行期堆。 */
class TwaiBus final {
public:
    static constexpr uint32_t kN2kBitrate = 250000U;
    static constexpr size_t kTxQueueDepth = 16U;
    static constexpr size_t kTxSlots = 24U;
    static constexpr size_t kRxQueueDepth = 32U;

    constexpr TwaiBus() noexcept = default;
    ~TwaiBus() = default;
    TwaiBus(const TwaiBus &) = delete;
    TwaiBus &operator=(const TwaiBus &) = delete;
    TwaiBus(TwaiBus &&) = delete;
    TwaiBus &operator=(TwaiBus &&) = delete;

    /**
     * @brief 记录待打开的 TWAI 引脚配置（不触碰硬件）
     * @param txGpio: TWAI TX 引脚号
     * @param rxGpio: TWAI RX 引脚号
     * @note 仅启动期调用，不阻塞，非 ISR。
     */
    void configure(int txGpio, int rxGpio) noexcept
    {
        txGpio_ = txGpio;
        rxGpio_ = rxGpio;
    }

    /**
     * @brief 初始化并使能 TWAI 控制器（250 kbps，正常收发模式）
     * @retval true 已使能
     * @retval false 引脚非法、已打开或驱动初始化失败
     * @note 仅启动任务或单执行器调用，非 ISR。
     */
    [[nodiscard]] bool open() noexcept;

    /**
     * @brief 停用并销毁 TWAI 控制器与静态队列句柄
     * @note 仅停机或启动回滚调用，非 ISR。
     */
    void close() noexcept;

    /**
     * @brief 非阻塞发送一帧 29 位扩展 CAN 帧（使用内部静态发送槽池，保证帧内存存活至 on_tx_done）
     * @param id: 29 位扩展 CAN ID
     * @param len: 数据字节数（0..8）
     * @param buf: 数据指针
     * @retval true 已提交 TWAI 发送队列
     * @retval false 未打开、参数非法、总线关闭或发送槽满
     * @note 仅单执行器任务调用，不阻塞、不分配堆，非 ISR。
     */
    [[nodiscard]] bool send(uint32_t id, uint8_t len, const uint8_t *buf) noexcept;

    /**
     * @brief 非阻塞从静态接收队列取出一帧 29 位扩展 CAN 帧
     * @param[out] out: 输出帧
     * @retval true 成功取出一帧
     * @retval false 未打开或队列空
     * @note 仅单执行器任务调用，不阻塞、不分配堆，非 ISR。
     */
    [[nodiscard]] bool recv(n2k::CanFrame &out) noexcept;

    /**
     * @brief 检查并限频触发 bus-off 恢复（最短间隔 1000 ms）
     * @param nowMs: 当前单调毫秒时间
     * @note 仅执行器任务调用，不阻塞，非 ISR。
     */
    void pollRecovery(uint32_t nowMs) noexcept;

    /**
     * @brief 生成供 n2k::Stack 使用的底层操作表
     * @retval 指向本实例的 CanOps
     * @note 纯指针绑定，线程安全。
     */
    [[nodiscard]] n2k::CanOps ops() noexcept;

    /**
     * @brief 读取驱动统计与总线状态快照
     * @retval 统计快照
     * @note 跨任务无锁读取，非 ISR。
     */
    [[nodiscard]] TwaiStats stats() const noexcept;

    /**
     * @brief 查询是否处于已打开状态
     * @retval true 已打开
     * @retval false 已关闭
     * @note 纯查询。
     */
    [[nodiscard]] bool isOpen() const noexcept
    {
        return open_;
    }

    /**
     * @brief 执行片上 TWAI 自测回环验证（不经外部收发器，enable_self_test + enable_loopback）
     * @param txGpio: 测试用 TX 引脚
     * @param rxGpio: 测试用 RX 引脚
     * @param txFrame: 待发送的 29 位扩展帧
     * @param[out] rxFrame: 接收回环帧
     * @retval true 收发成功且 ID、长度与载荷逐字节一致
     * @retval false 参数非法、控制器忙、超时或载荷不一致
     * @note 仅控制台任务在实时 CAN 未运行时调用，可短时等待（≤200 ms），非 ISR。
     */
    [[nodiscard]] static bool runLoopbackSelfTest(int txGpio, int rxGpio,
                                                  const n2k::CanFrame &txFrame,
                                                  n2k::CanFrame &rxFrame) noexcept;

private:
#if defined(ESP_PLATFORM)
    struct TxSlot {
        twai_frame_t frame{};
        std::array<uint8_t, 8U> data{};
        std::atomic<bool> inUse{false};
    };
    static_assert(fw::kAtomicUsable<bool>, "TxSlot 占用标志原子须无锁");
    static_assert(fw::kAtomicUsable<uint32_t>, "TWAI 计数器原子须无锁");

    /**
     * @brief ISR 发送完成回调：按帧指针归还静态发送槽
     * @param handle: TWAI 节点句柄
     * @param edata: 发送完成事件数据
     * @param userCtx: TwaiBus 实例指针
     * @retval true 唤醒了更高优先级任务
     * @retval false 无需任务切换
     * @note ISR 上下文，不阻塞、不打印。
     */
    static bool onTxDoneIsr(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata,
                            void *userCtx) noexcept;
    /**
     * @brief ISR 接收完成回调：读取扩展数据帧并压入静态队列
     * @param handle: TWAI 节点句柄
     * @param edata: 接收完成事件数据
     * @param userCtx: TwaiBus 实例指针
     * @retval true 唤醒了更高优先级任务
     * @retval false 无需任务切换
     * @note ISR 上下文，不阻塞、不打印。
     */
    static bool onRxDoneIsr(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata,
                            void *userCtx) noexcept;
    /**
     * @brief ISR 状态变化回调：更新总线状态与 bus-off 标志
     * @param handle: TWAI 节点句柄
     * @param edata: 状态变化事件数据
     * @param userCtx: TwaiBus 实例指针
     * @retval true 唤醒了更高优先级任务
     * @retval false 无需任务切换
     * @note ISR 上下文，不阻塞、不打印。
     */
    static bool onStateChangeIsr(twai_node_handle_t handle,
                                 const twai_state_change_event_data_t *edata,
                                 void *userCtx) noexcept;
    /**
     * @brief ISR 总线错误回调：累计错误计数
     * @param handle: TWAI 节点句柄
     * @param edata: 错误事件数据
     * @param userCtx: TwaiBus 实例指针
     * @retval true 唤醒了更高优先级任务
     * @retval false 无需任务切换
     * @note ISR 上下文，不阻塞、不打印。
     */
    static bool onErrorIsr(twai_node_handle_t handle, const twai_error_event_data_t *edata,
                           void *userCtx) noexcept;

    twai_node_handle_t node_ = nullptr;
    StaticQueue_t rxQueueStruct_{};
    std::array<uint8_t, kRxQueueDepth * sizeof(n2k::CanFrame)> rxQueueStorage_{};
    QueueHandle_t rxQueue_ = nullptr;
    std::array<TxSlot, kTxSlots> txSlots_{};
    size_t nextSlot_ = 0U;
#endif
    int txGpio_ = -1;
    int rxGpio_ = -1;
    bool open_ = false;
    uint32_t lastRecoverMs_ = 0U;
    std::atomic<uint32_t> stateRaw_{static_cast<uint32_t>(TwaiState::kClosed)};
    std::atomic<bool> busOffPending_{false};
    std::atomic<uint32_t> txOk_{0U};
    std::atomic<uint32_t> txErr_{0U};
    std::atomic<uint32_t> rxDrop_{0U};
    std::atomic<uint32_t> busErrors_{0U};
    std::atomic<uint32_t> busOffCount_{0U};
    std::atomic<uint32_t> recoverAttempts_{0U};
};

} // namespace app::board
