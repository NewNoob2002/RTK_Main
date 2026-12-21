// 外置喇叭 fctry NVS 分区产品信息平台存储实现。
// 使用独立 fctry 分区与 ident 命名空间；不擦除、不重试缺失分区。
#include "IdentStore.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#define IDENT_PARTITION "fctry"
#define IDENT_NAMESPACE "ident"
#define IDENT_KEY_SN    "sn"
#define IDENT_KEY_PN    "pn"
#define IDENT_KEY_HW    "hw"
#define IDENT_KEY_PROV  "prov"

static const char *const s_tag = "ident";
static nvs_handle_t s_handle;
static ident_data_t s_ident;

static bool checked(esp_err_t err, const char *operation)
{
    if (err != ESP_OK) {
        ESP_LOGW(s_tag, "%s: %s", operation, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static bool load_str(const char *key, char out[IDENT_MAX_LEN + 1U])
{
    size_t len = IDENT_MAX_LEN + 1U;
    const esp_err_t err = nvs_get_str(s_handle, key, out, &len);
    if (err != ESP_OK) {
        out[0] = '\0';
        return false;
    }
    out[IDENT_MAX_LEN] = '\0';
    return true;
}

static bool backend_write_fields(void *ctx, const ident_data_t *req)
{
    (void)ctx;
    return checked(nvs_set_str(s_handle, IDENT_KEY_SN, req->sn), "write sn") &&
           checked(nvs_set_str(s_handle, IDENT_KEY_PN, req->pn), "write pn") &&
           checked(nvs_set_str(s_handle, IDENT_KEY_HW, req->hw), "write hw") &&
           checked(nvs_commit(s_handle), "commit fields");
}

static bool backend_write_prov(void *ctx)
{
    (void)ctx;
    return checked(nvs_set_u8(s_handle, IDENT_KEY_PROV, 1U), "write prov") &&
           checked(nvs_commit(s_handle), "commit prov");
}

void ident_store_init(void)
{
    s_ident = (ident_data_t){0};
    const esp_err_t init_err = nvs_flash_init_partition(IDENT_PARTITION);
    if (init_err != ESP_OK) {
        ESP_LOGW(s_tag, "fctry partition unavailable (%s); identity disabled",
                 esp_err_to_name(init_err));
        return;
    }
    const esp_err_t open_err =
        nvs_open_from_partition(IDENT_PARTITION, IDENT_NAMESPACE, NVS_READWRITE, &s_handle);
    if (open_err != ESP_OK) {
        ESP_LOGW(s_tag, "fctry namespace open failed (%s); identity disabled",
                 esp_err_to_name(open_err));
        return;
    }
    s_ident.available = true;
    uint8_t prov = 0U;
    if (nvs_get_u8(s_handle, IDENT_KEY_PROV, &prov) == ESP_OK && prov == 1U) {
        ident_data_t loaded = {.available = true, .provisioned = true};
        if (load_str(IDENT_KEY_SN, loaded.sn) && load_str(IDENT_KEY_PN, loaded.pn) &&
            load_str(IDENT_KEY_HW, loaded.hw) && ident_valid_sn(loaded.sn) &&
            ident_valid_pn(loaded.pn) && ident_valid_hw(loaded.hw)) {
            s_ident = loaded;
        } else {
            ESP_LOGW(s_tag, "incomplete or invalid fctry identity; treating as unprovisioned");
        }
    }
}

const ident_data_t *ident_store_get(void)
{
    return &s_ident;
}

ident_apply_result_t ident_store_write(const ident_data_t *req)
{
    static const ident_backend_t backend = {
        .write_fields = backend_write_fields,
        .write_prov = backend_write_prov,
    };
    return ident_apply_write(&s_ident, req, &backend, NULL);
}
