#include "board/PinOverrideStore.hpp"

#include "NvsStore.h"
#include "fw/Log.hpp"
extern "C" {
#include "nvs.h"
}

#if defined(ESP_PLATFORM)
#include "hal/efuse_ll.h"
#include "soc/efuse_defs.h"
#endif

namespace app::board::pins {
namespace {

constexpr auto kKey = "pins";
struct Location {
    const char *name;
    bool backup;
};
constexpr Location kMain{NVS_STORE_FACTORY_NAMESPACE, false};
constexpr Location kBackup{NVS_STORE_BACKUP_NAMESPACE, true};
constexpr Record kInvalid{.state = State::kInvalid};

struct Copy {
    std::optional<Record> record;
    esp_err_t error = ESP_OK;
};

/** @brief 打开副本所属 NVS 实例。 @param location: 副本位置。 @param mode: 模式。 @param[out] handle: 句柄。 @return NVS 结果。 */
esp_err_t open(Location location, nvs_open_mode_t mode, nvs_handle_t &handle) noexcept
{
    return location.backup ? nvs_open(location.name, mode, &handle)
                           : nvs_store_open_cfg(location.name, mode, &handle);
}

/** @brief 读取指定副本并验证编码。 @param location: NVS 位置。 @return 记录或读取错误。 */
Copy read(Location location) noexcept
{
    nvs_handle_t handle{};
    esp_err_t error = open(location, NVS_READONLY, handle);
    if (error != ESP_OK) {
        return {std::nullopt, error};
    }
    Bytes bytes{};
    size_t size = bytes.size();
    error = nvs_get_blob(handle, kKey, bytes.data(), &size);
    nvs_close(handle);
    if (error != ESP_OK) {
        return {std::nullopt, error};
    }
    const auto record = decode(std::span{bytes}.first(size));
    return {record, record.has_value() ? ESP_OK : ESP_ERR_INVALID_SIZE};
}

/** @brief 提交并回读副本。 @param location: NVS 位置。 @param record: 要写入的记录。 @return 校验通过时为 true。 */
bool write(Location location, const Record &record) noexcept
{
    nvs_handle_t handle{};
    esp_err_t error = open(location, NVS_READWRITE, handle);
    if (error == ESP_OK) {
        Bytes bytes{};
        const size_t length = encode(record, bytes);
        error = nvs_set_blob(handle, kKey, bytes.data(), length);
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (error == ESP_OK) {
        return read(location).record == record;
    }
    FW_LOGW(fw::TraceCat::kStore, "pins NVS %s: %d", location.name, static_cast<int>(error));
    return false;
}

/** @brief 判断副本读取结果能否允许覆盖。 @param error: 读取结果。 @return 有效、缺失或已确认损坏时为 true。 */
bool replaceable(esp_err_t error) noexcept
{
    return error == ESP_OK || error == ESP_ERR_NVS_NOT_FOUND ||
           error == ESP_ERR_NVS_TYPE_MISMATCH || error == ESP_ERR_NVS_INVALID_LENGTH ||
           error == ESP_ERR_INVALID_SIZE;
}

/** @brief 从已读取的副本选择提交值。 @param main: 主副本。 @param backup: 备份。 @return 有效记录或无效状态。 */
Record select(const Copy &main, const Copy &backup) noexcept
{
    if (main.record.has_value()) {
        return *main.record;
    }
    if (backup.record.has_value()) {
        return *backup.record;
    }
    // 写入先落备份、后落主副本，任一份明确不存在且另一份只是读不出，即视为从未提交过覆盖。
    // 否则存储故障会让未改线的已出货 P2 停在配置热点、失去蓝牙（ADR-0032 §6）。
    const auto absent = [](const Copy &copy) noexcept {
        return copy.error == ESP_ERR_NVS_NOT_FOUND;
    };
    const auto damaged = [&absent](const Copy &copy) noexcept {
        return replaceable(copy.error) && !absent(copy);
    };
    return (absent(main) && !damaged(backup)) || (absent(backup) && !damaged(main)) ? Record{}
                                                                                    : kInvalid;
}

} // namespace

Record load() noexcept
{
    const auto main = read(kMain);
    return main.record.has_value() ? *main.record : select(main, read(kBackup));
}

Record validated(const Profile *defaults, Profile *effective) noexcept
{
    auto record = load();
    if (record.state == State::kNone || record.state == State::kInvalid) {
        return record;
    }
    auto items = record.items;
    Profile candidate{};
    if (defaults == nullptr || compose(*defaults, items, runtimeLimits(), true,
                                       effective != nullptr ? *effective : candidate)
                                       .error != Error::kNone) {
        record.state = State::kInvalid;
    }
    return record;
}

Status set(const Profile *defaults, Items items, bool confirm) noexcept
{
    constexpr Items kEmpty{};
    if (items != kEmpty) {
        if (defaults == nullptr) {
            return {Error::kUnsupported};
        }
        Profile candidate{};
        const auto result = compose(*defaults, items, runtimeLimits(), confirm, candidate);
        if (result.error != Error::kNone) {
            return result;
        }
    }
    return save({.items = items, .state = items == kEmpty ? State::kNone : State::kPending})
               ? Status{}
               : Status{Error::kFailed};
}

bool save(const Record &record) noexcept
{
    const auto main = read(kMain);
    const auto backup = read(kBackup);
    if (!replaceable(main.error) || !replaceable(backup.error)) {
        return false;
    }
    const auto old = select(main, backup);
    // 主副本是提交点。先建立有效的主副本（含空记录或损坏标记），再改写备份。
    if (!main.record.has_value() && !write(kMain, old)) {
        return false;
    }
    if (!write(kBackup, record) || !write(kMain, record)) {
        // 运行期写入或回读异常时尽力恢复两份；掉电时仍优先采用完整的主副本。
        const bool mainRestored = write(kMain, old);
        const bool backupRestored = write(kBackup, old);
        if (!mainRestored || !backupRestored) {
            FW_LOGE(fw::TraceCat::kStore, "pins NVS restore failed");
        }
        return false;
    }
    return true;
}

resource::Limits runtimeLimits() noexcept
{
    auto limits = resource::familyLimits(kProductFamily);
#if defined(ESP_PLATFORM)
    using resource::ChipPackage;
    switch (efuse_ll_get_chip_ver_pkg()) {
    case EFUSE_RD_CHIP_VER_PKG_ESP32D0WDQ6:
    case EFUSE_RD_CHIP_VER_PKG_ESP32D0WDQ5:
        limits.package = ChipPackage::kD0wd;
        break;
    case EFUSE_RD_CHIP_VER_PKG_ESP32U4WDH:
        limits.package = ChipPackage::kU4wdh;
        break;
    case EFUSE_RD_CHIP_VER_PKG_ESP32D0WDR2V3:
        limits.package = ChipPackage::kD0wdr2V3;
        break;
    default:
        // 未登记封装的 Flash 路由未经验证，不能用于写入或套用覆盖。
        limits.package = ChipPackage::kUnknown;
        break;
    }
    // IDF 启动探测已占用 PSRAM 总线，即使本次没有识别到外部 RAM，也保留该封装的总线引脚。
#if defined(CONFIG_SPIRAM)
    limits.psram = true;
#else
    limits.psram = limits.package == ChipPackage::kD0wdr2V3;
#endif
#if defined(CONFIG_ESP_CONSOLE_UART_NUM)
    limits.consoleUart = CONFIG_ESP_CONSOLE_UART_NUM;
#endif
#if defined(CONFIG_ESP_CONSOLE_UART_TX_GPIO) && defined(CONFIG_ESP_CONSOLE_UART_RX_GPIO)
    limits.consoleTxGpio = CONFIG_ESP_CONSOLE_UART_TX_GPIO;
    limits.consoleRxGpio = CONFIG_ESP_CONSOLE_UART_RX_GPIO;
#endif
#endif
    return limits;
}

} // namespace app::board::pins
