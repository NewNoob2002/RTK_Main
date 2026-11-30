/* 接收路径：BTC 回调把数据写进该会话的 StreamBuffer 并投递事件，链路任务用 poll_event/read 取走。
 * 线程：handle_data/evt_post 在 BTC 回调线程（只拷贝、非阻塞投递）；poll_event/read/dropped_events 只允许链路任务。
 * 堆与阻塞：无堆分配，接收缓冲由组合根外供；回调内不阻塞，poll_event 最长等 timeout_ms。 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"

#include "esp_spp_api.h"

#include "SppServerPriv.h"

/* 唤醒回调指针放在 s_spp 外，保证 init 前后安装都能跨重连/重试保留。 */
static spp_server_rx_wake_fn s_rx_wake_fn;
static void *s_rx_wake_ctx;

void spp_server_set_rx_wake_hook(spp_server_rx_wake_fn fn, void *ctx)
{
    taskENTER_CRITICAL(&s_spp_mux);
    s_rx_wake_fn = fn;
    s_rx_wake_ctx = ctx;
    taskEXIT_CRITICAL(&s_spp_mux);
}

void spp_server_notify_rx_wake(void)
{
    spp_server_rx_wake_fn fn = NULL;
    void *ctx = NULL;

    taskENTER_CRITICAL(&s_spp_mux);
    fn = s_rx_wake_fn;
    ctx = s_rx_wake_ctx;
    if (fn != NULL) {
        s_spp.rx_wake_calls++;
    }
    taskEXIT_CRITICAL(&s_spp_mux);

    if (fn != NULL) {
        fn(ctx);
    }
}

void spp_server_handle_data(esp_spp_cb_param_t *param)
{
    spp_server_session_t *session = NULL;
    size_t len = 0U;
    size_t written = 0U;
    size_t avail = 0U;

    if (param->data_ind.status != ESP_SPP_SUCCESS) {
        return;
    }
    if (param->data_ind.data == NULL) {
        return;
    }

    session = spp_server_session_acquire(param->data_ind.handle);
    if (session == NULL) {
        return;
    }

    /* data_ind.len 为 uint16_t，扩宽到 size_t 无损 */
    len = (size_t)param->data_ind.len;
    written = xStreamBufferSend(session->rx, param->data_ind.data, len, 0);
    avail = xStreamBufferBytesAvailable(session->rx);

    taskENTER_CRITICAL(&s_spp_mux);
    if ((uint32_t)avail > session->rx_high_water) {
        session->rx_high_water = (uint32_t)avail;
    }
    spp_server_rx_peak_t *peak = &s_spp.peaks.rx[session->idx];
    spp_server_rx_peak_record(peak, (uint16_t)avail); /* RX 容量 <=16384。 */
    if (len > peak->max_indication) {
        peak->max_indication = (uint16_t)len; /* SDK DATA_IND 长度为 uint16_t。 */
    }
    if (written != 0U) {
        session->rx_events++;
    }
    if (written < len) {
        session->drop_events++;
    }
    taskEXIT_CRITICAL(&s_spp_mux);

    spp_server_session_release(session);

    if (written != 0U) {
        spp_server_evt_post(SPP_SERVER_EVT_DATA, param->data_ind.handle, NULL, 0U);
    }
    if (written < len) {
        /* 丢弃字节 ≤ 65535，uint32_t 扩宽无损 */
        const uint32_t dropped = (uint32_t)(len - written);

        spp_server_evt_post(SPP_SERVER_EVT_RX_DROP, param->data_ind.handle, NULL, dropped);
        /* a = 本次丢弃字节，b = 缓冲已用字节。 */
        spp_server_trace(SPP_SERVER_TRACE_RX_DROP, param->data_ind.handle, dropped,
                         (uint32_t)avail);
    }
    if ((written != 0U) || (written < len)) {
        /* 必须在退出 portMUX 且发布流数据/事件之后唤醒 kLink，防止唤醒合并后睡死。 */
        spp_server_notify_rx_wake();
    }
}

/**
 * @brief  投递前登记 pending 标志（合并同类事件），RX_DROP 顺带饱和累计丢弃字节
 * @param  type: 事件类型
 * @param  handle: 会话句柄
 * @param  dropped: RX_DROP 累计的丢弃字节数
 * @retval true 已登记；false 该会话已有同类 pending（本次事件被合并）
 * @note  需持 s_spp_mux。
 */
static bool spp_server_claim_pending_locked(spp_server_evt_type_t type, uint32_t handle,
                                            uint32_t dropped)
{
    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; idx++) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        if (!session->in_use || (session->handle != handle)) {
            continue;
        }
        bool *pending =
            (type == SPP_SERVER_EVT_RX_DROP) ? &session->drop_pending : &session->data_pending;
        if (type == SPP_SERVER_EVT_RX_DROP) {
            /* 饱和累计，避免长时间不 poll 时回绕成小数；保留每个 handle 的归属。 */
            session->rx_dropped = (dropped > (UINT32_MAX - session->rx_dropped))
                                      ? UINT32_MAX
                                      : (session->rx_dropped + dropped);
            session->rx_dropped_total = (dropped > (UINT32_MAX - session->rx_dropped_total))
                                            ? UINT32_MAX
                                            : (session->rx_dropped_total + dropped);
        }
        if (*pending) {
            return false;
        }
        *pending = true;
        return true;
    }
    /* 没有会话：照常入队，由消费者按 handle 处理。 */
    return true;
}

/**
 * @brief  队列满时撤销刚登记的 pending 并累计丢弃
 * @param  type: 事件类型
 * @param  handle: 会话句柄
 * @retval 驱动累计丢失的队列事件数，用于 trace。
 * @note  需持 s_spp_mux；DATA 丢失还会置 rx_data_missed，供 poll_event 的 level 兜底补发。
 */
static uint32_t spp_server_clear_pending_locked(spp_server_evt_type_t type, uint32_t handle)
{
    uint32_t total = 0U;

    s_spp.evt_dropped++;
    total = s_spp.evt_dropped;
    if ((type != SPP_SERVER_EVT_DATA) && (type != SPP_SERVER_EVT_RX_DROP)) {
        return total;
    }
    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; idx++) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        if (!session->in_use || (session->handle != handle)) {
            continue;
        }
        if (type == SPP_SERVER_EVT_DATA) {
            session->rx_data_missed = true;
            session->data_pending = false;
        } else {
            session->drop_pending = false;
        }
        break;
    }
    return total;
}

void spp_server_evt_post(spp_server_evt_type_t type, uint32_t handle, const uint8_t *addr,
                         uint32_t dropped)
{
    spp_server_evt_t evt;

    if (s_spp.rtos.evt_queue == NULL) {
        return;
    }

    /* OPEN/CLOSE 不操作 pending 标志，入队由 xQueueSend 自身的临界区保护。 */
    if ((type == SPP_SERVER_EVT_RX_DROP) || (type == SPP_SERVER_EVT_DATA)) {
        taskENTER_CRITICAL(&s_spp_mux);
        const bool claimed = spp_server_claim_pending_locked(type, handle, dropped);
        taskEXIT_CRITICAL(&s_spp_mux);
        if (!claimed) {
            return;
        }
    }

    evt.type = type;
    evt.handle = handle;
    evt.dropped = dropped;
    for (uint32_t idx = 0U; idx < SPP_SERVER_ADDR_LEN; idx++) {
        evt.addr[idx] = (addr != NULL) ? addr[idx] : 0U;
    }

    if (xQueueSend(s_spp.rtos.evt_queue, &evt, 0) != pdPASS) {
        uint32_t total_dropped = 0U;

        taskENTER_CRITICAL(&s_spp_mux);
        total_dropped = spp_server_clear_pending_locked(type, handle);
        taskEXIT_CRITICAL(&s_spp_mux);
        /* a = 被丢弃的事件类型，b = 累计丢弃数（只在临界区内读）。 */
        spp_server_trace(SPP_SERVER_TRACE_EVT_DROP, handle, (uint32_t)type, total_dropped);
    }
    if ((type == SPP_SERVER_EVT_OPEN) || (type == SPP_SERVER_EVT_CLOSE)) {
        spp_server_notify_rx_wake();
    }
}

/**
 * @brief  从 level 状态补发一条 DATA/RX_DROP 事件（队列满丢失事件时的兜底）
 * @param[out] evt: 命中的事件；未命中时不修改
 * @retval true 已取出一条 level 事件并清掉对应 pending 位；false 没有待补发的事件
 * @note  只在 poll_event 的调用者（链路任务）上下文执行；锁内查表并取走计数，不阻塞
 */
static bool spp_server_poll_rx_level(spp_server_evt_t *evt)
{
    bool found = false;
    taskENTER_CRITICAL(&s_spp_mux);
    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; ++idx) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        if ((session->in_use || session->lifecycle_pending) && (session->rx_dropped > 0U)) {
            *evt = (spp_server_evt_t){
                .type = SPP_SERVER_EVT_RX_DROP,
                .handle = session->handle,
                .dropped = session->rx_dropped,
            };
            session->rx_dropped = 0U;
            session->drop_pending = false;
            found = true;
            break;
        }
        if (session->in_use && session->rx_data_missed) {
            session->rx_data_missed = false;
            session->data_pending = false;
            *evt = (spp_server_evt_t){
                .type = SPP_SERVER_EVT_DATA,
                .handle = session->handle,
            };
            found = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_spp_mux);
    return found;
}

/**
 * @brief  从 level 状态补发一条 TX_SPACE 事件（唤醒通知丢失时的兜底）
 * @param[out] evt: 命中的事件；未命中时不修改
 * @retval true 已取出一条并清掉该会话的 tx_space 位；false 没有可发送空间的会话
 * @note  只在 poll_event 的调用者（链路任务）上下文执行；TX_SPACE 不占会话生命周期顺序，锁内查表
 */
static bool spp_server_poll_tx_space(spp_server_evt_t *evt)
{
    bool found = false;
    taskENTER_CRITICAL(&s_spp_mux);
    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; ++idx) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        if (session->in_use && session->tx_space) {
            session->tx_space = false;
            *evt = (spp_server_evt_t){.type = SPP_SERVER_EVT_TX_SPACE, .handle = session->handle};
            found = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_spp_mux);
    return found;
}

/**
 * @brief  事件交给消费者后结算会话的 pending 标志
 * @param[in,out] evt: 已取出的事件；RX_DROP 时把累计丢弃数写回 evt->dropped
 * @note  函数内部持 s_spp_mux；只处理 lifecycle_pending 且句柄匹配的会话。
 */
static void spp_server_settle_event(spp_server_evt_t *evt)
{
    taskENTER_CRITICAL(&s_spp_mux);
    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; idx++) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        if (!session->lifecycle_pending || (session->handle != evt->handle)) {
            continue;
        }
        if (evt->type == SPP_SERVER_EVT_CLOSE) {
            session->lifecycle_pending = false;
        } else if (evt->type == SPP_SERVER_EVT_DATA) {
            session->data_pending = false;
            session->rx_data_missed = false;
        } else if (evt->type == SPP_SERVER_EVT_RX_DROP) {
            evt->dropped = session->rx_dropped;
            session->rx_dropped = 0U;
            session->drop_pending = false;
        } else {
            /* OPEN 等类型没有需要结算的 pending 位。 */
        }
        break;
    }
    taskEXIT_CRITICAL(&s_spp_mux);
}

bool spp_server_poll_event(spp_server_evt_t *evt, uint32_t timeout_ms)
{
    if ((evt == NULL) || (!s_spp.initialized) || (s_spp.rtos.evt_queue == NULL)) {
        return false;
    }

    const TickType_t start = xTaskGetTickCount();
    const TickType_t budget = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        /* 先交付生命周期。空哨兵可能排在 CLOSE 前，须跳过而非提前报告超时。 */
        if (xQueueReceive(s_spp.rtos.evt_queue, evt, 0) != pdTRUE) {
            if (spp_server_poll_rx_level(evt) || spp_server_poll_tx_space(evt)) {
                return true;
            }
            const TickType_t elapsed = xTaskGetTickCount() - start;
            if ((elapsed >= budget) ||
                (xQueueReceive(s_spp.rtos.evt_queue, evt, budget - elapsed) != pdTRUE)) {
                return spp_server_poll_rx_level(evt) || spp_server_poll_tx_space(evt);
            }
        }
        if (evt->type == SPP_SERVER_EVT_TX_SPACE) {
            taskENTER_CRITICAL(&s_spp_mux);
            s_spp.tx_wake_pending = false;
            taskEXIT_CRITICAL(&s_spp_mux);
            continue;
        }
        spp_server_settle_event(evt);
        return true;
    }
}

bool spp_server_rx_ready(uint32_t handle)
{
    spp_server_session_t *session = NULL;
    size_t avail = 0U;
    bool missed = false;

    if (!s_spp.initialized) {
        return false;
    }
    session = spp_server_session_acquire(handle);
    if (session == NULL) {
        return false;
    }
    avail = xStreamBufferBytesAvailable(session->rx);
    taskENTER_CRITICAL(&s_spp_mux);
    missed = session->rx_data_missed || (session->rx_dropped > 0U);
    taskEXIT_CRITICAL(&s_spp_mux);
    spp_server_session_release(session);
    return (avail > 0U) || missed;
}

bool spp_server_any_rx_ready(void)
{
    if (!s_spp.initialized) {
        return false;
    }
    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; ++idx) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        StreamBufferHandle_t rx = NULL;
        bool ready = false;

        taskENTER_CRITICAL(&s_spp_mux);
        if (session->in_use) {
            session->users++;
            rx = session->rx;
        }
        ready = session->rx_data_missed || (session->rx_dropped > 0U);
        taskEXIT_CRITICAL(&s_spp_mux);

        if (rx != NULL) {
            ready = ready || (xStreamBufferBytesAvailable(rx) > 0U);
            spp_server_session_release(session);
        }
        if (ready) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 采集 RX 统计，并可同步角色。任务上下文，非 ISR。
 * @param stats: 输出。
 * @param roles: 产品会话角色表；NULL 时仅采集。
 */
void spp_server_rx_stats_with_roles(spp_server_rx_stats_t *stats,
                                    const spp_server_role_sample_t *roles)
{
    if (stats == NULL) {
        return;
    }
    memset(stats, 0, sizeof(*stats));

    taskENTER_CRITICAL(&s_spp_mux);
    stats->evt_dropped = s_spp.evt_dropped;
    stats->wake_calls = s_spp.rx_wake_calls;
    taskEXIT_CRITICAL(&s_spp_mux);

    for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; ++idx) {
        spp_server_session_t *session = &s_spp.sessions[idx];
        StreamBufferHandle_t rx = NULL;

        taskENTER_CRITICAL(&s_spp_mux);
        if (session->in_use) {
            session->users++;
            rx = session->rx;
            if (roles != NULL) {
                for (uint32_t i = 0U; i < SPP_SERVER_MAX_SESSIONS; ++i) {
                    if (roles[i].handle == session->handle) {
                        s_spp.peaks.rx[idx].role = roles[i].role;
                        break;
                    }
                }
            }
        }
        stats->sessions[idx].high_water = session->rx_high_water;
        stats->sessions[idx].dropped_bytes = session->rx_dropped_total;
        stats->sessions[idx].rx_events = session->rx_events;
        stats->sessions[idx].drop_events = session->drop_events;
        taskEXIT_CRITICAL(&s_spp_mux);

        if (rx != NULL) {
            stats->sessions[idx].used = (uint32_t)xStreamBufferBytesAvailable(rx);
            spp_server_session_release(session);
        }
    }
}

/** @brief 读取常规 RX 统计。 @param stats: 输出。 @note 任务安全，非 ISR。 */
void spp_server_rx_stats(spp_server_rx_stats_t *stats)
{
    spp_server_rx_stats_with_roles(stats, NULL);
}

void spp_server_buffer_peaks(spp_server_buffer_peaks_t *out)
{
    taskENTER_CRITICAL(&s_spp_mux);
    if (out == NULL) {
        for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; ++idx) {
            spp_server_rx_peak_t *peak = &s_spp.peaks.rx[idx];
            memset(peak->role_hwm, 0, sizeof(peak->role_hwm));
            peak->max_indication = 0U;
            /* 偏移抵消当前会话计数；现有 status link 仍可读会话全量。 */
            peak->drops = 0U - s_spp.sessions[idx].drop_events;
        }
        memset(s_spp.peaks.tx, 0, sizeof(s_spp.peaks.tx));
        memset(s_spp.peaks.slot_inflight_hwm, 0, sizeof(s_spp.peaks.slot_inflight_hwm));
        s_spp.peaks.inflight_hwm = 0U;
        s_spp.peaks.merge_max = 0U;
        s_spp.peaks.pull_calls = 0U;
        s_spp.peaks.pull_bytes = 0U;
        s_spp.peaks.pull_chunked = 0U;
    } else {
        *out = s_spp.peaks;
        out->inflight = (uint8_t)s_spp.tx_stats.inflight; /* 描述符不超过四个。 */
        for (uint32_t idx = 0U; idx < SPP_SERVER_MAX_SESSIONS; ++idx) {
            out->rx[idx].connected = s_spp.sessions[idx].in_use;
            out->rx[idx].drops += s_spp.sessions[idx].drop_events;
        }
    }
    taskEXIT_CRITICAL(&s_spp_mux);
}

size_t spp_server_read(uint32_t handle, uint8_t *buf, size_t size)
{
    spp_server_session_t *session = NULL;
    size_t got = 0U;

    if ((buf == NULL) || (size == 0U)) {
        return 0U;
    }

    /* 登记期间槽不会被复用，也不会被 CLOSE 后的新连接 reset（QA-E-REVIEW 第 1 项）。 */
    session = spp_server_session_acquire(handle);
    if (session == NULL) {
        return 0U;
    }

    got = xStreamBufferReceive(session->rx, buf, size, 0);
    spp_server_session_release(session);
    return got;
}

uint32_t spp_server_dropped_events(void)
{
    uint32_t dropped = 0U;

    taskENTER_CRITICAL(&s_spp_mux);
    dropped = s_spp.evt_dropped;
    taskEXIT_CRITICAL(&s_spp_mux);
    return dropped;
}
