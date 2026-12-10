// 用经典 SPP 连接 RTK，维护 v1 报警链路和心跳。
// 控制任务独占会话、解析器和重连策略；BTC 回调只复制事件到静态队列。
#include "Link.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "DevProtoAlarm.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_spp_api.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define EVENT_COUNT        24U
#define CONTROL_RESERVE    8U
#define DATA_CHUNK         128U
#define BOOT_HOLDOFF_MS    5500U
#define PAGE_TIMEOUT_SLOTS 4096U
#define CLOSE_RETRY_MS     1000U
#define CLOSE_GIVEUP_MS    3000U
#define WRITE_TIMEOUT_MS   2000U

static const char *const s_tag = "link";

typedef enum {
    EVENT_INIT,
    EVENT_DISCOVERY,
    EVENT_CLIENT_INIT,
    EVENT_OPEN,
    EVENT_CLOSE,
    EVENT_DATA,
    EVENT_WRITE,
    EVENT_CONGESTION,
    EVENT_PIN,
    EVENT_CONFIRM,
    EVENT_GAP_DISC_RES,
    EVENT_GAP_DISC_STATE,
} event_type_t;

typedef struct {
    event_type_t type;
    uint32_t handle;
    uint32_t stream_index;
    esp_spp_status_t status;
    uint8_t addr[PEER_RC_ADDR_LEN];
    uint8_t scn;
    int8_t rssi;
    bool flag;
    size_t length;
    uint8_t data[DATA_CHUNK];
} link_event_t;

typedef enum { TRANSPORT_IDLE, TRANSPORT_SDP, TRANSPORT_CONNECT, TRANSPORT_CLOSE } transport_t;

static QueueHandle_t s_queue;
static StaticQueue_t s_queue_control;
static uint8_t s_queue_data[EVENT_COUNT * sizeof(link_event_t)];
static portMUX_TYPE s_overflow_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_control_drops;
static uint32_t s_callback_index; // 仅 BTC 任务访问，按开口事件重置
static uint32_t s_parser_index;
static uint32_t s_handle;
static uint32_t s_operation_handle;
static uint32_t s_close_sent_ms;
static uint32_t s_close_start_ms;
static uint32_t s_write_sent_ms;
static uint32_t s_heartbeat_ms;
static uint16_t s_sequence;
static bool s_ready;
static bool s_boot_wait = true;
static bool s_attempt_current;
static bool s_stopped;
static bool s_write_pending;
static bool s_congested;
static transport_t s_transport;
static alarm_logic_t s_logic;
static dev_proto_parser_t s_parser;
static bool s_has_local_mac;
static uint8_t s_local_mac[PEER_RC_ADDR_LEN];
static char s_local_name[DBG1_BT_NAME_MAX + 1U];
static bool s_scanning;
static uint8_t s_scan_count;
static dbg1_scan_entry_t s_scan_entries[LINK_SCAN_MAX_DEVICES];

/**
 * @brief 获取单调时钟低 32 位
 * @retval 自启动经过的时间，单位 ms
 */
static uint32_t now_ms(void)
{
    return (uint32_t)((uint64_t)esp_timer_get_time() / 1000U);
}

/**
 * @brief 检查蓝牙 SDK 调用是否成功入队
 * @param err: SDK 返回值
 * @param operation: 操作名称
 * @retval true 调用成功
 * @retval false 失败并记录日志
 */
static bool checked(esp_err_t err, const char *operation)
{
    if (err != ESP_OK) {
        ESP_LOGW(s_tag, "%s: %s", operation, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/**
 * @brief 非阻塞投递事件，保留队列空间给控制事件
 * @param event: 回调参数的值副本
 */
static void post_event(const link_event_t *event)
{
    if (event->type == EVENT_DATA && uxQueueSpacesAvailable(s_queue) <= CONTROL_RESERVE) {
        return;
    }
    if (xQueueSend(s_queue, event, 0) != pdPASS && event->type != EVENT_DATA) {
        portENTER_CRITICAL(&s_overflow_lock);
        ++s_control_drops;
        portEXIT_CRITICAL(&s_overflow_lock);
    }
}

/**
 * @brief 复制 SPP 事件或流字节到控制任务
 * @param type: SDK 事件类型
 * @param param: 仅在回调内有效的事件数据
 */
static void spp_callback(esp_spp_cb_event_t type, esp_spp_cb_param_t *param)
{
    link_event_t event = {0};
    switch (type) {
    case ESP_SPP_INIT_EVT:
        event.type = EVENT_INIT;
        event.status = param->init.status;
        break;
    case ESP_SPP_DISCOVERY_COMP_EVT:
        event.type = EVENT_DISCOVERY;
        event.status = param->disc_comp.status;
        if (event.status == ESP_SPP_SUCCESS && param->disc_comp.scn_num > 0U) {
            event.scn = param->disc_comp.scn[0];
        }
        break;
    case ESP_SPP_CL_INIT_EVT:
        event.type = EVENT_CLIENT_INIT;
        event.status = param->cl_init.status;
        if (event.status == ESP_SPP_SUCCESS) {
            event.handle = param->cl_init.handle;
        }
        break;
    case ESP_SPP_OPEN_EVT:
        event.type = EVENT_OPEN;
        event.handle = param->open.handle;
        event.status = param->open.status;
        memcpy(event.addr, param->open.rem_bda, sizeof(event.addr));
        s_callback_index = 0;
        break;
    case ESP_SPP_CLOSE_EVT:
        event.type = EVENT_CLOSE;
        event.handle = param->close.handle;
        event.status = param->close.status;
        event.flag = param->close.async;
        break;
    case ESP_SPP_DATA_IND_EVT:
        event.type = EVENT_DATA;
        event.handle = param->data_ind.handle;
        for (size_t offset = 0; offset < param->data_ind.len; offset += event.length) {
            const size_t remaining = param->data_ind.len - offset;
            event.length = remaining < sizeof(event.data) ? remaining : sizeof(event.data);
            event.stream_index = s_callback_index++;
            memcpy(event.data, param->data_ind.data + offset, event.length);
            post_event(&event);
        }
        return;
    case ESP_SPP_WRITE_EVT:
        event.type = EVENT_WRITE;
        event.handle = param->write.handle;
        event.status = param->write.status;
        event.flag = param->write.cong;
        break;
    case ESP_SPP_CONG_EVT:
        event.type = EVENT_CONGESTION;
        event.handle = param->cong.handle;
        event.flag = param->cong.cong;
        break;
    default:
        return;
    }
    post_event(&event);
}

static void extract_gap_name(const esp_bt_gap_cb_param_t *param, uint8_t *out, size_t cap,
                             size_t *out_len, int8_t *out_rssi)
{
    *out_len = 0U;
    *out_rssi = -127;
    for (int i = 0; i < param->disc_res.num_prop; ++i) {
        const esp_bt_gap_dev_prop_t *prop = &param->disc_res.prop[i];
        if (prop->type == ESP_BT_GAP_DEV_PROP_RSSI && prop->val != NULL) {
            *out_rssi = *(const int8_t *)prop->val;
        } else if (prop->type == ESP_BT_GAP_DEV_PROP_BDNAME && prop->val != NULL && prop->len > 0) {
            size_t n = (size_t)prop->len;
            if (n > cap) {
                n = cap;
            }
            memcpy(out, prop->val, n);
            *out_len = n;
        } else if (prop->type == ESP_BT_GAP_DEV_PROP_EIR && prop->val != NULL && *out_len == 0U) {
            uint8_t eir_len = 0U;
            uint8_t *eir_name = esp_bt_gap_resolve_eir_data(
                (uint8_t *)prop->val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &eir_len);
            if (eir_name == NULL) {
                eir_name = esp_bt_gap_resolve_eir_data(
                    (uint8_t *)prop->val, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &eir_len);
            }
            if (eir_name != NULL && eir_len > 0U) {
                size_t n = (size_t)eir_len;
                if (n > cap) {
                    n = cap;
                }
                memcpy(out, eir_name, n);
                *out_len = n;
            }
        }
    }
}

/**
 * @brief 将底层配对与扫描事件转交控制任务处理
 * @param type: SDK 事件类型
 * @param param: 仅在回调内有效的事件数据
 */
static void gap_callback(esp_bt_gap_cb_event_t type, esp_bt_gap_cb_param_t *param)
{
    link_event_t event = {0};
    switch (type) {
    case ESP_BT_GAP_PIN_REQ_EVT:
        event.type = EVENT_PIN;
        event.flag = param->pin_req.min_16_digit;
        memcpy(event.addr, param->pin_req.bda, sizeof(event.addr));
        break;
    case ESP_BT_GAP_CFM_REQ_EVT:
        event.type = EVENT_CONFIRM;
        memcpy(event.addr, param->cfm_req.bda, sizeof(event.addr));
        break;
    case ESP_BT_GAP_DISC_RES_EVT:
        event.type = EVENT_GAP_DISC_RES;
        memcpy(event.addr, param->disc_res.bda, sizeof(event.addr));
        extract_gap_name(param, event.data, DBG1_SCAN_NAME_MAX, &event.length, &event.rssi);
        break;
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        event.type = EVENT_GAP_DISC_STATE;
        event.flag = param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED;
        break;
    default:
        return;
    }
    post_event(&event);
}

/**
 * @brief 检查事件地址是否为已配置目标
 * @param addr: 事件中的对端地址
 * @retval true 与当前目标相同且未关机
 */
static bool matches_target(const uint8_t addr[PEER_RC_ADDR_LEN])
{
    uint8_t target[PEER_RC_ADDR_LEN];
    return !s_stopped && peer_rc_get_target(target) && memcmp(addr, target, sizeof(target)) == 0;
}

/**
 * @brief 调用蓝牙 SDK 执行重连策略动作
 * @param action: 当前动作和服务频道
 * @param now: 当前毫秒时刻
 */
static void execute_action(peer_rc_action_t action, uint32_t now)
{
    uint8_t target[PEER_RC_ADDR_LEN];
    if (action.type == PEER_RC_ACT_NONE || !peer_rc_get_target(target)) {
        return;
    }
    if (action.type == PEER_RC_ACT_START_SDP) {
        if (!checked(esp_spp_start_discovery(target), "SDP start")) {
            (void)peer_rc_on_sdp_result(false, 0U, now);
            return;
        }
        s_transport = TRANSPORT_SDP;
    } else if (action.type == PEER_RC_ACT_CONNECT) {
        if (!checked(esp_spp_connect(ESP_SPP_SEC_NONE, ESP_SPP_ROLE_MASTER, action.scn, target),
                     "SPP connect")) {
            (void)peer_rc_on_connect_failed(now);
            return;
        }
        s_transport = TRANSPORT_CONNECT;
    }
    s_attempt_current = true;
    s_operation_handle = 0;
}

/**
 * @brief 立即发起 SPP 断开，等待 SDK 确认
 * @param handle: 要断开的会话句柄
 * @param now: 当前毫秒时刻
 */
static void request_close(uint32_t handle, uint32_t now)
{
    if (s_transport != TRANSPORT_CLOSE || s_operation_handle != handle) {
        s_close_start_ms = now;
    }
    s_transport = TRANSPORT_CLOSE;
    s_operation_handle = handle;
    s_close_sent_ms = now;
    // 链路已被协议栈丢弃时 disconnect 会失败且不再有 CLOSE_EVT；视为已断开，避免卡死在 CLOSE。
    if (handle == 0U || !checked(esp_spp_disconnect(handle), "SPP disconnect")) {
        s_transport = TRANSPORT_IDLE;
        s_operation_handle = 0U;
    }
}

/**
 * @brief 丢弃当前会话数据并进入断链状态
 * @param now: 当前毫秒时刻
 * @retval 旧会话句柄，0 表示没有会话
 */
static uint32_t end_session(uint32_t now)
{
    const uint32_t handle = s_handle;
    s_handle = 0;
    alarm_logic_close(&s_logic, now);
    if (handle != 0U) {
        (void)peer_rc_on_close(now);
    }
    return handle;
}

/**
 * @brief 只在当前尝试成功时接受已开通的 SPP 会话
 * @param event: OPEN 事件
 * @param now: 当前毫秒时刻
 */
static void process_open(const link_event_t *event, uint32_t now)
{
    const bool expected = s_transport == TRANSPORT_CONNECT && event->handle == s_operation_handle;
    if (expected) {
        s_transport = TRANSPORT_IDLE;
        if (event->status != ESP_SPP_SUCCESS) {
            (void)peer_rc_on_connect_failed(now);
            return;
        }
        if (s_attempt_current && matches_target(event->addr)) {
            (void)peer_rc_on_open(now);
            peer_rc_status_t status = {0};
            peer_rc_get_status(now, &status);
            if (status.state == PEER_RC_STATE_CONNECTED) {
                s_handle = event->handle;
                s_write_pending = false;
                s_congested = false;
                s_parser_index = 0;
                dev_proto_parser_init(&s_parser);
                alarm_logic_open(&s_logic, now);
                s_heartbeat_ms = now - DEV_PROTO_ALARM_PUSH_PERIOD_MS;
                ESP_LOGI(s_tag, "SPP connected handle=%" PRIu32, s_handle);
                return;
            }
        }
    }
    if (event->status == ESP_SPP_SUCCESS) {
        if (s_transport == TRANSPORT_IDLE) {
            request_close(event->handle, now);
        } else {
            checked(esp_spp_disconnect(event->handle), "close unexpected SPP session");
        }
    }
}

/**
 * @brief 处理 SDK 关闭结果并推进策略
 * @param event: CLOSE 事件
 * @param now: 当前毫秒时刻
 */
static void process_close(const link_event_t *event, uint32_t now)
{
    if (s_handle != 0U && event->handle == s_handle) {
        end_session(now);
        ESP_LOGI(s_tag, "SPP closed");
    } else if (s_transport == TRANSPORT_CONNECT && s_operation_handle != 0U &&
               event->handle == s_operation_handle) {
        s_transport = TRANSPORT_IDLE;
        (void)peer_rc_on_connect_failed(now);
    } else if (s_transport == TRANSPORT_CLOSE &&
               (event->handle == s_operation_handle ||
                (!event->flag && event->status == ESP_SPP_NO_CONNECTION && event->handle == 0U))) {
        s_transport = TRANSPORT_IDLE;
    }
}

/**
 * @brief 将当前会话的连续字节交给协议解析器
 * @param event: 已复制的流字节块
 * @param now: 当前毫秒时刻
 */
static void receive_data(const link_event_t *event, uint32_t now)
{
    if (s_handle == 0U || event->handle != s_handle) {
        return;
    }
    if (event->stream_index != s_parser_index) {
        // 丢块时重置半帧，避免把缺口两端当作连续流。
        dev_proto_parser_init(&s_parser);
    }
    s_parser_index = event->stream_index + 1U;
    for (size_t i = 0; i < event->length; ++i) {
        dev_proto_frame_t frame;
        uint8_t level = 0;
        if (dev_proto_parser_feed(&s_parser, event->data[i], &frame) == DEV_PROTO_PARSE_FRAME &&
            alarm_logic_decode(&frame, &level)) {
            alarm_logic_receive(&s_logic, level, now);
        }
    }
}

/**
 * @brief 分派控制或数据事件
 * @param event: 队列中取出的事件
 * @param now: 当前毫秒时刻
 */
static void process_event(link_event_t *event, uint32_t now)
{
    switch (event->type) {
    case EVENT_INIT:
        s_ready = event->status == ESP_SPP_SUCCESS;
        if (s_ready) {
            // 4096 × 0.625 ms，缩短目标离线时的 page 等待。
            checked(esp_bt_gap_set_page_timeout(PAGE_TIMEOUT_SLOTS), "page timeout");
        } else {
            ESP_LOGE(s_tag, "SPP init status=%d", (int)event->status);
        }
        break;
    case EVENT_DISCOVERY:
        if (s_transport == TRANSPORT_SDP) {
            s_transport = TRANSPORT_IDLE;
            if (s_attempt_current) {
                const bool found = event->status == ESP_SPP_SUCCESS && event->scn != 0U;
                execute_action(peer_rc_on_sdp_result(found, event->scn, now), now);
            }
        }
        break;
    case EVENT_CLIENT_INIT:
        if (s_transport == TRANSPORT_CONNECT) {
            if (event->status == ESP_SPP_SUCCESS) {
                s_operation_handle = event->handle;
            } else {
                s_transport = TRANSPORT_IDLE;
                (void)peer_rc_on_connect_failed(now);
            }
        }
        break;
    case EVENT_OPEN:
        process_open(event, now);
        break;
    case EVENT_CLOSE:
        process_close(event, now);
        break;
    case EVENT_DATA:
        receive_data(event, now);
        break;
    case EVENT_WRITE:
        if (event->handle == s_handle) {
            s_write_pending = false;
            s_congested = event->flag;
            if (event->status != ESP_SPP_SUCCESS) {
                ESP_LOGW(s_tag, "SPP write status=%d", (int)event->status);
            }
        }
        break;
    case EVENT_CONGESTION:
        if (event->handle == s_handle) {
            s_congested = event->flag;
        }
        break;
    case EVENT_PIN: {
        esp_bt_pin_code_t pin = {'1', '2', '3', '4'};
        checked(
            esp_bt_gap_pin_reply(event->addr, !event->flag && matches_target(event->addr), 4U, pin),
            "PIN reply");
        break;
    }
    case EVENT_CONFIRM:
        checked(esp_bt_gap_ssp_confirm_reply(event->addr, matches_target(event->addr)),
                "SSP confirm");
        break;
    case EVENT_GAP_DISC_STATE:
        s_scanning = event->flag;
        break;
    case EVENT_GAP_DISC_RES: {
        size_t idx = s_scan_count;
        for (size_t i = 0U; i < s_scan_count; ++i) {
            if (memcmp(s_scan_entries[i].mac, event->addr, PEER_RC_ADDR_LEN) == 0) {
                idx = i;
                break;
            }
        }
        if (idx == s_scan_count && s_scan_count < LINK_SCAN_MAX_DEVICES) {
            memset(&s_scan_entries[idx], 0, sizeof(s_scan_entries[idx]));
            memcpy(s_scan_entries[idx].mac, event->addr, PEER_RC_ADDR_LEN);
            s_scan_entries[idx].rssi = event->rssi;
            ++s_scan_count;
        }
        if (idx < s_scan_count) {
            if (event->rssi != -127) {
                s_scan_entries[idx].rssi = event->rssi;
            }
            if (event->length > 0U) {
                size_t n = event->length;
                if (n > DBG1_SCAN_NAME_MAX) {
                    n = DBG1_SCAN_NAME_MAX;
                }
                memcpy(s_scan_entries[idx].name, event->data, n);
                s_scan_entries[idx].name[n] = '\0';
            }
        }
        break;
    }
    default:
        break;
    }
}

/**
 * @brief 尝试发送一帧 v1 心跳
 * @param now: 当前毫秒时刻
 * @param power: 当前电源状态
 * @param sounding: 当前是否处于非静音音型
 */
static void send_heartbeat(uint32_t now, power_status_t power, bool sounding)
{
    if (s_write_pending && now - s_write_sent_ms >= WRITE_TIMEOUT_MS) {
        // WRITE_EVT 可能因队列高水位被丢弃；超时后允许下一帧心跳。
        s_write_pending = false;
    }
    if (s_handle == 0U || s_write_pending || s_congested ||
        now - s_heartbeat_ms < DEV_PROTO_ALARM_PUSH_PERIOD_MS) {
        return;
    }
    s_heartbeat_ms = now;
    const dev_proto_alarm_heartbeat_t heartbeat = {
        .seq = s_sequence, .battery_pct = power.battery_pct, .local_state = sounding ? 1U : 0U};
    uint8_t payload[DEV_PROTO_ALARM_HEARTBEAT_LEN];
    const size_t payload_len =
        dev_proto_alarm_encode_heartbeat(&heartbeat, payload, sizeof(payload));
    if (payload_len != sizeof(payload)) {
        ESP_LOGE(s_tag, "heartbeat encode failed");
        return;
    }
    payload[4] = (uint8_t)((power.charging ? 1U : 0U) | (power.usb_present ? 2U : 0U) |
                           (power.battery_pct < 15U ? 8U : 0U));
    uint8_t bytes[DEV_PROTO_HEADER_LEN + DEV_PROTO_ALARM_HEARTBEAT_LEN + DEV_PROTO_CRC_LEN];
    size_t length = 0;
    if (dev_proto_frame_build(bytes, sizeof(bytes), DEV_PROTO_ALARM_MSG_HEARTBEAT,
                              DEV_PROTO_SENDER_ALARM, DEV_PROTO_TYPE_PUSH, payload, payload_len,
                              &length) != DEV_PROTO_OK) {
        ESP_LOGE(s_tag, "heartbeat frame build failed");
        return;
    }
    // 心跳帧长度远小于 INT_MAX；写完成前等待 SDK 回调，避免堆积写请求。
    if (checked(esp_spp_write(s_handle, (int)length, bytes), "heartbeat write")) {
        s_write_pending = true;
        s_write_sent_ms = now;
        ++s_sequence;
    }
}

/**
 * @brief 推进重连并避免 SDK 操作串线
 * @param now: 当前毫秒时刻
 */
static void poll_reconnect(uint32_t now)
{
    if (!s_ready || s_scanning || s_boot_wait) {
        // RTK 的旧 ACL 最长约 5 s 才释放，复位后的首连留出余量；扫描期间暂停重连。
        if (!s_ready || s_scanning || now < BOOT_HOLDOFF_MS) {
            return;
        }
        s_boot_wait = false;
    }
    peer_rc_status_t status = {0};
    peer_rc_get_status(now, &status);
    if (s_transport != TRANSPORT_IDLE) {
        // SDP 回调不带 MAC；上一操作收尾前不投递新的 SDK 操作。
        if (status.state == PEER_RC_STATE_DISCOVERING || status.state == PEER_RC_STATE_CONNECTING) {
            (void)peer_rc_poll(now);
            peer_rc_get_status(now, &status);
        }
        // 回调丢失导致重连器超时进 BACKOFF，或换绑清回 IDLE 时，释放卡死的传输态。
        if (s_transport != TRANSPORT_CLOSE &&
            (status.state == PEER_RC_STATE_BACKOFF || status.state == PEER_RC_STATE_IDLE)) {
            ESP_LOGW(s_tag, "transport %d reset on rc state %d", (int)s_transport,
                     (int)status.state);
            s_transport = TRANSPORT_IDLE;
            s_operation_handle = 0U;
            s_attempt_current = false;
        } else {
            return;
        }
    }
    peer_rc_action_t action = {0};
    if (status.state == PEER_RC_STATE_IDLE) {
        (void)peer_rc_start(now, &action);
    } else {
        action = peer_rc_poll(now);
    }
    execute_action(action, now);
}

void link_init(const uint8_t target[PEER_RC_ADDR_LEN])
{
    if (!peer_rc_init(esp_random())) {
        ESP_LOGE(s_tag, "reconnect config failed");
        return;
    }
    if (target != NULL) {
        peer_rc_set_target(target);
    } else {
        ESP_LOGI(s_tag, "No target. Use pair <AA:BB:CC:DD:EE:FF>");
    }
    s_queue = xQueueCreateStatic(EVENT_COUNT, sizeof(link_event_t), s_queue_data, &s_queue_control);
    if (s_queue == NULL) {
        ESP_LOGE(s_tag, "SPP event queue failed");
        return;
    }
    esp_bt_controller_config_t controller = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    esp_bluedroid_config_t bluedroid = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    if (!checked(esp_bt_controller_mem_release(ESP_BT_MODE_BLE), "release BLE memory") ||
        !checked(esp_bt_controller_init(&controller), "BT controller init") ||
        !checked(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT), "BT controller enable") ||
        !checked(esp_bluedroid_init_with_cfg(&bluedroid), "Bluedroid init") ||
        !checked(esp_bluedroid_enable(), "Bluedroid enable") ||
        !checked(esp_bt_gap_register_callback(gap_callback), "GAP callback") ||
        !checked(esp_spp_register_callback(spp_callback), "SPP callback")) {
        return;
    }
    const uint8_t *addr = esp_bt_dev_get_address();
    if (addr == NULL) {
        ESP_LOGE(s_tag, "BT address unavailable");
        return;
    }
    char name[sizeof("P2SPK-XXXXXX")];
    snprintf(name, sizeof(name), "P2SPK-%02X%02X%02X", (unsigned)addr[3], (unsigned)addr[4],
             (unsigned)addr[5]);
    memcpy(s_local_mac, addr, sizeof(s_local_mac));
    s_has_local_mac = true;
    snprintf(s_local_name, sizeof(s_local_name), "%s", name);
    esp_bt_io_cap_t capability = ESP_BT_IO_CAP_NONE;
    if (!checked(
            esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability, sizeof(capability)),
            "SSP capability") ||
        !checked(esp_bt_gap_set_device_name(name), "BT name")) {
        return;
    }
    const esp_spp_cfg_t spp = {.mode = ESP_SPP_MODE_CB, .enable_l2cap_ertm = true};
    if (checked(esp_spp_enhanced_init(&spp), "SPP init")) {
        ESP_LOGI(s_tag, "BT name %s", name);
    }
}

void link_set_target(const uint8_t target[PEER_RC_ADDR_LEN])
{
    if (s_scanning) {
        link_scan_stop();
    }
    if ((target == NULL && !peer_rc_has_target()) || (target != NULL && matches_target(target))) {
        return;
    }
    const uint32_t now = now_ms();
    const uint32_t handle = end_session(now);
    s_attempt_current = false;
    // 手动换绑开始新的监测会话；旧目标的掉线不属于新目标。
    s_logic = (alarm_logic_t){0};
    if (target == NULL) {
        peer_rc_clear_target();
    } else {
        peer_rc_set_target(target);
    }
    if (handle != 0U) {
        request_close(handle, now);
    }
}

alarm_tone_t link_poll(power_status_t power, alarm_tone_t test_tone, bool audio_enabled)
{
    if (s_queue != NULL) {
        link_event_t event;
        for (size_t count = 0; count < EVENT_COUNT && xQueueReceive(s_queue, &event, 0) == pdPASS;
             ++count) {
            process_event(&event, now_ms());
        }
    }
    const uint32_t now = now_ms();
    const alarm_output_t output = alarm_logic_poll(&s_logic, now, peer_rc_has_target(), s_stopped);
    if (output.disconnect && s_handle != 0U) {
        ESP_LOGW(s_tag, "0x40 receive timeout");
        request_close(end_session(now), now);
    } else if (s_transport == TRANSPORT_CLOSE && now - s_close_start_ms >= CLOSE_GIVEUP_MS) {
        // 多次重试仍无 CLOSE_EVT：放弃等待，交回重连流程。
        ESP_LOGW(s_tag, "SPP close not confirmed, give up");
        s_transport = TRANSPORT_IDLE;
        s_operation_handle = 0U;
    } else if (s_transport == TRANSPORT_CLOSE && now - s_close_sent_ms >= CLOSE_RETRY_MS) {
        request_close(s_operation_handle, now);
    }
    if (output.reconnect) {
        poll_reconnect(now);
    }
    const alarm_tone_t tone = (test_tone != ALARM_TONE_SILENT) ? test_tone : output.tone;
    if (!s_stopped) {
        send_heartbeat(now, power, audio_enabled && tone != ALARM_TONE_SILENT);
    }
    return s_stopped ? ALARM_TONE_SILENT : tone;
}

void link_stop(void)
{
    if (s_scanning) {
        link_scan_stop();
    }
    const uint32_t now = now_ms();
    s_stopped = true;
    s_attempt_current = false;
    const uint32_t handle = end_session(now);
    peer_rc_stop();
    if (handle != 0U) {
        request_close(handle, now);
    }
}

void link_print_status(void)
{
    const uint32_t now = now_ms();
    peer_rc_status_t status = {0};
    peer_rc_get_status(now, &status);
    printf("SPP=%s reconnect=%s target=", s_handle != 0U ? "connected" : "disconnected",
           peer_rc_state_name(status.state));
    if (status.has_target) {
        const uint8_t *addr = status.target;
        printf("%02X:%02X:%02X:%02X:%02X:%02X\n", (unsigned)addr[0], (unsigned)addr[1],
               (unsigned)addr[2], (unsigned)addr[3], (unsigned)addr[4], (unsigned)addr[5]);
    } else {
        printf("none\n");
    }
    portENTER_CRITICAL(&s_overflow_lock);
    const uint32_t dropped = s_control_drops;
    portEXIT_CRITICAL(&s_overflow_lock);
    printf("attempts=%" PRIu32 " sdp=%" PRIu32 " failures=%" PRIu32 " connects=%" PRIu32
           " disconnects=%" PRIu32 " next_ms=%" PRIu32 " control_drops=%" PRIu32 "\n",
           status.attempts, status.sdp_queries, status.failures, status.connects,
           status.disconnects, status.next_attempt_in_ms, dropped);
    if (s_logic.seen_status) {
        printf("0x40 age=%" PRIu32 " ms\n", now - s_logic.last_status_ms);
    } else {
        printf("0x40 none\n");
    }
}

void link_get_status(link_status_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->has_local_mac = s_has_local_mac;
    if (s_has_local_mac) {
        memcpy(out->local_mac, s_local_mac, sizeof(out->local_mac));
        snprintf(out->local_name, sizeof(out->local_name), "%s", s_local_name);
    }
    out->spp_connected = s_handle != 0U;
    out->scanning = s_scanning;
    out->scan_count = s_scan_count;
    if (s_queue != NULL) {
        const uint32_t now = now_ms();
        peer_rc_status_t status = {0};
        peer_rc_get_status(now, &status);
        out->rc_state = (uint8_t)status.state;
        out->has_target = status.has_target;
        if (status.has_target) {
            memcpy(out->target_mac, status.target, sizeof(out->target_mac));
        }
        out->attempts = status.attempts;
        out->sdp_queries = status.sdp_queries;
        out->failures = status.failures;
        out->connects = status.connects;
        out->disconnects = status.disconnects;
        out->next_attempt_ms = status.next_attempt_in_ms;
        out->seen_status = s_logic.seen_status;
        if (s_logic.seen_status) {
            out->last_status_age_ms = now - s_logic.last_status_ms;
        }
    }
    portENTER_CRITICAL(&s_overflow_lock);
    out->control_drops = s_control_drops;
    portEXIT_CRITICAL(&s_overflow_lock);
}

bool link_scan_start(uint8_t duration_s)
{
    if (!s_ready || s_stopped) {
        return false;
    }
    if (s_scanning) {
        (void)esp_bt_gap_cancel_discovery();
        s_scanning = false;
    }
    if (duration_s < 2U) {
        duration_s = 2U;
    } else if (duration_s > 15U) {
        duration_s = 15U;
    }
    // GAP 扫描时长单位为 1.28 s，有效范围 1..48（这里限制在 2..12）。
    uint8_t inq_len = (uint8_t)(((unsigned)duration_s * 100U + 127U) / 128U);
    if (inq_len < 1U) {
        inq_len = 1U;
    } else if (inq_len > 12U) {
        inq_len = 12U;
    }
    s_scan_count = 0U;
    if (!checked(esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, inq_len, 0),
                 "GAP discovery start")) {
        return false;
    }
    s_scanning = true;
    return true;
}

void link_scan_stop(void)
{
    if (s_ready && s_scanning) {
        (void)checked(esp_bt_gap_cancel_discovery(), "GAP discovery cancel");
    }
    s_scanning = false;
}

uint8_t link_scan_results(bool *scanning, dbg1_scan_entry_t *out, uint8_t max_count)
{
    if (scanning != NULL) {
        *scanning = s_scanning;
    }
    if (out != NULL && max_count > 0U && s_scan_count > 0U) {
        const uint8_t copy_n = s_scan_count < max_count ? s_scan_count : max_count;
        memcpy(out, s_scan_entries, (size_t)copy_n * sizeof(dbg1_scan_entry_t));
    }
    return s_scan_count;
}
