// MAX98357A I2S 发声、音型合成与升压时序。
// 启动后音频任务独占 I2S 和功放 GPIO；控制参数通过静态队列传递。
#include "Audio.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define PIN_AMP_SD   GPIO_NUM_21
#define PIN_BOOST_EN GPIO_NUM_23
#define SAMPLE_RATE  44100U
#define BLOCK_FRAMES 128U
#define AUDIO_STACK  4096U
#define BOOST_MS     10U
// 卡要求静音 2 s 后关断；断链音型静音段正好 2 s，取 3 s 避免每个周期都断电重启升压。
#define IDLE_MS  3000U
#define WRITE_MS 20U
#define TWO_PI   6.28318530718f

_Static_assert(SAMPLE_RATE % 100U == 0U, "音型时长须能换算为整数采样数");

static const char *const s_tag = "audio";

typedef struct {
    alarm_tone_t tone;
    uint8_t volume;
    prompt_id_t prompt_id;
    uint32_t prompt_seq;
    uint8_t prompt_volume;
    bool shutdown;
} audio_command_t;

static i2s_chan_handle_t s_tx;
static bool s_pins_ready;
static bool s_started;
static _Atomic uint32_t s_prompt_done_seq;
static StaticTask_t s_task;
static StackType_t s_stack[AUDIO_STACK / sizeof(StackType_t)];
static StaticQueue_t s_command_control;
static StaticQueue_t s_reply_control;
static uint8_t s_command_data[sizeof(audio_command_t)];
static uint8_t s_reply_data[sizeof(bool)];
static QueueHandle_t s_commands;
static QueueHandle_t s_replies;
static int16_t s_pcm[BLOCK_FRAMES * 2U];

/**
 * @brief 检查 SDK 返回值
 * @param err: SDK 返回值
 * @param operation: 操作名称
 * @retval true 成功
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
 * @brief 先关 MAX98357A，再关升压
 * @retval true 两路均关断
 * @retval false 任一路 GPIO 写入失败
 */
static bool rails_off(void)
{
    const bool amp_off = checked(gpio_set_level(PIN_AMP_SD, 0), "amp off");
    const bool boost_off = checked(gpio_set_level(PIN_BOOST_EN, 0), "boost off");
    return amp_off && boost_off;
}

/**
 * @brief 先启动升压并等待软启动，再开启 MAX98357A
 * @retval true 已上电
 * @retval false GPIO 失败，已尝试关断两路
 */
static bool rails_on(void)
{
    if (checked(gpio_set_level(PIN_BOOST_EN, 1), "boost on")) {
        vTaskDelay(pdMS_TO_TICKS(BOOST_MS) + 1U);
        if (checked(gpio_set_level(PIN_AMP_SD, 1), "amp on")) {
            return true;
        }
    }
    rails_off();
    return false;
}

/**
 * @brief 合成一个高优先级音型的立体声块，两路相同以适配 MAX98357A 的混音档
 * @param command: 本块音型和音量
 * @param sample: 音型的当前采样位置，按共同周期回绕
 * @param phase: 正弦相位，跨块连续
 * @retval true 本块需要功放
 * @retval false 本块静音
 */
static bool render_tone(const audio_command_t *command, uint32_t *sample, float *phase)
{
    if (command->tone == ALARM_TONE_SILENT || command->volume == 0U) {
        memset(s_pcm, 0, sizeof(s_pcm));
        return false;
    }
    const float amplitude = 32767.0f * (float)command->volume / 100.0f;
    bool sounding = false;
    for (size_t frame = 0; frame < BLOCK_FRAMES; ++frame) {
        const float hz = prompt_tone_frequency(command->tone, *sample, SAMPLE_RATE);
        int16_t value = 0;
        if (hz > 0.0f) {
            sounding = true;
            value = (int16_t)(amplitude * sinf(*phase));
            *phase += TWO_PI * hz / (float)SAMPLE_RATE;
            if (*phase >= TWO_PI) {
                *phase -= TWO_PI;
            }
        } else {
            *phase = 0.0f;
        }
        s_pcm[frame * 2U] = value;
        s_pcm[frame * 2U + 1U] = value;
        // 39 s 是 1、0.3 和 2.6 s 的公倍数，回绕不改变音型节拍。
        if (++*sample == SAMPLE_RATE * 39U) {
            *sample = 0;
        }
    }
    return sounding;
}

/**
 * @brief 合成一个提示音的立体声块
 * @param id: 提示音编号
 * @param volume: 提示音生效音量 0～100
 * @param sample: 当前提示音采样计数
 * @param phase: 正弦相位，跨块连续
 * @param finished: 本块内已播放到片段末尾时置 true
 * @retval true 本块需要功放
 * @retval false 本块静音
 */
static bool render_prompt(prompt_id_t id, uint8_t volume, uint32_t *sample, float *phase,
                          bool *finished)
{
    *finished = false;
    if (id == PROMPT_NONE || volume == 0U) {
        memset(s_pcm, 0, sizeof(s_pcm));
        *finished = true;
        return false;
    }
    const float amplitude = 32767.0f * (float)volume / 100.0f;
    bool sounding = false;
    for (size_t frame = 0; frame < BLOCK_FRAMES; ++frame) {
        float hz = 0.0f;
        if (!prompt_clip_frequency(id, *sample, SAMPLE_RATE, &hz)) {
            s_pcm[frame * 2U] = 0;
            s_pcm[frame * 2U + 1U] = 0;
            *finished = true;
            continue;
        }
        int16_t value = 0;
        if (hz > 0.0f) {
            sounding = true;
            value = (int16_t)(amplitude * sinf(*phase));
            *phase += TWO_PI * hz / (float)SAMPLE_RATE;
            if (*phase >= TWO_PI) {
                *phase -= TWO_PI;
            }
        } else {
            *phase = 0.0f;
        }
        s_pcm[frame * 2U] = value;
        s_pcm[frame * 2U + 1U] = value;
        ++*sample;
    }
    return sounding;
}

/**
 * @brief 上报提示音完成或被中止并复位播放态
 * @param active_id: 当前提示音编号指针
 * @param active_seq: 当前提示音序号指针
 * @param prompt_sample: 提示音采样计数指针
 * @param prompt_phase: 提示音相位指针
 */
static void finish_prompt(prompt_id_t *active_id, uint32_t *active_seq, uint32_t *prompt_sample,
                          float *prompt_phase)
{
    if (*active_seq != 0U) {
        atomic_store_explicit(&s_prompt_done_seq, *active_seq, memory_order_release);
    }
    *active_id = PROMPT_NONE;
    *active_seq = 0U;
    *prompt_sample = 0U;
    *prompt_phase = 0.0f;
}

/**
 * @brief 按 DMA 节拍生成音频并维护功放闲置时长
 * @param unused: 未使用
 */
static void audio_task(void *unused)
{
    (void)unused;
    audio_command_t current = {0};
    uint32_t sample = 0;
    float phase = 0.0f;
    prompt_id_t active_prompt_id = PROMPT_NONE;
    uint32_t active_prompt_seq = 0U;
    uint32_t prompt_sample = 0U;
    float prompt_phase = 0.0f;
    bool powered = false;
    bool shutdown = false;
    TickType_t last_sound = 0;
    for (;;) {
        audio_command_t command = {0};
        if (xQueueReceive(s_commands, &command, 0) == pdPASS) {
            if (command.shutdown) {
                finish_prompt(&active_prompt_id, &active_prompt_seq, &prompt_sample, &prompt_phase);
                shutdown = true;
                const bool safe = rails_off();
                xQueueOverwrite(s_replies, &safe);
            }
            if (current.tone != command.tone) {
                sample = 0;
                phase = 0.0f;
            }
            if (!shutdown) {
                if (command.tone != ALARM_TONE_SILENT) {
                    // 高优先级音型双保险：立即中止在播提示，只播音型。
                    if (active_prompt_seq != 0U) {
                        finish_prompt(&active_prompt_id, &active_prompt_seq, &prompt_sample,
                                      &prompt_phase);
                    }
                } else if (command.prompt_id == PROMPT_NONE || command.prompt_seq == 0U) {
                    if (active_prompt_seq != 0U) {
                        finish_prompt(&active_prompt_id, &active_prompt_seq, &prompt_sample,
                                      &prompt_phase);
                    }
                } else if (command.prompt_seq != active_prompt_seq &&
                           command.prompt_seq !=
                               atomic_load_explicit(&s_prompt_done_seq, memory_order_relaxed)) {
                    if (command.prompt_volume == 0U) {
                        active_prompt_id = PROMPT_NONE;
                        active_prompt_seq = command.prompt_seq;
                        finish_prompt(&active_prompt_id, &active_prompt_seq, &prompt_sample,
                                      &prompt_phase);
                    } else {
                        active_prompt_id = command.prompt_id;
                        active_prompt_seq = command.prompt_seq;
                        prompt_sample = 0U;
                        prompt_phase = 0.0f;
                    }
                }
            }
            current = command;
        }
        if (shutdown) {
            vTaskDelay(pdMS_TO_TICKS(5U));
            continue;
        }
        bool sounding = false;
        if (current.tone != ALARM_TONE_SILENT) {
            sounding = render_tone(&current, &sample, &phase);
        } else if (active_prompt_id != PROMPT_NONE && active_prompt_seq != 0U) {
            bool finished = false;
            sounding = render_prompt(active_prompt_id, current.prompt_volume, &prompt_sample,
                                     &prompt_phase, &finished);
            if (finished) {
                finish_prompt(&active_prompt_id, &active_prompt_seq, &prompt_sample, &prompt_phase);
            }
        } else {
            memset(s_pcm, 0, sizeof(s_pcm));
        }
        if (sounding) {
            if (!powered) {
                powered = rails_on();
            }
            last_sound = xTaskGetTickCount();
        } else if (powered && xTaskGetTickCount() - last_sound > pdMS_TO_TICKS(IDLE_MS)) {
            powered = !rails_off();
        }

        size_t written = 0;
        if (!powered || !checked(i2s_channel_write(s_tx, s_pcm, sizeof(s_pcm), &written, WRITE_MS),
                                 "I2S write")) {
            vTaskDelay(pdMS_TO_TICKS(3U));
        }
    }
}

void audio_prepare(void)
{
    const gpio_config_t pins = {.pin_bit_mask = (1ULL << PIN_AMP_SD) | (1ULL << PIN_BOOST_EN),
                                .mode = GPIO_MODE_OUTPUT};
    const bool cleared = rails_off();
    s_pins_ready = checked(gpio_config(&pins), "amp/boost GPIO") && cleared;
}

bool audio_start(void)
{
    if (!s_pins_ready) {
        return false;
    }
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = 3U;
    channel.dma_frame_num = BLOCK_FRAMES;
    channel.auto_clear = true;
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg =
            I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg =
            {
                .mclk = I2S_GPIO_UNUSED,
                .bclk = GPIO_NUM_26,
                .ws = GPIO_NUM_27,
                .dout = GPIO_NUM_22,
                .din = I2S_GPIO_UNUSED,
            },
    };
    atomic_init(&s_prompt_done_seq, 0U);
    s_commands = xQueueCreateStatic(1, sizeof(audio_command_t), s_command_data, &s_command_control);
    s_replies = xQueueCreateStatic(1, sizeof(bool), s_reply_data, &s_reply_control);
    if (s_commands == NULL || s_replies == NULL) {
        ESP_LOGE(s_tag, "audio queue init failed");
        return false;
    }
    if (!checked(i2s_new_channel(&channel, &s_tx, NULL), "I2S channel")) {
        return false;
    }
    if (!checked(i2s_channel_init_std_mode(s_tx, &config), "I2S standard mode") ||
        !checked(i2s_channel_enable(s_tx), "I2S enable")) {
        checked(i2s_del_channel(s_tx), "I2S delete");
        return false;
    }
    // 核 1 避开核 0 的蓝牙协议栈，音频优先级高于同核控制任务。
    s_started = xTaskCreateStaticPinnedToCore(audio_task, "spk_audio", AUDIO_STACK, NULL, 6,
                                              s_stack, &s_task, 1) != NULL;
    if (!s_started) {
        ESP_LOGE(s_tag, "audio task init failed");
        if (checked(i2s_channel_disable(s_tx), "I2S disable")) {
            checked(i2s_del_channel(s_tx), "I2S delete");
        }
    }
    return s_started;
}

void audio_set(alarm_tone_t tone, uint8_t volume)
{
    audio_set_prompt(tone, volume, PROMPT_NONE, 0U, 0U);
}

void audio_set_prompt(alarm_tone_t tone, uint8_t volume, prompt_id_t prompt_id, uint32_t prompt_seq,
                      uint8_t prompt_volume)
{
    if (s_started) {
        const audio_command_t command = {
            .tone = tone,
            .volume = volume,
            .prompt_id = prompt_id,
            .prompt_seq = prompt_seq,
            .prompt_volume = prompt_volume,
        };
        xQueueOverwrite(s_commands, &command);
    }
}

uint32_t audio_prompt_done_seq(void)
{
    return atomic_load_explicit(&s_prompt_done_seq, memory_order_acquire);
}

bool audio_shutdown(void)
{
    if (!s_started) {
        const bool safe = rails_off();
        return s_pins_ready && safe;
    }
    const audio_command_t command = {.shutdown = true};
    xQueueOverwrite(s_commands, &command);
    bool safe = false;
    if (xQueueReceive(s_replies, &safe, pdMS_TO_TICKS(100U)) != pdPASS) {
        ESP_LOGE(s_tag, "audio shutdown timeout");
    }
    return safe;
}
