// ExternalSpeak 本地提示音调度、音效表与报警音型纯函数主机测试。
#include "Prompt.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define TEST_SAMPLE_RATE 44100U

/** @brief 复刻修改前 Audio.c 的音型频率计算作为回归基线 */
static float legacy_frequency(alarm_tone_t tone, uint32_t sample)
{
    switch (tone) {
    case ALARM_TONE_SLOW:
        return (sample % TEST_SAMPLE_RATE < TEST_SAMPLE_RATE / 5U) ? 2000.0f : 0.0f;
    case ALARM_TONE_FAST:
        return (sample % (TEST_SAMPLE_RATE * 3U / 10U) < TEST_SAMPLE_RATE * 3U / 20U) ? 2500.0f
                                                                                      : 0.0f;
    case ALARM_TONE_SIREN: {
        const float position = (float)(sample % TEST_SAMPLE_RATE) / (float)TEST_SAMPLE_RATE;
        return 1600.0f - 1600.0f * fabsf(position - 0.5f);
    }
    case ALARM_TONE_LOST: {
        const uint32_t position = sample % (TEST_SAMPLE_RATE * 26U / 10U);
        if (position < TEST_SAMPLE_RATE * 3U / 10U) {
            return 1000.0f;
        }
        return (position < TEST_SAMPLE_RATE * 6U / 10U) ? 1500.0f : 0.0f;
    }
    case ALARM_TONE_SILENT:
    default:
        return 0.0f;
    }
}

/** @brief 验证报警、试响、断链出现时中止在播提示、清空队列且结束后不补播 */
static void test_preempt_and_drop(void)
{
    const alarm_tone_t busy_tones[] = {ALARM_TONE_SLOW, ALARM_TONE_FAST, ALARM_TONE_SIREN,
                                       ALARM_TONE_LOST};
    for (size_t i = 0U; i < sizeof(busy_tones) / sizeof(busy_tones[0]); ++i) {
        prompt_state_t st = {0};
        assert(prompt_post(&st, PROMPT_BOOT, 100U));
        assert(prompt_post(&st, PROMPT_CONNECTED, 101U));
        prompt_output_t out = prompt_poll(&st, ALARM_TONE_SILENT, 101U, 0U);
        assert(out.id == PROMPT_BOOT && out.seq != 0U);

        // 高优先级出现：当前中止、队列清空。
        out = prompt_poll(&st, busy_tones[i], 102U, 0U);
        assert(out.id == PROMPT_NONE && out.seq == 0U);

        // 高优先级期间入队普通提示被丢弃。
        assert(!prompt_post(&st, PROMPT_PAIR_OK, 103U));

        // 高优先级结束后不补播。
        out = prompt_poll(&st, ALARM_TONE_SILENT, 200U, 0U);
        assert(out.id == PROMPT_NONE && out.seq == 0U);
    }
}

/** @brief 验证去重限频及 uint32_t 回绕 */
static void test_rate_limit_and_wrap(void)
{
    prompt_state_t st = {0};
    const uint32_t start = UINT32_MAX - 2000U;
    assert(prompt_post(&st, PROMPT_CONNECTED, start));
    // 5 s 内拒绝再次入队（跨回绕）。
    assert(!prompt_post(&st, PROMPT_CONNECTED, start + 4999U));
    assert(prompt_post(&st, PROMPT_CONNECTED, start + 5000U));

    assert(prompt_post(&st, PROMPT_PAIR_FAIL, start));
    assert(!prompt_post(&st, PROMPT_PAIR_FAIL, start + 9999U));
    assert(prompt_post(&st, PROMPT_PAIR_FAIL, start + 10000U));

    // 不同 id 互不影响。
    assert(prompt_post(&st, PROMPT_CHARGE_IN, 0U));
    assert(!prompt_post(&st, PROMPT_CHARGE_IN, 29999U));
    assert(prompt_post(&st, PROMPT_CHARGE_IN, 30000U));
}

/** @brief 验证队满丢弃最旧的非关机项且保留 SHUTDOWN */
static void test_queue_full_drops_oldest_non_shutdown(void)
{
    prompt_state_t st = {0};
    // 填满 4 个槽：BOOT, PAIR_OK, CONNECTED, CHARGE_IN。
    assert(prompt_post(&st, PROMPT_BOOT, 10U));
    assert(prompt_post(&st, PROMPT_PAIR_OK, 11U));
    assert(prompt_post(&st, PROMPT_CONNECTED, 12U));
    assert(prompt_post(&st, PROMPT_CHARGE_IN, 13U));
    // 第 5 个进入，应丢弃最旧的 BOOT。
    assert(prompt_post(&st, PROMPT_DISCONNECTED, 14U));

    uint32_t done = 0U;
    const prompt_id_t expect[] = {PROMPT_PAIR_OK, PROMPT_CONNECTED, PROMPT_CHARGE_IN,
                                  PROMPT_DISCONNECTED};
    for (size_t i = 0U; i < 4U; ++i) {
        const prompt_output_t out = prompt_poll(&st, ALARM_TONE_SILENT, 20U + (uint32_t)i, done);
        assert(out.id == expect[i] && out.seq != 0U);
        done = out.seq;
    }
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 30U, done).id == PROMPT_NONE);

    // 验证 SHUTDOWN 不会被后续普通项挤掉。
    prompt_state_t st2 = {0};
    assert(prompt_post(&st2, PROMPT_SHUTDOWN, 100U));
    assert(prompt_post(&st2, PROMPT_BOOT, 101U));
    assert(prompt_post(&st2, PROMPT_PAIR_OK, 102U));
    assert(prompt_post(&st2, PROMPT_CONNECTED, 103U));
    assert(prompt_post(&st2, PROMPT_CHARGE_IN, 104U));
    assert(st2.queue[st2.head] == PROMPT_SHUTDOWN);
    assert(st2.count == PROMPT_QUEUE_CAP);
    // 队尾依次为 PAIR_OK, CONNECTED, CHARGE_IN（最旧非关机项 BOOT 被丢弃）。
    assert(st2.queue[(st2.head + 1U) % PROMPT_QUEUE_CAP] == PROMPT_PAIR_OK);
    assert(st2.queue[(st2.head + 2U) % PROMPT_QUEUE_CAP] == PROMPT_CONNECTED);
    assert(st2.queue[(st2.head + 3U) % PROMPT_QUEUE_CAP] == PROMPT_CHARGE_IN);
}

/** @brief 验证状态型提示按间隔重复、到上限停止、解除后立即停止 */
static void test_state_prompts(void)
{
    // PAIRING: 每 3 s，上限 60 s。
    prompt_state_t st = {0};
    uint32_t done = 0U;
    prompt_set_state(&st, PROMPT_STATE_PAIRING, true, 1000U);
    prompt_output_t out = prompt_poll(&st, ALARM_TONE_SILENT, 1000U, done);
    assert(out.id == PROMPT_PAIRING);
    done = out.seq;
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 3999U, done).id == PROMPT_NONE);
    out = prompt_poll(&st, ALARM_TONE_SILENT, 4000U, done);
    assert(out.id == PROMPT_PAIRING);
    done = out.seq;

    // 推到上限 60 s：不再重复。
    for (uint32_t t = 7000U; t < 61000U; t += 3000U) {
        out = prompt_poll(&st, ALARM_TONE_SILENT, t, done);
        assert(out.id == PROMPT_PAIRING);
        done = out.seq;
    }
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 61000U, done).id == PROMPT_NONE);
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 90000U, done).id == PROMPT_NONE);

    // 解除后重新激活可立即再次触发。
    prompt_set_state(&st, PROMPT_STATE_PAIRING, false, 90001U);
    prompt_set_state(&st, PROMPT_STATE_PAIRING, true, 90002U);
    out = prompt_poll(&st, ALARM_TONE_SILENT, 90002U, done);
    assert(out.id == PROMPT_PAIRING);
    // 解除时立即停止。
    prompt_set_state(&st, PROMPT_STATE_PAIRING, false, 90010U);
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 90010U, done).id == PROMPT_NONE);

    // NO_TARGET: 每 30 s，上限 5 min。
    prompt_state_t nt = {0};
    done = 0U;
    prompt_set_state(&nt, PROMPT_STATE_NO_TARGET, true, 0U);
    out = prompt_poll(&nt, ALARM_TONE_SILENT, 0U, done);
    assert(out.id == PROMPT_NO_TARGET);
    done = out.seq;
    assert(prompt_poll(&nt, ALARM_TONE_SILENT, 29999U, done).id == PROMPT_NONE);
    out = prompt_poll(&nt, ALARM_TONE_SILENT, 30000U, done);
    assert(out.id == PROMPT_NO_TARGET);
    done = out.seq;
    for (uint32_t t = 60000U; t < 300000U; t += 30000U) {
        out = prompt_poll(&nt, ALARM_TONE_SILENT, t, done);
        assert(out.id == PROMPT_NO_TARGET);
        done = out.seq;
    }
    assert(prompt_poll(&nt, ALARM_TONE_SILENT, 300000U, done).id == PROMPT_NONE);
}

/** @brief 验证全局关闭时仅放行 SHUTDOWN，且关闭会清除普通项 */
static void test_disable_allows_only_shutdown(void)
{
    prompt_state_t st = {0};
    assert(prompt_post(&st, PROMPT_BOOT, 0U));
    prompt_set_enabled(&st, false);
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 1U, 0U).id == PROMPT_NONE);
    assert(!prompt_post(&st, PROMPT_CONNECTED, 2U));
    assert(prompt_post(&st, PROMPT_SHUTDOWN, 3U));
    const prompt_output_t out = prompt_poll(&st, ALARM_TONE_SILENT, 3U, 0U);
    assert(out.id == PROMPT_SHUTDOWN && out.seq != 0U);
}

/** @brief 验证 done_seq 推进出队且序号跳过 0 */
static void test_done_seq_advances_and_wraps(void)
{
    prompt_state_t st = {0};
    st.next_seq = UINT32_MAX;
    assert(prompt_post(&st, PROMPT_BOOT, 0U));
    assert(prompt_post(&st, PROMPT_PAIR_OK, 1U));
    prompt_output_t out = prompt_poll(&st, ALARM_TONE_SILENT, 1U, 0U);
    assert(out.id == PROMPT_BOOT && out.seq == 1U);
    // 旧 done_seq 不推进。
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 2U, 0U).seq == 1U);
    // 匹配 done_seq 后出队下一项。
    out = prompt_poll(&st, ALARM_TONE_SILENT, 3U, 1U);
    assert(out.id == PROMPT_PAIR_OK && out.seq == 2U);
    assert(prompt_poll(&st, ALARM_TONE_SILENT, 4U, 2U).id == PROMPT_NONE);
}

/** @brief 验证所有提示音表时长 ≤ 1000 ms，非停顿段频率 ∈ [500, 1500] Hz */
static void test_clip_table_constraints(void)
{
    for (unsigned i = 1U; i < (unsigned)PROMPT_COUNT; ++i) {
        const prompt_id_t id = (prompt_id_t)i;
        const prompt_clip_t *clip = prompt_get_clip(id);
        assert(clip != NULL && clip->segments != NULL && clip->count > 0U);
        const char *name = prompt_name(id);
        assert(name != NULL && prompt_from_name(name) == id);
        uint32_t total_ms = 0U;
        for (uint8_t s = 0U; s < clip->count; ++s) {
            const prompt_segment_t seg = clip->segments[s];
            assert(seg.ms > 0U);
            if (seg.hz != 0U) {
                assert(seg.hz >= 500U && seg.hz <= 1500U);
            }
            total_ms += seg.ms;
        }
        assert(total_ms > 0U && total_ms <= 1000U);
        assert(prompt_clip_duration_ms(id) == total_ms);

        // 采样边界检查：最后一采样有效，超出总采样数返回 false。
        float hz = -1.0f;
        const uint32_t total_samples = (total_ms * TEST_SAMPLE_RATE) / 1000U;
        assert(prompt_clip_frequency(id, 0U, TEST_SAMPLE_RATE, &hz));
        assert(prompt_clip_frequency(id, total_samples - 1U, TEST_SAMPLE_RATE, &hz));
        assert(!prompt_clip_frequency(id, total_samples, TEST_SAMPLE_RATE, &hz));
        assert(hz == 0.0f);
    }
    assert(prompt_from_name("unknown") == PROMPT_NONE);
    assert(prompt_get_clip(PROMPT_NONE) == NULL);
}

/** @brief 回归测试：纯函数与原 Audio.c 音型逐采样完全一致 */
static void test_alarm_tone_frequency_regression(void)
{
    const alarm_tone_t tones[] = {ALARM_TONE_SILENT, ALARM_TONE_SLOW, ALARM_TONE_FAST,
                                  ALARM_TONE_SIREN, ALARM_TONE_LOST};
    // 覆盖 3 秒以上，完整包含 slow (1s)、fast (0.3s)、siren (1s)、lost (2.6s) 全部相位。
    const uint32_t total_samples = TEST_SAMPLE_RATE * 3U;
    for (size_t i = 0U; i < sizeof(tones) / sizeof(tones[0]); ++i) {
        for (uint32_t s = 0U; s < total_samples; ++s) {
            const float expected = legacy_frequency(tones[i], s);
            const float actual = prompt_tone_frequency(tones[i], s, TEST_SAMPLE_RATE);
            assert(actual == expected);
        }
    }
    assert(prompt_tone_frequency(ALARM_TONE_FAST, 0U, 0U) == 0.0f);
}

int main(void)
{
    test_preempt_and_drop();
    test_rate_limit_and_wrap();
    test_queue_full_drops_oldest_non_shutdown();
    test_state_prompts();
    test_disable_allows_only_shutdown();
    test_done_seq_advances_and_wraps();
    test_clip_table_constraints();
    test_alarm_tone_frequency_regression();
    printf("PromptTest PASS\n");
    return 0;
}
