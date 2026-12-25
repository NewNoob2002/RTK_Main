// ESP-IDF v6.1.1 esp_twai 驱动实现（ADR-0032）。
// 仅在启用 RTK_N2K_ENABLED 的 ESP 平台参与编译；发送使用静态槽池，接收使用静态队列。
#include "board/TwaiBus.hpp"

#include <cstring>

#if defined(ESP_PLATFORM)
#include "esp_err.h"
#include "esp_twai_onchip.h"
#include "freertos/task.h"
#include "fw/Log.hpp"
#include "hal/gpio_types.h"
#endif

namespace app::board {

#if defined(ESP_PLATFORM)
namespace {

constexpr uint32_t kRecoverBackoffMs = 1000U;
constexpr size_t kSelfTestQueueDepth = 4U;
constexpr int kSelfTestTxTimeoutMs = 50;
constexpr uint32_t kSelfTestRxTimeoutMs = 200U;

/**
 * @brief 将 IDF TWAI 错误状态枚举转为本工程状态值
 * @param state: IDF twai_error_state_t
 * @retval 对应 TwaiState 底层 uint32_t 值
 * @note ISR 安全，纯映射。
 */
[[nodiscard]] constexpr uint32_t mapTwaiState(twai_error_state_t state) noexcept
{
    switch (state) {
    case TWAI_ERROR_ACTIVE:
        return static_cast<uint32_t>(TwaiState::kActive);
    case TWAI_ERROR_WARNING:
        return static_cast<uint32_t>(TwaiState::kWarning);
    case TWAI_ERROR_PASSIVE:
        return static_cast<uint32_t>(TwaiState::kPassive);
    case TWAI_ERROR_BUS_OFF:
        return static_cast<uint32_t>(TwaiState::kBusOff);
    default:
        return static_cast<uint32_t>(TwaiState::kClosed);
    }
}

/** 回环自测专用静态存储（仅 RTK_N2K_ENABLED 编入，零堆且避免栈上 StaticQueue_t）。 */
constinit StaticQueue_t s_self_test_queue_struct{};
struct SelfTestStorage {
    std::array<uint8_t, kSelfTestQueueDepth * sizeof(n2k::CanFrame)> queueBuf{};
    QueueHandle_t queue = nullptr;
    twai_frame_t txFrame{};
    std::array<uint8_t, 8U> txData{};
};

constinit SelfTestStorage s_self_test{};

/**
 * @brief 生成 ESP32 片上 TWAI 节点配置（正常模式或片上自测回环模式）
 * @param txGpio: TWAI TX 引脚号
 * @param rxGpio: TWAI RX 引脚号
 * @param selfTest: true 启用 enable_self_test + enable_loopback
 * @retval 完整初始化的 twai_onchip_node_config_t
 * @note 纯配置构造，不触碰硬件。
 */
[[nodiscard]] twai_onchip_node_config_t makeTwaiNodeConfig(int txGpio, int rxGpio,
                                                           bool selfTest) noexcept
{
    return twai_onchip_node_config_t{
        .io_cfg =
            {
                .tx = static_cast<gpio_num_t>(txGpio),
                .rx = static_cast<gpio_num_t>(rxGpio),
                .quanta_clk_out = GPIO_NUM_NC,
                .bus_off_indicator = GPIO_NUM_NC,
            },
        .clk_src = TWAI_CLK_SRC_DEFAULT,
        .bit_timing = {.bitrate = TwaiBus::kN2kBitrate, .sp_permill = 0U, .ssp_permill = 0U},
        .data_timing = {},
        .timestamp_resolution_hz = 0U,
        .fail_retry_cnt = selfTest ? int8_t{0} : int8_t{-1},
        .tx_queue_depth =
            static_cast<uint32_t>(selfTest ? kSelfTestQueueDepth : TwaiBus::kTxQueueDepth),
        .intr_priority = 0,
        .flags =
            {
                .enable_self_test = selfTest ? 1U : 0U,
                .enable_loopback = selfTest ? 1U : 0U,
                .enable_listen_only = 0U,
                .no_receive_rtr = 1U,
                .sleep_allow_pd = 0U,
                .enable_scheduled_tx = 0U,
            },
    };
}

/**
 * @brief 回环自测 ISR 接收回调
 * @param handle: TWAI 节点句柄
 * @param edata: 接收事件数据
 * @param userCtx: SelfTestStorage 指针
 * @retval 是否需要上下文切换
 * @note ISR 上下文，不阻塞。
 */
bool selfTestRxIsr(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata,
                   void *userCtx) noexcept // NOLINT(misc-const-correctness): IDF 回调固定签名
{
    static_cast<void>(edata);
    const auto *st = static_cast<const SelfTestStorage *>(userCtx);
    if (st == nullptr || st->queue == nullptr) {
        return false;
    }
    std::array<uint8_t, 8U> raw{};
    twai_frame_t rx{};
    rx.buffer = raw.data();
    rx.buffer_len = raw.size();
    if (twai_node_receive_from_isr(handle, &rx) != ESP_OK) {
        return false;
    }
    if (!rx.header.ide || rx.header.rtr) {
        return false;
    }
    const size_t rawLen = twaifd_dlc2len(rx.header.dlc);
    // 经典 CAN 载荷上限 8 字节，截断后转 uint8_t 安全。
    const auto len = static_cast<uint8_t>(rawLen <= 8U ? rawLen : 8U);
    n2k::CanFrame out{};
    out.id = rx.header.id;
    out.len = len;
    if (len > 0U) {
        std::memcpy(out.data.data(), raw.data(), len);
    }
    BaseType_t woken = pdFALSE;
    static_cast<void>(xQueueSendFromISR(st->queue, &out, &woken));
    return woken == pdTRUE;
}

/**
 * @brief 在已创建的自测 TWAI 节点上完成注册回调、使能、发送并校验回环帧
 * @param node: 已创建的 TWAI 节点句柄
 * @param txGpio: 发送引脚号（仅用于诊断日志）
 * @param rxGpio: 接收引脚号（仅用于诊断日志）
 * @param txFrame: 待发送测试帧
 * @param[out] rxFrame: 接收到的回环帧
 * @retval true 收发帧完全一致
 * @retval false 使能、发送或接收校验失败
 * @note 仅控制台自测调用，非 ISR。
 */
[[nodiscard]] bool runSelfTestExchange(twai_node_handle_t node, int txGpio, int rxGpio,
                                       const n2k::CanFrame &txFrame,
                                       n2k::CanFrame &rxFrame) noexcept
{
    const twai_event_callbacks_t cbs{
        .on_tx_done = nullptr,
        .on_rx_done = &selfTestRxIsr,
        .on_state_change = nullptr,
        .on_error = nullptr,
    };
    esp_err_t err = twai_node_register_event_callbacks(node, &cbs, &s_self_test);
    if (err == ESP_OK) {
        err = twai_node_enable(node);
    }
    if (err != ESP_OK) {
        FW_LOGW(fw::TraceCat::kSys, "twai selftest enable failed: %s", esp_err_to_name(err));
        return false;
    }
    s_self_test.txData = txFrame.data;
    s_self_test.txFrame = twai_frame_t{};
    s_self_test.txFrame.header.id = txFrame.id;
    s_self_test.txFrame.header.ide = 1U;
    s_self_test.txFrame.header.dlc = txFrame.len;
    s_self_test.txFrame.buffer = s_self_test.txData.data();
    s_self_test.txFrame.buffer_len = txFrame.len;
    bool ok = false;
    err = twai_node_transmit(node, &s_self_test.txFrame, kSelfTestTxTimeoutMs);
    if (err != ESP_OK) {
        FW_LOGW(fw::TraceCat::kSys, "twai selftest tx failed: %s", esp_err_to_name(err));
    } else if (xQueueReceive(s_self_test.queue, &rxFrame, pdMS_TO_TICKS(kSelfTestRxTimeoutMs)) !=
               pdTRUE) {
        FW_LOGW(fw::TraceCat::kSys, "twai selftest rx timeout (tx=%d rx=%d)", txGpio, rxGpio);
    } else {
        ok = (rxFrame.id == txFrame.id) && (rxFrame.len == txFrame.len) &&
             (txFrame.len == 0U ||
              std::memcmp(rxFrame.data.data(), txFrame.data.data(), txFrame.len) == 0);
    }
    static_cast<void>(twai_node_disable(node));
    return ok;
}

} // namespace

bool TwaiBus::onTxDoneIsr(twai_node_handle_t handle, const twai_tx_done_event_data_t *edata,
                          void *userCtx) noexcept
{
    static_cast<void>(handle);
    auto *self = static_cast<TwaiBus *>(userCtx);
    if (self == nullptr || edata == nullptr) {
        return false;
    }
    if (edata->is_tx_success) {
        self->txOk_.fetch_add(1U, std::memory_order_relaxed);
    } else {
        self->txErr_.fetch_add(1U, std::memory_order_relaxed);
    }
    const twai_frame_t *done = edata->done_tx_frame;
    if (done != nullptr) {
        for (auto &slot : self->txSlots_) {
            if (&slot.frame == done) {
                slot.inUse.store(false, std::memory_order_release);
                break;
            }
        }
    }
    return false;
}

bool TwaiBus::onRxDoneIsr(twai_node_handle_t handle, const twai_rx_done_event_data_t *edata,
                          void *userCtx) noexcept
{
    static_cast<void>(edata);
    auto *self = static_cast<TwaiBus *>(userCtx);
    if (self == nullptr || self->rxQueue_ == nullptr) {
        return false;
    }
    std::array<uint8_t, 8U> raw{};
    twai_frame_t rx{};
    rx.buffer = raw.data();
    rx.buffer_len = raw.size();
    if (twai_node_receive_from_isr(handle, &rx) != ESP_OK) {
        return false;
    }
    // NMEA 2000 仅使用 29 位扩展数据帧，忽略标准帧与远程帧。
    if (!rx.header.ide || rx.header.rtr) {
        return false;
    }
    const size_t rawLen = twaifd_dlc2len(rx.header.dlc);
    // 经典 CAN 载荷上限 8 字节，截断后转 uint8_t 安全。
    const auto len = static_cast<uint8_t>(rawLen <= 8U ? rawLen : 8U);
    n2k::CanFrame frame{};
    frame.id = rx.header.id;
    frame.len = len;
    if (len > 0U) {
        std::memcpy(frame.data.data(), raw.data(), len);
    }
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(self->rxQueue_, &frame, &woken) != pdTRUE) {
        self->rxDrop_.fetch_add(1U, std::memory_order_relaxed);
    }
    return woken == pdTRUE;
}

bool TwaiBus::onStateChangeIsr(twai_node_handle_t handle,
                               const twai_state_change_event_data_t *edata, void *userCtx) noexcept
{
    static_cast<void>(handle);
    auto *self = static_cast<TwaiBus *>(userCtx);
    if (self == nullptr || edata == nullptr) {
        return false;
    }
    self->stateRaw_.store(mapTwaiState(edata->new_sta), std::memory_order_release);
    if (edata->new_sta == TWAI_ERROR_BUS_OFF) {
        self->busOffCount_.fetch_add(1U, std::memory_order_relaxed);
        self->busOffPending_.store(true, std::memory_order_release);
    } else if (edata->new_sta == TWAI_ERROR_ACTIVE) {
        self->busOffPending_.store(false, std::memory_order_release);
    }
    return false;
}

bool TwaiBus::onErrorIsr(twai_node_handle_t handle, const twai_error_event_data_t *edata,
                         void *userCtx) noexcept
{
    static_cast<void>(handle);
    static_cast<void>(edata);
    auto *self = static_cast<TwaiBus *>(userCtx);
    if (self != nullptr) {
        self->busErrors_.fetch_add(1U, std::memory_order_relaxed);
    }
    return false;
}

bool TwaiBus::open() noexcept
{
    if (open_ || txGpio_ < 0 || rxGpio_ < 0) {
        return false;
    }
    rxQueue_ = xQueueCreateStatic(static_cast<UBaseType_t>(kRxQueueDepth),
                                  static_cast<UBaseType_t>(sizeof(n2k::CanFrame)),
                                  rxQueueStorage_.data(), &rxQueueStruct_);
    if (rxQueue_ == nullptr) {
        return false;
    }
    for (auto &slot : txSlots_) {
        slot.inUse.store(false, std::memory_order_relaxed);
    }
    nextSlot_ = 0U;

    const twai_onchip_node_config_t cfg = makeTwaiNodeConfig(txGpio_, rxGpio_, false);

    esp_err_t err = twai_new_node_onchip(&cfg, &node_);
    if (err != ESP_OK) {
        FW_LOGE(fw::TraceCat::kSys, "twai new node failed: %s", esp_err_to_name(err));
        vQueueDelete(rxQueue_);
        rxQueue_ = nullptr;
        return false;
    }
    const twai_event_callbacks_t cbs{
        .on_tx_done = &TwaiBus::onTxDoneIsr,
        .on_rx_done = &TwaiBus::onRxDoneIsr,
        .on_state_change = &TwaiBus::onStateChangeIsr,
        .on_error = &TwaiBus::onErrorIsr,
    };
    err = twai_node_register_event_callbacks(node_, &cbs, this);
    if (err == ESP_OK) {
        err = twai_node_enable(node_);
    }
    if (err != ESP_OK) {
        FW_LOGE(fw::TraceCat::kSys, "twai enable failed: %s", esp_err_to_name(err));
        static_cast<void>(twai_node_delete(node_));
        node_ = nullptr;
        vQueueDelete(rxQueue_);
        rxQueue_ = nullptr;
        return false;
    }
    stateRaw_.store(static_cast<uint32_t>(TwaiState::kActive), std::memory_order_release);
    busOffPending_.store(false, std::memory_order_release);
    open_ = true;
    return true;
}

void TwaiBus::close() noexcept
{
    if (node_ != nullptr) {
        // 总线已处于 bus-off 时 twai_node_disable 返回 INVALID_STATE，忽略并继续删除句柄。
        const esp_err_t disableErr = twai_node_disable(node_);
        if (disableErr != ESP_OK && disableErr != ESP_ERR_INVALID_STATE) {
            FW_LOGW(fw::TraceCat::kSys, "twai disable err: %s", esp_err_to_name(disableErr));
        }
        const esp_err_t delErr = twai_node_delete(node_);
        if (delErr != ESP_OK) {
            FW_LOGW(fw::TraceCat::kSys, "twai delete err: %s", esp_err_to_name(delErr));
        }
        node_ = nullptr;
    }
    if (rxQueue_ != nullptr) {
        vQueueDelete(rxQueue_);
        rxQueue_ = nullptr;
    }
    for (auto &slot : txSlots_) {
        slot.inUse.store(false, std::memory_order_relaxed);
    }
    open_ = false;
    busOffPending_.store(false, std::memory_order_release);
    stateRaw_.store(static_cast<uint32_t>(TwaiState::kClosed), std::memory_order_release);
}

bool TwaiBus::send(uint32_t id, uint8_t len, const uint8_t *buf) noexcept
{
    if (!open_ || node_ == nullptr || len > 8U || (len > 0U && buf == nullptr)) {
        return false;
    }
    if (stateRaw_.load(std::memory_order_acquire) == static_cast<uint32_t>(TwaiState::kBusOff)) {
        return false;
    }
    TxSlot *chosen = nullptr;
    for (size_t i = 0U; i < kTxSlots; ++i) {
        const size_t idx = (nextSlot_ + i) % kTxSlots;
        bool expected = false;
        if (txSlots_[idx].inUse.compare_exchange_strong(expected, true,
                                                        std::memory_order_acq_rel)) {
            chosen = &txSlots_[idx];
            nextSlot_ = (idx + 1U) % kTxSlots;
            break;
        }
    }
    if (chosen == nullptr) {
        return false;
    }
    if (len > 0U) {
        std::memcpy(chosen->data.data(), buf, len);
    }
    chosen->frame = twai_frame_t{};
    chosen->frame.header.id = id;
    chosen->frame.header.ide = 1U;
    chosen->frame.header.rtr = 0U;
    chosen->frame.header.dlc = len;
    chosen->frame.buffer = chosen->data.data();
    chosen->frame.buffer_len = len;
    if (twai_node_transmit(node_, &chosen->frame, 0) != ESP_OK) {
        chosen->inUse.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

bool TwaiBus::recv(n2k::CanFrame &out) noexcept
{
    if (!open_ || rxQueue_ == nullptr) {
        return false;
    }
    return xQueueReceive(rxQueue_, &out, 0U) == pdTRUE;
}

void TwaiBus::pollRecovery(uint32_t nowMs) noexcept
{
    if (!open_ || node_ == nullptr || !busOffPending_.load(std::memory_order_acquire)) {
        return;
    }
    if ((nowMs - lastRecoverMs_) < kRecoverBackoffMs) {
        return;
    }
    lastRecoverMs_ = nowMs;
    const esp_err_t err = twai_node_recover(node_);
    if (err == ESP_OK) {
        recoverAttempts_.fetch_add(1U, std::memory_order_relaxed);
    }
}

bool TwaiBus::runLoopbackSelfTest(int txGpio, int rxGpio, const n2k::CanFrame &txFrame,
                                  n2k::CanFrame &rxFrame) noexcept
{
    if (txGpio < 0 || rxGpio < 0 || txFrame.len > 8U) {
        return false;
    }
    s_self_test.queue = xQueueCreateStatic(static_cast<UBaseType_t>(kSelfTestQueueDepth),
                                           static_cast<UBaseType_t>(sizeof(n2k::CanFrame)),
                                           s_self_test.queueBuf.data(), &s_self_test_queue_struct);
    if (s_self_test.queue == nullptr) {
        return false;
    }

    const twai_onchip_node_config_t cfg = makeTwaiNodeConfig(txGpio, rxGpio, true);

    twai_node_handle_t node = nullptr;
    bool ok = false;
    const esp_err_t err = twai_new_node_onchip(&cfg, &node);
    if (err != ESP_OK) {
        FW_LOGW(fw::TraceCat::kSys, "twai selftest new node failed: %s", esp_err_to_name(err));
    } else {
        ok = runSelfTestExchange(node, txGpio, rxGpio, txFrame, rxFrame);
        static_cast<void>(twai_node_delete(node));
    }
    vQueueDelete(s_self_test.queue);
    s_self_test.queue = nullptr;
    return ok;
}

#else // !ESP_PLATFORM

bool TwaiBus::open() noexcept
{
    if (open_ || txGpio_ < 0 || rxGpio_ < 0) {
        return false;
    }
    open_ = true;
    stateRaw_.store(static_cast<uint32_t>(TwaiState::kActive), std::memory_order_release);
    return true;
}

void TwaiBus::close() noexcept
{
    open_ = false;
    stateRaw_.store(static_cast<uint32_t>(TwaiState::kClosed), std::memory_order_release);
}

bool TwaiBus::send(uint32_t /*id*/, uint8_t /*len*/, const uint8_t * /*buf*/) noexcept
{
    return open_;
}

bool TwaiBus::recv(n2k::CanFrame & /*out*/) noexcept
{
    return false;
}

void TwaiBus::pollRecovery(uint32_t /*nowMs*/) noexcept {}

bool TwaiBus::runLoopbackSelfTest(int txGpio, int rxGpio, const n2k::CanFrame &txFrame,
                                  n2k::CanFrame &rxFrame) noexcept
{
    if (txGpio < 0 || rxGpio < 0 || txFrame.len > 8U) {
        return false;
    }
    rxFrame = txFrame;
    return true;
}

#endif // ESP_PLATFORM

n2k::CanOps TwaiBus::ops() noexcept
{
    return n2k::CanOps{
        .open = [](void *ctx) noexcept { return static_cast<TwaiBus *>(ctx)->open(); },
        .send =
            [](void *ctx, uint32_t id, uint8_t len, const uint8_t *buf) noexcept {
                return static_cast<TwaiBus *>(ctx)->send(id, len, buf);
            },
        .recv = [](void *ctx,
                   n2k::CanFrame &out) noexcept { return static_cast<TwaiBus *>(ctx)->recv(out); },
        .ctx = this,
    };
}

TwaiStats TwaiBus::stats() const noexcept
{
    // stateRaw_ 仅存入 TwaiState 合法枚举值，转 uint8_t 安全。
    const auto state = static_cast<TwaiState>(stateRaw_.load(std::memory_order_acquire));
    return TwaiStats{
        .state = state,
        .txOk = txOk_.load(std::memory_order_relaxed),
        .txErr = txErr_.load(std::memory_order_relaxed),
        .rxDrop = rxDrop_.load(std::memory_order_relaxed),
        .busErrors = busErrors_.load(std::memory_order_relaxed),
        .busOffCount = busOffCount_.load(std::memory_order_relaxed),
        .recoverAttempts = recoverAttempts_.load(std::memory_order_relaxed),
    };
}

} // namespace app::board
