// ADR-0022 / ADR-0029 启动迁移、逐键读回验证与完成标记。
// 仅启动任务，可阻塞，非 ISR。EEPROM 缓冲从 C6 启动分配器借用。
#include "modules/storage/LegacyMigration.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>

#include "NvsStoreBoot.h"
#include "fw/Log.hpp"
#include "modules/storage/CfgRecords.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "settings/Registry.hpp"

namespace app::store {
namespace {

constexpr const char *kDone = "done";
constexpr const char *kSrcLen = "src_len";
constexpr const char *kStats = "stats";
constexpr size_t kV27EepromBytes = 2280U;
constexpr size_t kV31EepromBytes = NVS_STORE_EEPROM_MAX;
constexpr uint8_t kErasedByte = 0xFFU;
constexpr uint8_t kAsciiDelete = 0x7FU;

struct IdentityField {
    size_t offset;
    size_t width;
    bool sn;
};

// ADR-0022 §2.5 修订：V2.7 和 V3.1 共享 SN/PN 地址。
constexpr std::array<IdentityField, 2U> kIdentityFields{{
    {200U, NVS_STORE_SN_MAX, true},
    {216U, NVS_STORE_PN_BYTES, false},
}};
static_assert(NVS_STORE_PN_BYTES <= NVS_STORE_SN_MAX + 1U);

struct Counts {
    unsigned migrated = 0U;
    unsigned skipped = 0U;
    unsigned invalid = 0U;
};

/** @brief 检查源长度。 @param len: blob 字节数。 @retval true 支持的旧固件长度。 */
bool legacyEepromLength(size_t len) noexcept
{
    return len == kV27EepromBytes || len == kV31EepromBytes;
}

/**
 * @brief 查找任意类型的迁移完成标记。
 * @retval ESP_OK 已存在；其他为缺失或后端错误。
 */
esp_err_t findDoneMarker() noexcept
{
    nvs_handle_t handle = 0U;
    auto err = nvs_store_open_cfg(NVS_STORE_MIG_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_find_key(handle, kDone, nullptr);
        nvs_close(handle);
    }
    return err;
}

/**
 * @brief 提取到首个 NUL 为止；空串、全擦除或含控制字符按未设置。
 * @param bytes: 源身份字段。
 * @retval 指向源缓冲的文本视图，未设置时为空。
 */
std::string_view readText(std::span<const uint8_t> bytes) noexcept
{
    const auto text = std::span{bytes.begin(), std::ranges::find(bytes, 0U)};
    if (std::ranges::all_of(text, [](uint8_t byte) { return byte == kErasedByte; }) ||
        std::ranges::any_of(text,
                            [](uint8_t byte) { return byte < ' ' || byte == kAsciiDelete; })) {
        return {};
    }
    // char 可以读取字节缓冲的对象表示，长度已限制在字段内。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}

/**
 * @brief SN 使用 factory.sn 校验，PN 检查 C6 接口要求的可打印 ASCII。
 * @param sn: true 为 SN。 @param text: 非空的旧身份文本。
 * @retval true 可迁移。
 */
bool validIdentity(bool sn, std::string_view text) noexcept
{
    if (!sn) {
        return std::ranges::all_of(text, [](char ch) { return ch >= ' ' && ch <= '~'; });
    }
    const auto &spec = *settings::keyAt(settings::KeyId::kFactorySn);
    settings::Domain domain{};
    spec.domain({}, false, domain);
    settings::CanonicalValue value{};
    return settings::validateValue(spec, domain, text, value) == settings::Error::kOk;
}

/**
 * @brief 迁移两个身份字段，首个 NVS 错误立即返回。
 * @param blob: 长度已确认的 EEPROM。 @param[out] counts: 本轮字段统计。
 * @retval ESP_OK 两字段均已处理；其他为 NVS 错误。
 */
esp_err_t migrateFields(std::span<const uint8_t> blob, Counts &counts) noexcept
{
    for (const auto &field : kIdentityFields) {
        const auto text = readText(blob.subspan(field.offset, field.width));
        if (text.empty()) {
            ++counts.skipped;
            continue;
        }
        if (!validIdentity(field.sn, text)) {
            ++counts.invalid;
            continue;
        }

        // 地址表限制了 text 长度。SN 补终止符，PN 补零到定长。
        std::array<char, NVS_STORE_SN_MAX + 1U> value{};
        std::memcpy(value.data(), text.data(), text.size());
        const size_t size = field.sn ? text.size() + 1U : field.width;
        bool written = false;
        const auto err = nvs_store_migrate_identity(field.sn, value.data(), size, &written);
        if (err != ESP_OK) {
            return err;
        }
        if (written) {
            ++counts.migrated;
        } else {
            ++counts.skipped;
        }
    }
    return ESP_OK;
}

/**
 * @brief 提交迁移元数据并读回；计数以三个字节按迁移、跳过、非法的顺序存储。
 * @param handle: mig 命名空间的读写句柄。 @param len: 已确认的源长度。
 * @param counts: 源字段迁移统计。 @retval ESP_OK 元数据已验证；其他为失败。
 */
esp_err_t saveMigrationStats(nvs_handle_t handle, uint16_t len, const Counts &counts) noexcept
{
    // 两种长度均小于 UINT16_MAX；单项计数最多为 2。
    const std::array stats{static_cast<uint8_t>(counts.migrated),
                           static_cast<uint8_t>(counts.skipped),
                           static_cast<uint8_t>(counts.invalid)};
    auto err = nvs_set_u16(handle, kSrcLen, len);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, kStats, stats.data(), stats.size());
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    uint16_t savedLen = 0U;
    if (err == ESP_OK) {
        err = nvs_get_u16(handle, kSrcLen, &savedLen);
    }
    std::array<uint8_t, stats.size()> savedStats{};
    size_t actual = savedStats.size();
    if (err == ESP_OK) {
        err = nvs_get_blob(handle, kStats, savedStats.data(), &actual);
    }
    if (err == ESP_OK && (savedLen != len || actual != stats.size() || savedStats != stats)) {
        return ESP_ERR_INVALID_STATE;
    }
    return err;
}

/**
 * @brief 提交完成标记；提交失败时尝试删除标记以便重试。
 * @param handle: mig 命名空间的读写句柄。 @param marker: 完成值。
 * @retval ESP_OK 提交成功；其他为写入或提交失败。
 */
esp_err_t saveDoneMarker(nvs_handle_t handle, const char *marker) noexcept
{
    const auto set = nvs_set_str(handle, kDone, marker);
    if (set != ESP_OK) {
        return set;
    }
    const auto commit = nvs_commit(handle);
    if (commit == ESP_OK) {
        return ESP_OK;
    }
    auto removal = nvs_erase_key(handle, kDone);
    if (removal == ESP_OK) {
        removal = nvs_commit(handle);
    }
    if (removal != ESP_OK && removal != ESP_ERR_NVS_NOT_FOUND) {
        FW_LOGE(fw::TraceCat::kStore, "Legacy migration marker rollback failed: %s",
                esp_err_to_name(removal));
    }
    return commit;
}

/**
 * @brief 先验证并保存元数据，最后写入完成标记。
 * @param marker: 完成值 none/bad_len/v1。 @param len: 成功迁移的源长度。
 * @param counts: v1 的统计；其他状态传 nullptr。 @retval ESP_OK 提交成功；其他为失败。
 */
esp_err_t finishMigration(const char *marker, uint16_t len, const Counts *counts) noexcept
{
    nvs_handle_t handle = 0U;
    auto err = nvs_store_open_cfg(NVS_STORE_MIG_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    if (counts != nullptr) {
        err = saveMigrationStats(handle, len, *counts);
    }
    if (err == ESP_OK) {
        err = saveDoneMarker(handle, marker);
    }
    nvs_close(handle);
    return err;
}

/**
 * @brief 使用 C6 的临时缓冲读取源、计算规范值并写入目标键。
 * @param buffer: 启动分配器借出的缓冲。 @param capacity: 缓冲容量。
 * @retval ESP_OK 已完成；其他为读取、分配、验证或写入错误。
 */
esp_err_t migrateWithScratch(uint8_t *buffer, size_t capacity) noexcept
{
    if (buffer == nullptr || capacity < NVS_STORE_EEPROM_MAX) {
        return ESP_ERR_NO_MEM;
    }
    size_t len = capacity;
    const auto err = nvs_store_read_legacy_eeprom(buffer, &len);
    if (err != ESP_OK) {
        return err;
    }
    if (!legacyEepromLength(len)) {
        return ESP_ERR_INVALID_SIZE;
    }
    Counts counts{};
    auto migration = migrateFields({buffer, len}, counts);
    if (migration == ESP_OK) {
        // 已确认 len 为 2280 或 2560，转换无损。
        migration = finishMigration("v1", static_cast<uint16_t>(len), &counts);
    }
    if (migration == ESP_OK) {
        FW_LOGI(fw::TraceCat::kStore, "Legacy config migrated: %u fields, %u skipped, %u invalid",
                counts.migrated, counts.skipped, counts.invalid);
    }
    return migration;
}

/**
 * @brief 先读完成标记与源长度；仅需迁移时借用临时 EEPROM 缓冲。
 * @param withScratch: 可空的 C6 缓冲提供者。 @retval ESP_OK 成功或跳过；其他为失败。
 */
esp_err_t runMigration(nvs_store_boot_scratch_fn withScratch) noexcept
{
    const auto done = findDoneMarker();
    if (done != ESP_ERR_NVS_NOT_FOUND) {
        return done;
    }
    size_t len = 0U;
    const auto source = nvs_store_read_legacy_eeprom(nullptr, &len);
    if (source == ESP_ERR_NVS_NOT_FOUND) {
        return finishMigration("none", 0U, nullptr);
    }
    if (source != ESP_OK) {
        return source;
    }
    if (!legacyEepromLength(len)) {
        FW_LOGW(fw::TraceCat::kStore, "Legacy EEPROM blob has unsupported length: %zu", len);
        return finishMigration("bad_len", 0U, nullptr);
    }
    return withScratch != nullptr ? withScratch(&migrateWithScratch) : ESP_ERR_NO_MEM;
}

using LayoutName = std::array<char, fw::kStoreNameMax + 1U>;

struct LayoutKey {
    LayoutName ns;
    LayoutName name;
    bool scalar;
};

/** @brief 为 C 接口复制目录名并补零。 @param source: 编译期目录名。
 * @return NUL 结尾的 NVS 名称。 */
consteval LayoutName layoutName(std::string_view source)
{
    LayoutName name{};
    // 保留结尾字节。目录名过长时使常量求值失败。
    std::ranges::copy(source, name.begin());
    name[source.size()] = '\0';
    return name;
}

/** @brief 从编译期目录键中取得 NVS 需要的 NUL 结尾名字。
 * @param key: 由字符串字面量定义的键。 @return NVS 名字与标量类型。 */
consteval LayoutKey layoutKey(const fw::StoreKey &key)
{
    return {layoutName(key.ns), layoutName(key.key), key.type == fw::StoreType::kU8};
}

constexpr auto kHttpTarget = layoutKey(kHttpRecordKey);
constexpr auto kNtripTarget = layoutKey(kNtripRecordKey);

/** @brief 记录迁移目标的 NVS 错误。 @param action: 失败的操作。
 * @param key: 目标键。 @param err: NVS 状态。 */
void logCfgError(const char *action, const LayoutKey &key, esp_err_t err) noexcept
{
    FW_LOGW(fw::TraceCat::kStore, "cfg: cannot %s %s/%s (%s)", action, key.ns.data(),
            key.name.data(), esp_err_to_name(err));
}

constexpr size_t kCfgScratchSlotBytes = 288U;
static_assert(kCfgScratchSlotBytes >= kMqttRecordBytes &&
              kCfgScratchSlotBytes >= sizeof(HttpRecord) &&
              kCfgScratchSlotBytes >= sizeof(NtripRecord) &&
              kCfgScratchSlotBytes >= sizeof(NtripFields));
constexpr size_t kCfgPrevSlotIndex = 2U;
constexpr size_t kCfgIoSlotIndex = 3U;
constexpr size_t kCfgScratchSlots = 4U;
constexpr size_t kCfgScratchTotalBytes = kCfgScratchSlotBytes * kCfgScratchSlots;
static_assert(kCfgScratchTotalBytes <= NVS_STORE_EEPROM_MAX);

struct CfgBuffers {
    std::span<uint8_t> value;
    std::span<uint8_t> check;
    std::span<uint8_t> prev;
    std::span<uint8_t> io;
};

/** @brief 把临时启动缓冲切分为四个互不重叠的工作槽。 @param raw: 启动缓冲。
 * @return 四个定长字节视图。 */
CfgBuffers makeCfgBuffers(std::span<uint8_t> raw) noexcept
{
    return {.value = raw.subspan(0U, kCfgScratchSlotBytes),
            .check = raw.subspan(kCfgScratchSlotBytes, kCfgScratchSlotBytes),
            .prev = raw.subspan(kCfgScratchSlotBytes * kCfgPrevSlotIndex, kCfgScratchSlotBytes),
            .io = raw.subspan(kCfgScratchSlotBytes * kCfgIoSlotIndex, kCfgScratchSlotBytes)};
}

/** @brief 读取 v2 记录并验证格式。 @param key: 记录键。 @param[out] record: 解析结果。
 * @param ioBuf: 外部提供的读缓冲，容量不小于 sizeof(Record)。
 * @retval ESP_OK 成功；ESP_ERR_INVALID_SIZE 格式错误；其他为 NVS 读取结果。 */
template <typename Record>
[[gnu::noinline]] esp_err_t readCfgRecord(const LayoutKey &key, Record &record,
                                          std::span<uint8_t> ioBuf) noexcept
{
    nvs_handle_t handle = 0U;
    auto err = nvs_store_open_cfg(key.ns.data(), NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }
    const auto bytes = ioBuf.first(sizeof(Record));
    std::ranges::fill(bytes, uint8_t{0U});
    size_t len = bytes.size();
    err = nvs_get_blob(handle, key.name.data(), bytes.data(), &len);
    nvs_close(handle);
    if (err == ESP_OK && !decodeRecord(bytes.first(len), record)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return err;
}

/** @brief 删除单键并提交。 @param handle: 已打开的读写句柄。 @param key: 键名。
 * @retval ESP_OK 已删除或已缺失；其他为 NVS 错误。 */
esp_err_t eraseKey(nvs_handle_t handle, const char *key) noexcept
{
    const auto err = nvs_erase_key(handle, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    return err == ESP_OK ? nvs_commit(handle) : err;
}

/** @brief 判定是否为格式/校验类的永久失败（需删除损坏旧键，不重试）。
 * @param err: NVS 或校验错误码。 @return true 永久失败；false 暂时失败或正常。 */
[[nodiscard]] constexpr bool isPermanentFormatError(esp_err_t err) noexcept
{
    return err == ESP_ERR_INVALID_SIZE || err == ESP_ERR_INVALID_ARG ||
           err == ESP_ERR_NVS_INVALID_LENGTH || err == ESP_ERR_NVS_TYPE_MISMATCH;
}

/** @brief 记录单键迁移失败，缺失为正常。 @param key: 旧键名。 @param err: 处理结果。 */
void logSkipped(const char *key, esp_err_t err) noexcept
{
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        FW_LOGW(fw::TraceCat::kStore, "cfg v1: rtk/%s %s (%s)", key,
                isPermanentFormatError(err) ? "invalid, dropped" : "transient failure, retry later",
                esp_err_to_name(err));
    }
}

/** @brief 撤销不可用的目标键。 @param key: 目标键。 */
void discardCfgKey(const LayoutKey &key) noexcept
{
    const auto err = nvs_store_erase_cfg_key(key.ns.data(), key.name.data());
    if (err != ESP_OK) {
        logCfgError("discard", key, err);
    }
}

/** @brief 写入、读回比对并提交迁移目标。 @param key: 目标键。 @param value: 转换后的字节。
 * @param check: 读回缓冲，容量等于 value。 @retval ESP_OK 已验证并提交；其他为失败。 */
[[gnu::noinline]] esp_err_t writeVerified(const LayoutKey &key, std::span<const uint8_t> value,
                                          std::span<uint8_t> check) noexcept
{
    nvs_handle_t handle = 0U;
    auto err = nvs_store_open_cfg(key.ns.data(), NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    size_t len = check.size();
    if (key.scalar) {
        err = nvs_set_u8(handle, key.name.data(), value.front());
        if (err == ESP_OK) {
            err = nvs_get_u8(handle, key.name.data(), check.data());
        }
    } else {
        err = nvs_set_blob(handle, key.name.data(), value.data(), value.size());
        if (err == ESP_OK) {
            err = nvs_get_blob(handle, key.name.data(), check.data(), &len);
        }
    }
    if (err == ESP_OK && (len != value.size() || !std::ranges::equal(value, check))) {
        err = ESP_ERR_INVALID_STATE;
    }
    // 新值先持久化，旧键才能安全删除。
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

/** @brief 搬移一个格式不变的旧键。 @param legacy: rtk 读写句柄。 @param oldKey: 旧键名。
 * @param key: 目标键。 @param valid: 旧值校验函数。 @param bufs: 启动期工作缓冲。
 * @return true 已处理（迁移成功、缺失或永久损坏已删除）；false 暂时失败需下次重试。 */
template <size_t Capacity, typename Validate>
[[gnu::noinline]] bool moveKey(nvs_handle_t legacy, const char *oldKey, const LayoutKey &key,
                               Validate valid, const CfgBuffers &bufs) noexcept
{
    static_assert(Capacity <= kCfgScratchSlotBytes);
    const auto value = bufs.value.first(Capacity);
    std::ranges::fill(value, uint8_t{0U});
    size_t len = value.size();
    auto err = key.scalar ? nvs_get_u8(legacy, oldKey, value.data())
                          : nvs_get_blob(legacy, oldKey, value.data(), &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true;
    }
    if (err == ESP_OK) {
        const auto bytes = value.first(len);
        if (!valid(bytes)) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            const auto check = bufs.check.first(len);
            std::ranges::fill(check, uint8_t{0U});
            err = writeVerified(key, bytes, check);
            if (err == ESP_OK) {
                err = eraseKey(legacy, oldKey);
                logSkipped(oldKey, err);
                return err == ESP_OK;
            }
            discardCfgKey(key);
            logSkipped(oldKey, err);
            return false;
        }
    }
    if (isPermanentFormatError(err)) {
        discardCfgKey(key);
        logSkipped(oldKey, err);
        const auto erased = eraseKey(legacy, oldKey);
        if (erased != ESP_OK) {
            logSkipped(oldKey, erased);
            return false;
        }
        return true;
    }
    // 暂时读取错误：保留旧键待下次重试，不改目标键。
    logSkipped(oldKey, err);
    return false;
}

/** @brief 用有效的旧 blob 替换相应字段；缺失时保留已迁移字段。
 * @param legacy: rtk 句柄。 @param key: 旧键名。 @param field: 输入的已迁移值或输出的旧值。
 * @param defaults: 读取失败时的字段默认值。 @param valid: 字段校验函数。
 * @retval ESP_OK 已采用旧值；ESP_ERR_NVS_NOT_FOUND 缺失；其他为读取或校验错误。 */
template <typename Field, typename Validate>
[[gnu::noinline]] esp_err_t overlayBlob(nvs_handle_t legacy, const char *key, Field &field,
                                        const Field &defaults, Validate valid) noexcept
{
    Field value{};
    size_t len = sizeof(value);
    auto err = nvs_get_blob(legacy, key, &value, &len);
    if (err == ESP_OK) {
        if (len == sizeof(value) && valid(value)) {
            field = value;
        } else {
            err = ESP_ERR_INVALID_SIZE;
        }
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        field = defaults;
        logSkipped(key, err);
    }
    return err;
}

/** @brief 删除合并记录中已存在（已迁移或永久损坏）的旧键。
 * @param legacy: rtk 读写句柄。 @param fields: 两个源键的名字及读取结果。
 * @return true 全部删除成功；false 存在删除失败需重试。 */
bool eraseMergeSources(nvs_handle_t legacy,
                       const std::array<std::pair<const char *, esp_err_t>, 2U> &fields) noexcept
{
    bool allErased = true;
    for (const auto &[source, status] : fields) {
        if (status != ESP_ERR_NVS_NOT_FOUND) {
            const auto erased = eraseKey(legacy, source);
            if (erased != ESP_OK) {
                logSkipped(source, erased);
                allErased = false;
            }
        }
    }
    return allErased;
}

using MergeFields = std::array<std::pair<const char *, esp_err_t>, 2U>;

/** @brief 合并写入失败时按需恢复掉电前留存的已迁移目标，否则撤销不可用目标。
 * @param key: 目标键。 @param prevBytes: 迁移前已存在的合法目标字节；空视图表示无先前目标。
 * @param checkBuf: 读回校验缓冲。 @param fields: 两个源键的读取结果。 */
[[gnu::noinline]] void rollbackMerge(const LayoutKey &key, std::span<const uint8_t> prevBytes,
                                     std::span<uint8_t> checkBuf,
                                     const MergeFields &fields) noexcept
{
    const auto base = fields.front().second;
    const auto ext = fields.back().second;
    const bool resuming =
        base == ESP_ERR_NVS_NOT_FOUND || (base != ESP_OK && ext == ESP_ERR_NVS_NOT_FOUND);
    if (!prevBytes.empty() && resuming) {
        const auto check = checkBuf.first(prevBytes.size());
        std::ranges::fill(check, uint8_t{0U});
        const auto restored = writeVerified(key, prevBytes, check);
        if (restored != ESP_OK) {
            logCfgError("restore", key, restored);
        }
    } else {
        discardCfgKey(key);
    }
}

/** @brief 验证合并后的目标记录，成功后删除已迁移或永久损坏的源键。
 * @param legacy: rtk 句柄。 @param key: 目标键。 @param valueBytes: 合并结果字节。
 * @param prevBytes: 迁移前已存在的合法目标字节；空视图表示无先前目标。
 * @param checkBuf: 读回校验缓冲。 @param fields: 两个源键的名字及各自的读取结果。
 * @return true 两个源键均已处理；false 存在暂时失败，保留旧键待下次重试。 */
[[gnu::noinline]] bool finishMerge(nvs_handle_t legacy, const LayoutKey &key,
                                   std::span<const uint8_t> valueBytes,
                                   std::span<const uint8_t> prevBytes, std::span<uint8_t> checkBuf,
                                   const MergeFields &fields) noexcept
{
    if (std::ranges::all_of(
            fields, [](const auto &field) { return field.second == ESP_ERR_NVS_NOT_FOUND; })) {
        return true;
    }
    const auto isTransient = [](const auto &field) {
        return field.second != ESP_OK && field.second != ESP_ERR_NVS_NOT_FOUND &&
               !isPermanentFormatError(field.second);
    };
    if (std::ranges::any_of(fields, isTransient)) {
        return false;
    }

    const bool hasValid =
        std::ranges::any_of(fields, [](const auto &field) { return field.second == ESP_OK; });
    if (!hasValid && prevBytes.empty()) {
        // 存在的源键全部为永久格式错误，无有效目标可写，直接删除损坏旧键。
        discardCfgKey(key);
        return eraseMergeSources(legacy, fields);
    }

    const auto check = checkBuf.first(valueBytes.size());
    std::ranges::fill(check, uint8_t{0U});
    const auto err = writeVerified(key, valueBytes, check);
    if (err != ESP_OK) {
        // 掉电前可能已删掉了部分源键，先前的目标记录可能是这些字段的唯一副本。
        rollbackMerge(key, prevBytes, checkBuf, fields);
        logCfgError("merge", key, err);
        return false;
    }
    return eraseMergeSources(legacy, fields);
}

/** @brief 合并 HTTP 基础配置与扩展。 @param legacy: rtk 读写句柄。 @param bufs: 工作缓冲。
 * @return true 已处理。 */
[[gnu::noinline]] bool moveHttp(nvs_handle_t legacy, const CfgBuffers &bufs) noexcept
{
    constexpr auto *kBase = "json_srv";
    constexpr auto *kExt = "json_ext";
    HttpRecord record{};
    std::span<const uint8_t> prevBytes{};
    const auto targetErr = readCfgRecord(kHttpTarget, record, bufs.io);
    if (targetErr == ESP_OK) {
        std::memcpy(bufs.prev.data(), &record, sizeof(record));
        prevBytes = bufs.prev.first(sizeof(record));
    } else if (targetErr != ESP_ERR_NVS_NOT_FOUND && !isPermanentFormatError(targetErr)) {
        logCfgError("read", kHttpTarget, targetErr);
        return false;
    }
    const HttpRecord defaults{};
    const auto base =
        overlayBlob(legacy, kBase, record.base, defaults.base, [](const auto &) { return true; });
    const auto ext = overlayBlob(legacy, kExt, record.ext, defaults.ext, validHttpExt);
    if (base == ESP_OK && ext == ESP_ERR_NVS_NOT_FOUND) {
        // 迁移先删基础键。基础键仍存在时，缺失的扩展须使用默认值。
        record.ext = defaults.ext;
    }
    std::memcpy(bufs.value.data(), &record, sizeof(record));
    return finishMerge(legacy, kHttpTarget, bufs.value.first(sizeof(record)), prevBytes, bufs.check,
                       {{{kBase, base}, {kExt, ext}}});
}

/** @brief 读取并展开旧版 NTRIP 字段。 @param legacy: rtk 句柄。 @param[in,out] record: 目标记录。
 * @retval overlayBlob 读取状态。 */
[[gnu::noinline]] esp_err_t overlayLegacyNtrip(nvs_handle_t legacy, NtripRecord &record) noexcept
{
    NtripFields old{};
    const auto base = overlayBlob(legacy, "ntrip_v1", old, NtripFields{},
                                  [](const auto &fields) { return validNtripFields(fields); });
    if (base != ESP_ERR_NVS_NOT_FOUND) {
        record.fields = expandNtrip(old);
    }
    return base;
}

/** @brief 非法 TLS 开关时同步关闭先前目标中的 NTRIP 开关与 TLS（fail-closed）。
 * @param prevBuf: 先前目标记录字节槽。 */
[[gnu::noinline]] void failClosePreviousNtrip(std::span<uint8_t> prevBuf) noexcept
{
    NtripRecord prev{};
    std::memcpy(&prev, prevBuf.data(), sizeof(prev));
    prev.fields.enable = 0U;
    prev.tls = 0U;
    std::memcpy(prevBuf.data(), &prev, sizeof(prev));
}

/** @brief 合并 NTRIP 配置与 TLS 开关。 @param legacy: rtk 读写句柄。 @param bufs: 工作缓冲。
 * @return true 已处理。 */
[[gnu::noinline]] bool moveNtrip(nvs_handle_t legacy, const CfgBuffers &bufs) noexcept
{
    constexpr auto *kBase = "ntrip_v1";
    constexpr auto *kTls = "ntrip_tls";
    NtripRecord record{};
    bool hasPrevious = false;
    const auto targetErr = readCfgRecord(kNtripTarget, record, bufs.io);
    if (targetErr == ESP_OK) {
        std::memcpy(bufs.prev.data(), &record, sizeof(record));
        hasPrevious = true;
    } else if (targetErr != ESP_ERR_NVS_NOT_FOUND && !isPermanentFormatError(targetErr)) {
        logCfgError("read", kNtripTarget, targetErr);
        return false;
    }
    const auto base = overlayLegacyNtrip(legacy, record);
    uint8_t tls = 0U;
    auto ext = nvs_get_u8(legacy, kTls, &tls);
    if (ext == ESP_OK && tls > 1U) {
        ext = ESP_ERR_INVALID_ARG;
    }
    if (ext == ESP_OK || base == ESP_OK) {
        // 基础键刚从旧值恢复，缺失的 TLS 使用默认值。
        record.tls = tls;
    }
    if (ext != ESP_OK && ext != ESP_ERR_NVS_NOT_FOUND) {
        // 保持旧固件的 fail-closed 行为：非法 TLS 设置不能触发明文连接。
        record.tls = 0U;
        record.fields.enable = 0U;
        if (hasPrevious) {
            failClosePreviousNtrip(bufs.prev);
        }
        logSkipped(kTls, ext);
    }
    std::memcpy(bufs.value.data(), &record, sizeof(record));
    const std::span<const uint8_t> prevBytes =
        hasPrevious ? bufs.prev.first(sizeof(record)) : std::span<const uint8_t>{};
    return finishMerge(legacy, kNtripTarget, bufs.value.first(sizeof(record)), prevBytes,
                       bufs.check, {{{kBase, base}, {kTls, ext}}});
}

/** @brief 处理布局 v1 的旧键。 @param bufs: 启动期工作缓冲。
 * @retval ESP_OK 全部已知键已处理或不存在；其他为需重试。 */
[[gnu::noinline]] esp_err_t migrateV1(const CfgBuffers &bufs) noexcept
{
    nvs_handle_t legacy = 0U;
    auto err = nvs_store_open_cfg(NVS_STORE_LEGACY_NAMESPACE, NVS_READONLY, &legacy);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    nvs_close(legacy);
    err = nvs_store_open_cfg(NVS_STORE_LEGACY_NAMESPACE, NVS_READWRITE, &legacy);
    if (err != ESP_OK) {
        return err;
    }

    const auto boolean = [](std::span<const uint8_t> bytes) { return bytes.front() <= 1U; };
    bool allHandled = true;
    allHandled =
        moveKey<core::kAntennaHeightBytes>(
            legacy, "ant_height", layoutKey(kPhoneHeightKey),
            [](const auto bytes) { return bytes.size() == core::kAntennaHeightBytes; }, bufs) &&
        allHandled;
    allHandled =
        moveKey<1U>(legacy, "ppp_enable", layoutKey(kPhonePppKey), boolean, bufs) && allHandled;
    allHandled =
        moveKey<core::kSatConfigBlobBytes>(
            legacy, "sat_cfg", layoutKey(kPhoneSatCfgKey),
            [](const auto bytes) { return core::decodeSatTrackConfig(bytes).has_value(); }, bufs) &&
        allHandled;
    constexpr size_t kAlarmBytes = size_t{NVS_STORE_ALARM_MAX} * NVS_STORE_ADDR_LEN;
    constexpr LayoutKey kAlarms{layoutName(NVS_STORE_LINK_NAMESPACE),
                                layoutName(NVS_STORE_ALARM_KEY), false};
    allHandled = moveKey<kAlarmBytes>(
                     legacy, NVS_STORE_ALARM_KEY, kAlarms,
                     [](const auto bytes) {
                         return !bytes.empty() && bytes.size() % NVS_STORE_ADDR_LEN == 0U;
                     },
                     bufs) &&
                 allHandled;
    allHandled =
        moveKey<1U>(legacy, "pair_next", layoutKey(kBtPairNextKey), boolean, bufs) && allHandled;
    allHandled = moveHttp(legacy, bufs) && allHandled;
    allHandled = moveNtrip(legacy, bufs) && allHandled;
    // 已存在的 MQTT 两种长度原样搬移，最长为 262 B。
    allHandled =
        moveKey<kMqttRecordBytes>(
            legacy, "mqtt_v1", layoutKey(kMqttRecordKey),
            [](const auto bytes) {
                return bytes.size() == kMqttLegacyBytes || bytes.size() == kMqttRecordBytes;
            },
            bufs) &&
        allHandled;
    nvs_close(legacy);
    return allHandled ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/** @brief 读取启动布局版本，缺失按 v1。 @param[out] layout: 版本。
 * @retval ESP_OK 读出或缺失；其他为 NVS 读取错误。 */
esp_err_t readLayout(uint16_t &layout) noexcept
{
    nvs_handle_t handle = 0U;
    auto err = nvs_store_open_cfg(NVS_STORE_MIG_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_get_u16(handle, NVS_STORE_LAYOUT_KEY, &layout);
        nvs_close(handle);
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        layout = 1U;
        return ESP_OK;
    }
    return err;
}

/** @brief 记录头或格式损坏时仅删除该键（ADR-0029 §4.4），暂时的 NVS 读错误不删数据。
 * @param key: 配置记录键。 @param bufs: 工作缓冲。 */
template <typename Record>
[[gnu::noinline]] void checkCfgRecord(const LayoutKey &key, const CfgBuffers &bufs) noexcept
{
    Record record{};
    const auto err = readCfgRecord(key, record, bufs.io);
    if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_OK) {
        return;
    }
    if (!isPermanentFormatError(err)) {
        logCfgError("read", key, err);
        return;
    }

    const auto erased = nvs_store_erase_cfg_key(key.ns.data(), key.name.data());
    FW_LOGW(fw::TraceCat::kStore, "cfg: invalid %s/%s, erase key (%s)", key.ns.data(),
            key.name.data(), esp_err_to_name(erased));
}

/** @brief 执行旧布局的升级，全部已知键处理完才提交当前版本。 @param layout: 已读取的旧版本。
 * @param bufs: 启动期工作缓冲。 @retval ESP_OK 已升级；其他为仍有暂时失败或无法写入布局。 */
[[gnu::noinline]] esp_err_t advanceLayout(uint16_t layout, const CfgBuffers &bufs) noexcept
{
    // ADR-0029 §4.4：低于最低可迁移版本时清除除 fence 外的全部用户命名空间。
    const auto err = layout < kCfgLayoutMin ? nvs_store_clear_user_except_fence() : migrateV1(bufs);
    return err == ESP_OK ? nvs_store_write_current_layout() : err;
}

/** @brief 在给定工作缓冲中执行布局升级与 v2 记录巡检。 @param layout: 当前布局版本。
 * @param bufs: 工作缓冲。 */
[[gnu::noinline]] void runCfgLayoutWork(uint16_t layout, const CfgBuffers &bufs) noexcept
{
    if (layout < kCfgLayoutCurrent) {
        const auto advanced = advanceLayout(layout, bufs);
        if (advanced != ESP_OK) {
            FW_LOGW(fw::TraceCat::kStore, "cfg: cannot finish layout migration (%s)",
                    esp_err_to_name(advanced));
        }
    }
    checkCfgRecord<HttpRecord>(kHttpTarget, bufs);
    checkCfgRecord<NtripRecord>(kNtripTarget, bufs);
}

constinit uint16_t s_pending_cfg_layout = 0U;

/** @brief 启动分配器回调：使用借出的缓冲执行 cfg 布局迁移。
 * @param buffer: 启动期临时缓冲。 @param capacity: 缓冲字节数。
 * @retval ESP_OK 已执行；ESP_ERR_NO_MEM 缓冲不足。 */
esp_err_t migrateCfgWithScratch(uint8_t *buffer, size_t capacity) noexcept
{
    if (buffer == nullptr || capacity < kCfgScratchTotalBytes) {
        return ESP_ERR_NO_MEM;
    }
    const auto bufs = makeCfgBuffers({buffer, capacity});
    runCfgLayoutWork(s_pending_cfg_layout, bufs);
    return ESP_OK;
}

/** @brief 主机测试未提供启动分配器时使用的栈回退路径。 @param layout: 当前布局版本。 */
[[gnu::noinline]] void runCfgLayoutFallback(uint16_t layout) noexcept
{
    std::array<uint8_t, kCfgScratchTotalBytes> local{};
    const auto bufs = makeCfgBuffers(local);
    runCfgLayoutWork(layout, bufs);
}

} // namespace

void migrateLegacyEeprom(nvs_store_boot_scratch_fn withScratch) noexcept
{
    const auto error = runMigration(withScratch);
    if (error != ESP_OK) {
        FW_LOGW(fw::TraceCat::kStore, "Legacy config migration failed, will retry: %s",
                esp_err_to_name(error));
    }
}

LayoutStatus migrateCfgLayout(nvs_store_boot_scratch_fn withScratch) noexcept
{
    uint16_t layout = 0U;
    const auto err = readLayout(layout);
    if (err != ESP_OK) {
        FW_LOGW(fw::TraceCat::kStore, "cfg: cannot read layout (%s)", esp_err_to_name(err));
        return LayoutStatus::kCompatible;
    }
    if (layout > kCfgLayoutCurrent) {
        FW_LOGW(fw::TraceCat::kStore, "cfg: layout %u is newer than supported %u",
                static_cast<unsigned>(layout), static_cast<unsigned>(kCfgLayoutCurrent));
        return LayoutStatus::kNewer;
    }
    if (withScratch != nullptr) {
        s_pending_cfg_layout = layout;
        const auto scratchErr = withScratch(&migrateCfgWithScratch);
        if (scratchErr != ESP_OK) {
            FW_LOGW(fw::TraceCat::kStore, "cfg: boot scratch unavailable (%s)",
                    esp_err_to_name(scratchErr));
        }
        return LayoutStatus::kCompatible;
    }
    runCfgLayoutFallback(layout);
    return LayoutStatus::kCompatible;
}

} // namespace app::store
