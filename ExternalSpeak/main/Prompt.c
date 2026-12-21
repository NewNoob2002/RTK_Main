// 实现 ExternalSpeak 本地提示音调度队列、常量音效表及纯函数频率计算。
// 无平台依赖、无堆分配；每个状态实例由单个调用者独占。
#include "Prompt.h"

#include <math.h>
#include <string.h>

#define ARRAY_COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
    prompt_id_t id;
    uint32_t interval_ms;
    uint32_t max_duration_ms;
} prompt_state_cfg_t;

// 全部非停顿段频率严格落在 500–1500 Hz，每条总时长 ≤ 1000 ms（置于 .rodata）。
static const prompt_segment_t s_seg_boot[] = {
    {523U, 120U}, {0U, 20U}, {659U, 120U}, {0U, 20U}, {784U, 120U}};
static const prompt_segment_t s_seg_shutdown[] = {
    {784U, 120U}, {0U, 20U}, {659U, 120U}, {0U, 20U}, {523U, 160U}};
static const prompt_segment_t s_seg_no_target[] = {{660U, 150U}};
static const prompt_segment_t s_seg_pairing[] = {{880U, 80U}};
static const prompt_segment_t s_seg_pair_ok[] = {{660U, 100U}, {0U, 20U}, {990U, 140U}};
static const prompt_segment_t s_seg_pair_fail[] = {{520U, 120U}, {0U, 80U}, {520U, 120U}};
static const prompt_segment_t s_seg_connected[] = {{990U, 80U}, {0U, 60U}, {990U, 80U}};
static const prompt_segment_t s_seg_disconnected[] = {{880U, 100U}, {0U, 20U}, {660U, 140U}};
static const prompt_segment_t s_seg_unpaired[] = {
    {990U, 150U}, {0U, 20U}, {740U, 150U}, {0U, 20U}, {520U, 220U}};
static const prompt_segment_t s_seg_rtk_pair_win[] = {{1320U, 60U}};
static const prompt_segment_t s_seg_low_batt[] = {
    {500U, 90U}, {0U, 70U}, {500U, 90U}, {0U, 70U}, {500U, 90U}};
static const prompt_segment_t s_seg_charge_in[] = {{784U, 100U}};
static const prompt_segment_t s_seg_charge_full[] = {{784U, 90U}, {0U, 60U}, {784U, 90U}};

static const prompt_clip_t s_clips[PROMPT_COUNT] = {
    [PROMPT_NONE] = {NULL, 0U},
    [PROMPT_BOOT] = {s_seg_boot, (uint8_t)ARRAY_COUNT(s_seg_boot)},
    [PROMPT_SHUTDOWN] = {s_seg_shutdown, (uint8_t)ARRAY_COUNT(s_seg_shutdown)},
    [PROMPT_NO_TARGET] = {s_seg_no_target, (uint8_t)ARRAY_COUNT(s_seg_no_target)},
    [PROMPT_PAIRING] = {s_seg_pairing, (uint8_t)ARRAY_COUNT(s_seg_pairing)},
    [PROMPT_PAIR_OK] = {s_seg_pair_ok, (uint8_t)ARRAY_COUNT(s_seg_pair_ok)},
    [PROMPT_PAIR_FAIL] = {s_seg_pair_fail, (uint8_t)ARRAY_COUNT(s_seg_pair_fail)},
    [PROMPT_CONNECTED] = {s_seg_connected, (uint8_t)ARRAY_COUNT(s_seg_connected)},
    [PROMPT_DISCONNECTED] = {s_seg_disconnected, (uint8_t)ARRAY_COUNT(s_seg_disconnected)},
    [PROMPT_UNPAIRED] = {s_seg_unpaired, (uint8_t)ARRAY_COUNT(s_seg_unpaired)},
    [PROMPT_RTK_PAIR_WIN] = {s_seg_rtk_pair_win, (uint8_t)ARRAY_COUNT(s_seg_rtk_pair_win)},
    [PROMPT_LOW_BATT] = {s_seg_low_batt, (uint8_t)ARRAY_COUNT(s_seg_low_batt)},
    [PROMPT_CHARGE_IN] = {s_seg_charge_in, (uint8_t)ARRAY_COUNT(s_seg_charge_in)},
    [PROMPT_CHARGE_FULL] = {s_seg_charge_full, (uint8_t)ARRAY_COUNT(s_seg_charge_full)},
};

static const char *const s_names[PROMPT_COUNT] = {
    [PROMPT_NONE] = "none",
    [PROMPT_BOOT] = "boot",
    [PROMPT_SHUTDOWN] = "shutdown",
    [PROMPT_NO_TARGET] = "no_target",
    [PROMPT_PAIRING] = "pairing",
    [PROMPT_PAIR_OK] = "pair_ok",
    [PROMPT_PAIR_FAIL] = "pair_fail",
    [PROMPT_CONNECTED] = "connected",
    [PROMPT_DISCONNECTED] = "disconnected",
    [PROMPT_UNPAIRED] = "unpaired",
    [PROMPT_RTK_PAIR_WIN] = "rtk_pair_win",
    [PROMPT_LOW_BATT] = "low_batt",
    [PROMPT_CHARGE_IN] = "charge_in",
    [PROMPT_CHARGE_FULL] = "charge_full",
};

static const uint32_t s_min_interval_ms[PROMPT_COUNT] = {
    [PROMPT_NONE] = 0U,
    [PROMPT_BOOT] = 0U,
    [PROMPT_SHUTDOWN] = 0U,
    [PROMPT_NO_TARGET] = 30000U,
    [PROMPT_PAIRING] = 3000U,
    [PROMPT_PAIR_OK] = 0U,
    [PROMPT_PAIR_FAIL] = 10000U,
    [PROMPT_CONNECTED] = 5000U,
    [PROMPT_DISCONNECTED] = 10000U,
    [PROMPT_UNPAIRED] = 0U,
    [PROMPT_RTK_PAIR_WIN] = 10000U,
    [PROMPT_LOW_BATT] = 300000U,
    [PROMPT_CHARGE_IN] = 30000U,
    [PROMPT_CHARGE_FULL] = 30000U,
};

static const prompt_state_cfg_t s_state_cfgs[PROMPT_STATE_COUNT] = {
    [PROMPT_STATE_NO_TARGET] = {PROMPT_NO_TARGET, 30000U, 300000U},
    [PROMPT_STATE_PAIRING] = {PROMPT_PAIRING, 3000U, 60000U},
    [PROMPT_STATE_LOW_BATT] = {PROMPT_LOW_BATT, 300000U, 1800000U},
};

/**
 * @brief 判断提示音编号是否有效（不含 PROMPT_NONE）
 * @param id: 提示音编号
 * @retval true 有效
 */
static bool valid_id(prompt_id_t id)
{
    return (unsigned)id > (unsigned)PROMPT_NONE && (unsigned)id < (unsigned)PROMPT_COUNT;
}

/**
 * @brief 分配下一个非零提示序号
 * @param state: 独占调度状态
 * @retval 非零序号
 */
static uint32_t next_seq(prompt_state_t *state)
{
    ++state->next_seq;
    if (state->next_seq == 0U) {
        state->next_seq = 1U;
    }
    return state->next_seq;
}

/**
 * @brief 清空整个队列并重置当前在播项
 * @param state: 独占调度状态
 */
static void clear_all(prompt_state_t *state)
{
    state->head = 0U;
    state->count = 0U;
    state->active_id = PROMPT_NONE;
    state->active_seq = 0U;
}

/**
 * @brief 从队列中移除所有非 SHUTDOWN 项，若当前在播项也不是 SHUTDOWN 则一并清除
 * @param state: 独占调度状态
 */
static void clear_non_shutdown(prompt_state_t *state)
{
    prompt_id_t kept[PROMPT_QUEUE_CAP];
    uint8_t kept_count = 0U;
    for (uint8_t i = 0U; i < state->count; ++i) {
        const prompt_id_t item = state->queue[(state->head + i) % PROMPT_QUEUE_CAP];
        if (item == PROMPT_SHUTDOWN) {
            kept[kept_count++] = item;
        }
    }
    state->head = 0U;
    state->count = kept_count;
    for (uint8_t i = 0U; i < kept_count; ++i) {
        state->queue[i] = kept[i];
    }
    if (state->active_id != PROMPT_SHUTDOWN) {
        state->active_id = PROMPT_NONE;
        state->active_seq = 0U;
    }
}

/**
 * @brief 从队列与当前在播项中移除指定提示音编号
 * @param state: 独占调度状态
 * @param id: 要移除的编号
 */
static void remove_id(prompt_state_t *state, prompt_id_t id)
{
    prompt_id_t kept[PROMPT_QUEUE_CAP];
    uint8_t kept_count = 0U;
    for (uint8_t i = 0U; i < state->count; ++i) {
        const prompt_id_t item = state->queue[(state->head + i) % PROMPT_QUEUE_CAP];
        if (item != id) {
            kept[kept_count++] = item;
        }
    }
    state->head = 0U;
    state->count = kept_count;
    for (uint8_t i = 0U; i < kept_count; ++i) {
        state->queue[i] = kept[i];
    }
    if (state->active_id == id) {
        state->active_id = PROMPT_NONE;
        state->active_seq = 0U;
    }
}

/**
 * @brief 推进所有活跃的状态型提示计时与重复入队
 * @param state: 独占调度状态
 * @param now_ms: 当前单调毫秒时刻
 */
static void service_states(prompt_state_t *state, uint32_t now_ms)
{
    for (unsigned k = 0U; k < (unsigned)PROMPT_STATE_COUNT; ++k) {
        prompt_repeat_t *st = &state->states[k];
        if (!st->active || st->expired) {
            continue;
        }
        const prompt_state_cfg_t *cfg = &s_state_cfgs[k];
        if ((uint32_t)(now_ms - st->start_ms) >= cfg->max_duration_ms) {
            st->expired = true;
            continue;
        }
        if ((uint32_t)(now_ms - st->last_emit_ms) >= cfg->interval_ms) {
            st->last_emit_ms = now_ms;
            (void)prompt_post(state, cfg->id, now_ms);
        }
    }
}

void prompt_set_enabled(prompt_state_t *state, bool enabled)
{
    if (state == NULL) {
        return;
    }
    state->disabled = !enabled;
    if (!enabled) {
        clear_non_shutdown(state);
    }
}

bool prompt_post(prompt_state_t *state, prompt_id_t id, uint32_t now_ms)
{
    if (state == NULL || !valid_id(id)) {
        return false;
    }
    if (id == PROMPT_SHUTDOWN) {
        // 关机提示不受开关与高优先级限制，立即抢占队列中的非关机项。
        clear_non_shutdown(state);
        if (state->active_id == PROMPT_SHUTDOWN) {
            return false;
        }
        if (state->count >= PROMPT_QUEUE_CAP) {
            return false;
        }
        const uint8_t tail = (uint8_t)((state->head + state->count) % PROMPT_QUEUE_CAP);
        state->queue[tail] = PROMPT_SHUTDOWN;
        ++state->count;
        state->has_posted[id] = true;
        state->last_post_ms[id] = now_ms;
        return true;
    }
    if (state->disabled || state->busy) {
        return false;
    }
    const uint32_t min_interval = s_min_interval_ms[id];
    if (min_interval > 0U && state->has_posted[id] &&
        (uint32_t)(now_ms - state->last_post_ms[id]) < min_interval) {
        return false;
    }
    if (state->count >= PROMPT_QUEUE_CAP) {
        // 队满时优先丢弃最旧的非关机项。
        uint8_t drop_idx = PROMPT_QUEUE_CAP;
        for (uint8_t i = 0U; i < state->count; ++i) {
            if (state->queue[(state->head + i) % PROMPT_QUEUE_CAP] != PROMPT_SHUTDOWN) {
                drop_idx = i;
                break;
            }
        }
        if (drop_idx == PROMPT_QUEUE_CAP) {
            return false;
        }
        for (uint8_t i = drop_idx; i + 1U < state->count; ++i) {
            state->queue[(state->head + i) % PROMPT_QUEUE_CAP] =
                state->queue[(state->head + i + 1U) % PROMPT_QUEUE_CAP];
        }
        --state->count;
    }
    const uint8_t tail = (uint8_t)((state->head + state->count) % PROMPT_QUEUE_CAP);
    state->queue[tail] = id;
    ++state->count;
    state->has_posted[id] = true;
    state->last_post_ms[id] = now_ms;
    return true;
}

void prompt_set_state(prompt_state_t *state, prompt_state_kind_t kind, bool active, uint32_t now_ms)
{
    if (state == NULL || (unsigned)kind >= (unsigned)PROMPT_STATE_COUNT) {
        return;
    }
    prompt_repeat_t *st = &state->states[kind];
    const prompt_state_cfg_t *cfg = &s_state_cfgs[kind];
    if (!active) {
        if (st->active) {
            st->active = false;
            st->expired = false;
            remove_id(state, cfg->id);
        }
        return;
    }
    if (!st->active) {
        st->active = true;
        st->expired = false;
        st->start_ms = now_ms;
        st->last_emit_ms = now_ms;
        (void)prompt_post(state, cfg->id, now_ms);
        return;
    }
    if (!st->expired) {
        if ((uint32_t)(now_ms - st->start_ms) >= cfg->max_duration_ms) {
            st->expired = true;
        } else if ((uint32_t)(now_ms - st->last_emit_ms) >= cfg->interval_ms) {
            st->last_emit_ms = now_ms;
            (void)prompt_post(state, cfg->id, now_ms);
        }
    }
}

prompt_output_t prompt_poll(prompt_state_t *state, alarm_tone_t busy_tone, uint32_t now_ms,
                            uint32_t done_seq)
{
    prompt_output_t out = {PROMPT_NONE, 0U};
    if (state == NULL) {
        return out;
    }
    if (busy_tone != ALARM_TONE_SILENT) {
        state->busy = true;
        clear_all(state);
        service_states(state, now_ms);
        return out;
    }
    state->busy = false;
    service_states(state, now_ms);
    if (state->active_id != PROMPT_NONE && done_seq == state->active_seq) {
        state->active_id = PROMPT_NONE;
        state->active_seq = 0U;
    }
    if (state->active_id == PROMPT_NONE && state->count > 0U) {
        state->active_id = state->queue[state->head];
        state->head = (uint8_t)((state->head + 1U) % PROMPT_QUEUE_CAP);
        --state->count;
        state->active_seq = next_seq(state);
    }
    out.id = state->active_id;
    out.seq = state->active_seq;
    return out;
}

const char *prompt_name(prompt_id_t id)
{
    if ((unsigned)id >= (unsigned)PROMPT_COUNT) {
        return NULL;
    }
    return s_names[id];
}

prompt_id_t prompt_from_name(const char *name)
{
    if (name == NULL) {
        return PROMPT_NONE;
    }
    for (unsigned i = 1U; i < (unsigned)PROMPT_COUNT; ++i) {
        if (strcmp(name, s_names[i]) == 0) {
            return (prompt_id_t)i;
        }
    }
    return PROMPT_NONE;
}

const prompt_clip_t *prompt_get_clip(prompt_id_t id)
{
    if (!valid_id(id)) {
        return NULL;
    }
    return &s_clips[id];
}

uint32_t prompt_clip_duration_ms(prompt_id_t id)
{
    const prompt_clip_t *clip = prompt_get_clip(id);
    if (clip == NULL) {
        return 0U;
    }
    uint32_t total = 0U;
    for (uint8_t i = 0U; i < clip->count; ++i) {
        total += (uint32_t)clip->segments[i].ms;
    }
    return total;
}

bool prompt_clip_frequency(prompt_id_t id, uint32_t sample, uint32_t sample_rate, float *out_hz)
{
    if (out_hz != NULL) {
        *out_hz = 0.0f;
    }
    const prompt_clip_t *clip = prompt_get_clip(id);
    if (clip == NULL || sample_rate == 0U || out_hz == NULL) {
        return false;
    }
    uint32_t offset = 0U;
    for (uint8_t i = 0U; i < clip->count; ++i) {
        const uint32_t seg_samples =
            (uint32_t)(((uint64_t)clip->segments[i].ms * (uint64_t)sample_rate) / 1000ULL);
        if (sample < offset + seg_samples) {
            *out_hz = (float)clip->segments[i].hz;
            return true;
        }
        offset += seg_samples;
    }
    return false;
}

float prompt_tone_frequency(alarm_tone_t tone, uint32_t sample, uint32_t sample_rate)
{
    if (sample_rate == 0U) {
        return 0.0f;
    }
    switch (tone) {
    case ALARM_TONE_SLOW:
        return (sample % sample_rate < sample_rate / 5U) ? 2000.0f : 0.0f;
    case ALARM_TONE_FAST:
        return (sample % (sample_rate * 3U / 10U) < sample_rate * 3U / 20U) ? 2500.0f : 0.0f;
    case ALARM_TONE_SIREN: {
        const float position = (float)(sample % sample_rate) / (float)sample_rate;
        return 1600.0f - 1600.0f * fabsf(position - 0.5f);
    }
    case ALARM_TONE_LOST: {
        const uint32_t position = sample % (sample_rate * 26U / 10U);
        if (position < sample_rate * 3U / 10U) {
            return 1000.0f;
        }
        return (position < sample_rate * 6U / 10U) ? 1500.0f : 0.0f;
    }
    case ALARM_TONE_SILENT:
    default:
        return 0.0f;
    }
}
