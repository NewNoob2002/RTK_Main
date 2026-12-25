// host 替身：NVS 整数及 blob 键的内存实现（仅主机测试链接）。
// 非线程安全：测试场景按单线程顺序调用，够用；不参与固件。

#include "NvsStore.h"
#include "NvsStoreHwRev.h"

#include <stdbool.h>
#include <string.h>

#define SHIM_NVS_MAX_ENTRIES 32
#define SHIM_NVS_MAX_NS      32
#define SHIM_NVS_NAME_MAX    16
/* CA 的最大持久化记录：40 B 报头 + 4096 B PEM。 */
#define SHIM_NVS_BLOB_MAX 4136

typedef struct {
    char key[SHIM_NVS_NAME_MAX];
    uint32_t value;
    uint8_t blob[SHIM_NVS_BLOB_MAX];
    size_t blob_len;
    int is_blob;
    int used;
} shim_nvs_entry_t;

static char s_ns_names[SHIM_NVS_MAX_NS][SHIM_NVS_NAME_MAX];
static int s_ns_used[SHIM_NVS_MAX_NS];
static shim_nvs_entry_t s_entries[SHIM_NVS_MAX_NS][SHIM_NVS_MAX_ENTRIES];
static char s_snap_ns_names[SHIM_NVS_MAX_NS][SHIM_NVS_NAME_MAX];
static int s_snap_ns_used[SHIM_NVS_MAX_NS];
static shim_nvs_entry_t s_snap_entries[SHIM_NVS_MAX_NS][SHIM_NVS_MAX_ENTRIES];
static bool s_has_snapshot = false;
static esp_err_t s_write_fail = ESP_OK;
static esp_err_t s_read_fail = ESP_OK;
static unsigned s_blob_writes = 0U;
static bool s_power_loss_armed = false;
static bool s_power_loss_tripped = false;
static unsigned s_power_loss_cut = 0U;
static unsigned s_mutations = 0U;
/* 按键注入：每条规则对 key 的前 pass 次写入放行，之后返回 err。 */
#define SHIM_NVS_KEY_RULES 2
static struct {
    char key[SHIM_NVS_NAME_MAX];
    esp_err_t err;
    unsigned pass;
} s_key_rules[SHIM_NVS_KEY_RULES];
static struct {
    char key[SHIM_NVS_NAME_MAX];
    esp_err_t err;
    unsigned pass;
} s_read_key_rules[SHIM_NVS_KEY_RULES];

/** @brief 主机测试注入 NVS 写失败（ESP_OK 恢复正常写入）。 */
void nvs_shim_set_write_fail(esp_err_t err)
{
    s_write_fail = err;
}

/** @brief 主机测试注入全局 NVS 读失败（ESP_OK 恢复正常读取）。 */
void nvs_shim_set_read_fail(esp_err_t err)
{
    s_read_fail = err;
}

/** @brief 主机测试保存当前 NVS 快照，供断电切点遍历重复恢复。 */
void nvs_shim_snapshot(void)
{
    memcpy(s_snap_ns_names, s_ns_names, sizeof(s_ns_names));
    memcpy(s_snap_ns_used, s_ns_used, sizeof(s_ns_used));
    memcpy(s_snap_entries, s_entries, sizeof(s_entries));
    s_has_snapshot = true;
}

/** @brief 主机测试恢复 NVS 快照，并清除故障注入与断电状态。 */
void nvs_shim_restore(void)
{
    if (s_has_snapshot) {
        memcpy(s_ns_names, s_snap_ns_names, sizeof(s_ns_names));
        memcpy(s_ns_used, s_snap_ns_used, sizeof(s_ns_used));
        memcpy(s_entries, s_snap_entries, sizeof(s_entries));
    }
    s_write_fail = ESP_OK;
    s_read_fail = ESP_OK;
    memset(s_key_rules, 0, sizeof(s_key_rules));
    memset(s_read_key_rules, 0, sizeof(s_read_key_rules));
    s_power_loss_armed = false;
    s_power_loss_tripped = false;
    s_power_loss_cut = 0U;
    s_mutations = 0U;
}

/** @brief 武装断电切点：放行前 cut_after 次变更，第 cut_after+1 次起失败并冻结介质。 */
void nvs_shim_power_loss_arm(unsigned cut_after)
{
    s_mutations = 0U;
    s_power_loss_cut = cut_after;
    s_power_loss_tripped = false;
    s_power_loss_armed = true;
}

/** @brief 解除断电切点。 */
void nvs_shim_power_loss_disarm(void)
{
    s_power_loss_armed = false;
    s_power_loss_tripped = false;
}

/** @brief 查询本轮是否已命中供电中断切点。 */
bool nvs_shim_power_loss_tripped(void)
{
    return s_power_loss_tripped;
}

/** @brief 返回自上次武装或重置后的 NVS 变更计数。 */
unsigned nvs_shim_mutations(void)
{
    return s_mutations;
}

/** @brief 清零变更计数。 */
void nvs_shim_reset_mutations(void)
{
    s_mutations = 0U;
}

static esp_err_t power_loss_tick(void)
{
    if (s_power_loss_armed) {
        if (s_power_loss_tripped || s_mutations >= s_power_loss_cut) {
            s_power_loss_tripped = true;
            return ESP_FAIL;
        }
    }
    ++s_mutations;
    return ESP_OK;
}

static int copy_name(char *out, const char *in);

/** @brief 主机测试清除全部按键注入规则。 */
void nvs_shim_clear_key_fail(void)
{
    memset(s_key_rules, 0, sizeof(s_key_rules));
}

/** @brief 主机测试追加按键注入规则：key 的前 pass_count 次写入成功，之后返回 err；规则槽已满时忽略。 */
void nvs_shim_add_key_fail(const char *key, esp_err_t err, unsigned pass_count)
{
    for (int i = 0; i < SHIM_NVS_KEY_RULES; ++i) {
        if ((s_key_rules[i].err == ESP_OK) && (key != NULL) && (err != ESP_OK) &&
            copy_name(s_key_rules[i].key, key)) {
            s_key_rules[i].err = err;
            s_key_rules[i].pass = pass_count;
            return;
        }
    }
}

/** @brief 命中按键注入时返回错误码，否则 ESP_OK；先放行 pass 次。 */
static esp_err_t key_fail_check(const char *key)
{
    if (key == NULL) {
        return ESP_OK;
    }
    for (int i = 0; i < SHIM_NVS_KEY_RULES; ++i) {
        if ((s_key_rules[i].err == ESP_OK) || (strcmp(key, s_key_rules[i].key) != 0)) {
            continue;
        }
        if (s_key_rules[i].pass > 0U) {
            --s_key_rules[i].pass;
            return ESP_OK;
        }
        return s_key_rules[i].err;
    }
    return ESP_OK;
}

/** @brief 主机测试清除全部按键读注入规则。 */
void nvs_shim_clear_read_key_fail(void)
{
    memset(s_read_key_rules, 0, sizeof(s_read_key_rules));
}

/** @brief 主机测试追加按键读注入规则：key 的前 pass_count 次读取放行，之后返回 err。 */
void nvs_shim_add_read_key_fail(const char *key, esp_err_t err, unsigned pass_count)
{
    for (int i = 0; i < SHIM_NVS_KEY_RULES; ++i) {
        if ((s_read_key_rules[i].err == ESP_OK) && (key != NULL) && (err != ESP_OK) &&
            copy_name(s_read_key_rules[i].key, key)) {
            s_read_key_rules[i].err = err;
            s_read_key_rules[i].pass = pass_count;
            return;
        }
    }
}

/** @brief 命中读注入时返回错误码，否则 ESP_OK。 */
static esp_err_t read_fail_check(const char *key)
{
    if (s_read_fail != ESP_OK) {
        return s_read_fail;
    }
    if (key == NULL) {
        return ESP_OK;
    }
    for (int i = 0; i < SHIM_NVS_KEY_RULES; ++i) {
        if ((s_read_key_rules[i].err == ESP_OK) || (strcmp(key, s_read_key_rules[i].key) != 0)) {
            continue;
        }
        if (s_read_key_rules[i].pass > 0U) {
            --s_read_key_rules[i].pass;
            return ESP_OK;
        }
        return s_read_key_rules[i].err;
    }
    return ESP_OK;
}

/** @brief 提供启动日志用的主机替身统计。 */
esp_err_t nvs_get_stats(const char *part_name, nvs_stats_t *stats)
{
    (void)part_name;
    *stats = (nvs_stats_t){.total_entries = SHIM_NVS_MAX_ENTRIES};
    return ESP_OK;
}

static int copy_name(char *out, const char *in)
{
    if ((in == NULL) || (strlen(in) >= SHIM_NVS_NAME_MAX)) {
        return 0;
    }
    (void)strcpy(out, in);
    return 1;
}

/* handle 是命名空间槽位 + 1；0 表示无效。 */
static int ns_index(nvs_handle_t handle)
{
    if ((handle == 0U) || (handle > SHIM_NVS_MAX_NS)) {
        return -1;
    }
    return (int)(handle - 1U);
}

static const char *s_open_fail_ns;

/** @brief 主机测试模拟命名空间所在分区不可用。 @param name: 打开时失败的命名空间，NULL 恢复；须为静态字符串。 */
void nvs_shim_set_open_fail(const char *name)
{
    s_open_fail_ns = name;
}

esp_err_t nvs_open(const char *name, nvs_open_mode_t open_mode, nvs_handle_t *out_handle)
{
    if ((name != NULL) && (s_open_fail_ns != NULL) && (strcmp(name, s_open_fail_ns) == 0)) {
        return ESP_FAIL;
    }
    /* 替身不区分读写：命名空间按需创建（真实 NVS 在首写时创建）。 */
    (void)open_mode;
    if ((name == NULL) || (out_handle == NULL) || (strlen(name) >= SHIM_NVS_NAME_MAX)) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < SHIM_NVS_MAX_NS; ++i) {
        if (s_ns_used[i] != 0) {
            if (strcmp(s_ns_names[i], name) == 0) {
                *out_handle = (nvs_handle_t)(i + 1);
                return ESP_OK;
            }
            continue;
        }
        if (!copy_name(s_ns_names[i], name)) {
            return ESP_ERR_INVALID_ARG;
        }
        s_ns_used[i] = 1;
        *out_handle = (nvs_handle_t)(i + 1);
        return ESP_OK;
    }
    return ESP_ERR_NO_MEM;
}

void nvs_close(nvs_handle_t handle)
{
    (void)handle;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    return s_write_fail;
}

static shim_nvs_entry_t *find_entry(nvs_handle_t handle, const char *key)
{
    const int index = ns_index(handle);
    if ((index < 0) || (key == NULL)) {
        return NULL;
    }
    for (int i = 0; i < SHIM_NVS_MAX_ENTRIES; ++i) {
        shim_nvs_entry_t *entry = &s_entries[index][i];
        if ((entry->used != 0) && (strcmp(entry->key, key) == 0)) {
            return entry;
        }
    }
    return NULL;
}

/** @brief 清除指定测试命名空间。 @param handle: NVS 句柄。 @retval 擦除结果。 */
esp_err_t nvs_erase_all(nvs_handle_t handle)
{
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    if (s_write_fail != ESP_OK) {
        return s_write_fail;
    }
    const int index = ns_index(handle);
    if (index < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(s_entries[index], 0, sizeof(s_entries[index]));
    return ESP_OK;
}

/** @brief 删除测试命名空间中的键。 */
esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    if (s_write_fail != ESP_OK) {
        return s_write_fail;
    }
    const esp_err_t injected = key_fail_check(key);
    if (injected != ESP_OK) {
        return injected;
    }
    shim_nvs_entry_t *entry = find_entry(handle, key);
    if (entry == NULL) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *entry = (shim_nvs_entry_t){0};
    return ESP_OK;
}

static esp_err_t read_value(nvs_handle_t handle, const char *key, uint32_t *out_value)
{
    const esp_err_t injected = read_fail_check(key);
    if (injected != ESP_OK) {
        return injected;
    }
    const shim_nvs_entry_t *entry = find_entry(handle, key);
    if (entry == NULL) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *out_value = entry->value;
    return ESP_OK;
}

static esp_err_t write_value(nvs_handle_t handle, const char *key, uint32_t value)
{
    const int index = ns_index(handle);
    if ((index < 0) || (key == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    shim_nvs_entry_t *entry = find_entry(handle, key);
    if (entry == NULL) {
        for (int i = 0; i < SHIM_NVS_MAX_ENTRIES; ++i) {
            if (s_entries[index][i].used == 0) {
                entry = &s_entries[index][i];
                if (!copy_name(entry->key, key)) {
                    return ESP_ERR_INVALID_ARG;
                }
                entry->used = 1;
                break;
            }
        }
    }
    if (entry == NULL) {
        return ESP_ERR_NO_MEM;
    }
    entry->value = value;
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char *key, uint8_t *out_value)
{
    uint32_t value = 0U;
    if (out_value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t error = read_value(handle, key, &value);
    if (error == ESP_OK) {
        *out_value = (uint8_t)value;
    }
    return error;
}

esp_err_t nvs_get_u16(nvs_handle_t handle, const char *key, uint16_t *out_value)
{
    uint32_t value = 0U;
    if (out_value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t error = read_value(handle, key, &value);
    if (error == ESP_OK) {
        *out_value = (uint16_t)value;
    }
    return error;
}

esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *out_value)
{
    if (out_value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return read_value(handle, key, out_value);
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char *key, uint8_t value)
{
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    if (s_write_fail != ESP_OK) {
        return s_write_fail;
    }
    const esp_err_t key_err = key_fail_check(key);
    if (key_err != ESP_OK) {
        return key_err;
    }
    return write_value(handle, key, (uint32_t)value);
}

esp_err_t nvs_set_u16(nvs_handle_t handle, const char *key, uint16_t value)
{
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    if (s_write_fail != ESP_OK) {
        return s_write_fail;
    }
    const esp_err_t key_err = key_fail_check(key);
    if (key_err != ESP_OK) {
        return key_err;
    }
    return write_value(handle, key, (uint32_t)value);
}

esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value)
{
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    if (s_write_fail != ESP_OK) {
        return s_write_fail;
    }
    const esp_err_t key_err = key_fail_check(key);
    if (key_err != ESP_OK) {
        return key_err;
    }
    return write_value(handle, key, value);
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out_value, size_t *length)
{
    if (length == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t injected = read_fail_check(key);
    if (injected != ESP_OK) {
        return injected;
    }
    const shim_nvs_entry_t *entry = find_entry(handle, key);
    if ((entry == NULL) || (entry->is_blob == 0)) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (out_value == NULL) {
        *length = entry->blob_len;
        return ESP_OK;
    }
    if (*length < entry->blob_len) {
        *length = entry->blob_len;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out_value, entry->blob, entry->blob_len);
    *length = entry->blob_len;
    return ESP_OK;
}

/** @brief 返回 Blob 写尝试次数。 @retval 次数。 */
unsigned nvs_shim_blob_writes(void)
{
    return s_blob_writes;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    ++s_blob_writes;
    if (power_loss_tick() != ESP_OK) {
        return ESP_FAIL;
    }
    if (s_write_fail != ESP_OK) {
        return s_write_fail;
    }
    const int index = ns_index(handle);
    if ((index < 0) || (key == NULL) || (value == NULL) || (length > SHIM_NVS_BLOB_MAX)) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t key_err = key_fail_check(key);
    if (key_err != ESP_OK) {
        return key_err;
    }
    shim_nvs_entry_t *entry = find_entry(handle, key);
    if (entry == NULL) {
        for (int i = 0; i < SHIM_NVS_MAX_ENTRIES; ++i) {
            if (s_entries[index][i].used == 0) {
                entry = &s_entries[index][i];
                if (!copy_name(entry->key, key)) {
                    return ESP_ERR_INVALID_ARG;
                }
                entry->used = 1;
                break;
            }
        }
    }
    if (entry == NULL) {
        return ESP_ERR_NO_MEM;
    }
    entry->is_blob = 1;
    entry->blob_len = length;
    if (length > 0U) {
        memcpy(entry->blob, value, length);
    }
    return ESP_OK;
}

/** @brief 主机通用键测试仅模拟 cfg 实例；双实例隔离另由 test/nvs_store 验证。 */
esp_err_t nvs_store_open_cfg(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    return nvs_open(name, mode, handle);
}

/** @brief 从主机 cfg 替身读定长 PN。 */
esp_err_t nvs_store_get_pn(uint8_t out[NVS_STORE_PN_BYTES])
{
    nvs_handle_t handle = 0;
    esp_err_t error = nvs_store_open_cfg(NVS_STORE_FACTORY_NAMESPACE, NVS_READONLY, &handle);
    if (error == ESP_OK) {
        size_t len = NVS_STORE_PN_BYTES;
        error = nvs_get_blob(handle, "pn", out, &len);
        if (error == ESP_OK && len != NVS_STORE_PN_BYTES) {
            error = ESP_ERR_INVALID_SIZE;
        }
        nvs_close(handle);
    }
    return error;
}

/** @brief 写定长 PN，保留主机测试的写故障注入。 */
esp_err_t nvs_store_set_pn(const uint8_t pn[NVS_STORE_PN_BYTES])
{
    nvs_handle_t handle = 0;
    esp_err_t error = nvs_store_open_cfg(NVS_STORE_FACTORY_NAMESPACE, NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = nvs_set_blob(handle, "pn", pn, NVS_STORE_PN_BYTES);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return error;
}

/** @brief 从主机 cfg 替身读硬件版本，失败时清空输出。 */
esp_err_t nvs_store_get_hw_rev(char *out, size_t out_size)
{
    nvs_handle_t handle = 0;
    esp_err_t error = nvs_store_open_cfg(NVS_STORE_FACTORY_NAMESPACE, NVS_READONLY, &handle);
    if (error == ESP_OK) {
        error = nvs_get_blob(handle, "hw_rev", out, &out_size);
        nvs_close(handle);
    }
    if (error != ESP_OK) {
        out[0] = '\0';
    }
    return error;
}

/** @brief 写硬件版本；空串删除键，缺失视为已删除。 */
esp_err_t nvs_store_set_hw_rev(const char *hw_rev)
{
    nvs_handle_t handle = 0;
    esp_err_t error = nvs_store_open_cfg(NVS_STORE_FACTORY_NAMESPACE, NVS_READWRITE, &handle);
    if (error == ESP_OK) {
        error = hw_rev[0] != '\0' ? nvs_set_blob(handle, "hw_rev", hw_rev, strlen(hw_rev) + 1U)
                                  : nvs_erase_key(handle, "hw_rev");
        if (error == ESP_ERR_NVS_NOT_FOUND) {
            error = ESP_OK;
        }
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return error;
}
