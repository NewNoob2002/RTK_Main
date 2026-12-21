// 持久化外置喇叭目标与音量。
// 仅由正常模式控制任务调用；不自动擦除 NVS 分区。
#include "Store.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#define STORE_NAMESPACE     "extspk"
#define STORE_TARGET        "target"
#define STORE_TARGET_PAIRED "paired"
#define STORE_VOLUME        "volume"
#define STORE_PROMPT_ENABLE "prompt_en"
#define STORE_PROMPT_VOLUME "prompt_vol"

static const char *const s_tag = "store";
static nvs_handle_t s_handle;
static bool s_ready;

/**
 * @brief 记录 NVS 错误
 * @param err: SDK 返回值
 * @param operation: 操作名称
 * @retval true 成功
 * @retval false 失败
 */
static bool checked(esp_err_t err, const char *operation)
{
    if (err != ESP_OK) {
        ESP_LOGW(s_tag, "%s: %s", operation, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

void store_init(void)
{
    s_ready = checked(nvs_flash_init(), "NVS init") &&
              checked(nvs_open(STORE_NAMESPACE, NVS_READWRITE, &s_handle), "extspk open");
}

bool store_load_target(uint8_t addr[PEER_RC_ADDR_LEN])
{
    if (!s_ready) {
        return false;
    }
    size_t length = PEER_RC_ADDR_LEN;
    const esp_err_t err = nvs_get_blob(s_handle, STORE_TARGET, addr, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND || !checked(err, "target read")) {
        return false;
    }
    if (length != PEER_RC_ADDR_LEN) {
        ESP_LOGW(s_tag, "invalid saved target length %zu", length);
        return false;
    }
    return true;
}

bool store_save_target(const uint8_t addr[PEER_RC_ADDR_LEN])
{
    if (!s_ready) {
        ESP_LOGW(s_tag, "NVS unavailable");
        return false;
    }
    const esp_err_t err = (addr == NULL)
                              ? nvs_erase_key(s_handle, STORE_TARGET)
                              : nvs_set_blob(s_handle, STORE_TARGET, addr, PEER_RC_ADDR_LEN);
    if (addr == NULL && err == ESP_ERR_NVS_NOT_FOUND) {
        return true;
    }
    return checked(err, "target update") && checked(nvs_commit(s_handle), "target commit");
}

uint8_t store_load_volume(void)
{
    if (!s_ready) {
        return STORE_DEFAULT_VOLUME;
    }
    uint8_t volume = STORE_DEFAULT_VOLUME;
    const esp_err_t err = nvs_get_u8(s_handle, STORE_VOLUME, &volume);
    if (err == ESP_ERR_NVS_NOT_FOUND || !checked(err, "volume read")) {
        return STORE_DEFAULT_VOLUME;
    }
    if (volume > 100U) {
        ESP_LOGW(s_tag, "invalid saved volume %u", (unsigned)volume);
        return STORE_DEFAULT_VOLUME;
    }
    return volume;
}

bool store_save_volume(uint8_t volume)
{
    if (!s_ready) {
        ESP_LOGW(s_tag, "NVS unavailable");
        return false;
    }
    return checked(nvs_set_u8(s_handle, STORE_VOLUME, volume), "volume update") &&
           checked(nvs_commit(s_handle), "volume commit");
}

spk_params_t store_load_params(void)
{
    spk_params_t cfg = SPK_DEFAULTS;
    uint8_t raw[SPK_PARAMS_LEN];
    size_t len = sizeof(raw);
    if (s_ready && nvs_get_blob(s_handle, "spk", raw, &len) == ESP_OK && len == sizeof(raw)) {
        (void)spk_decode_params(raw, len, &cfg);
    }
    return cfg;
}
bool store_save_params(const spk_params_t *cfg)
{
    uint8_t raw[SPK_PARAMS_LEN];
    return s_ready && spk_encode_params(cfg, raw, sizeof(raw)) == sizeof(raw) &&
           checked(nvs_set_blob(s_handle, "spk", raw, sizeof(raw)), "params update") &&
           checked(nvs_commit(s_handle), "params commit");
}

bool store_load_target_paired(void)
{
    if (!s_ready) {
        return false;
    }
    uint8_t paired = 0U;
    const esp_err_t err = nvs_get_u8(s_handle, STORE_TARGET_PAIRED, &paired);
    if (err == ESP_ERR_NVS_NOT_FOUND || !checked(err, "paired read")) {
        return false;
    }
    return paired != 0U;
}

bool store_save_target_paired(bool paired)
{
    if (!s_ready) {
        ESP_LOGW(s_tag, "NVS unavailable");
        return false;
    }
    return checked(nvs_set_u8(s_handle, STORE_TARGET_PAIRED, paired ? 1U : 0U), "paired update") &&
           checked(nvs_commit(s_handle), "paired commit");
}

bool store_load_prompt_enable(void)
{
    if (!s_ready) {
        return STORE_DEFAULT_PROMPT_ENABLE != 0U;
    }
    uint8_t en = STORE_DEFAULT_PROMPT_ENABLE;
    const esp_err_t err = nvs_get_u8(s_handle, STORE_PROMPT_ENABLE, &en);
    if (err == ESP_ERR_NVS_NOT_FOUND || !checked(err, "prompt enable read")) {
        return STORE_DEFAULT_PROMPT_ENABLE != 0U;
    }
    if (en > 1U) {
        ESP_LOGW(s_tag, "invalid saved prompt_en %u", (unsigned)en);
        return STORE_DEFAULT_PROMPT_ENABLE != 0U;
    }
    return en != 0U;
}

bool store_save_prompt_enable(bool enabled)
{
    if (!s_ready) {
        ESP_LOGW(s_tag, "NVS unavailable");
        return false;
    }
    return checked(nvs_set_u8(s_handle, STORE_PROMPT_ENABLE, enabled ? 1U : 0U),
                   "prompt enable update") &&
           checked(nvs_commit(s_handle), "prompt enable commit");
}

uint8_t store_load_prompt_volume(void)
{
    if (!s_ready) {
        return STORE_DEFAULT_PROMPT_VOLUME;
    }
    uint8_t vol = STORE_DEFAULT_PROMPT_VOLUME;
    const esp_err_t err = nvs_get_u8(s_handle, STORE_PROMPT_VOLUME, &vol);
    if (err == ESP_ERR_NVS_NOT_FOUND || !checked(err, "prompt volume read")) {
        return STORE_DEFAULT_PROMPT_VOLUME;
    }
    if (vol > 100U) {
        ESP_LOGW(s_tag, "invalid saved prompt_vol %u", (unsigned)vol);
        return STORE_DEFAULT_PROMPT_VOLUME;
    }
    return vol;
}

bool store_save_prompt_volume(uint8_t volume)
{
    if (!s_ready) {
        ESP_LOGW(s_tag, "NVS unavailable");
        return false;
    }
    if (volume > 100U) {
        return false;
    }
    return checked(nvs_set_u8(s_handle, STORE_PROMPT_VOLUME, volume), "prompt volume update") &&
           checked(nvs_commit(s_handle), "prompt volume commit");
}
