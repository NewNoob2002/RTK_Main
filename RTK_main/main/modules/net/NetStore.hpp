// net.* 设置的 NVS 持久化（ADR-0021 §2.7）：写入只由 StorageModule（kLink 任务）执行，
// 读取只在启动期单线程（BootConfig / StorageModule）。kNet 不打开 NVS。
// 堆档位：禁止区；本文件不分配堆。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "AppConfig.hpp"
#include "def/NetDef.hpp"
#include "esp_err.h"

namespace app::net_store {

using Field = std::array<char, cellular::LinkConfig::kFieldBytes>;

/** 4G 配置的持久化视图。 */
struct Config {
    ApnConfig apn{};
    bool enable = false;
};

#if RTK_CELLULAR_ENABLED
/**
 * @brief 检查文本是否可作为 4G 文本键（0..31 个可见 ASCII，禁止双引号与反斜杠）
 * @param text: 候选文本
 * @retval true 合法
 * @note 纯函数，线程/ISR 安全；双引号/反斜杠会破坏 AT+QICSGP 命令行。
 */
[[nodiscard]] bool validText(std::string_view text) noexcept;

/**
 * @brief 读取整条 4G 配置。
 * @retval 有效配置或默认值（关闭、APN 未配置）。
 * @note 启动期单线程，可阻塞，非 ISR。
 */
[[nodiscard]] Config load() noexcept;

/**
 * @brief 启动早期读取 4G 开关，整条记录有效才采用开关。
 * @retval true 开启；false 关闭、缺失或记录无效。
 * @note 启动期单线程，可阻塞，非 ISR。
 */
[[nodiscard]] bool loadEnable() noexcept;

/**
 * @brief 一次提交开关、APN 和鉴权。
 * @param cfg: 待保存配置。
 * @retval ESP_OK 已提交，其余为参数或 NVS 错误。
 * @note 仅 StorageModule（kLink 任务），可阻塞，非 ISR。
 */
[[nodiscard]] esp_err_t save(const Config &cfg) noexcept;

/** @brief 写入承载组候选记录 `net/cfg_new`（完整配置）。 @param cfg: 候选配置。 @retval ESP_OK 已提交。 @note 仅 StorageModule（kLink），可阻塞。 */
[[nodiscard]] esp_err_t saveCandidate(const Config &cfg) noexcept;

/** @brief 读取 `net/cfg_new` 候选记录，可区分缺键/无效与瞬态存储错误。 @param[out] out: 有效候选配置。 @param[out] ioError: 非空时，瞬态 NVS I/O 错误置 true。 @retval true 已读取且有效。 @note 启动或 StorageModule，可阻塞。 */
[[nodiscard]] bool loadCandidate(Config &out, bool *ioError = nullptr) noexcept;

/** @brief 清除 `net/cfg_new` 候选记录（不存在视为成功）。 @retval ESP_OK 已清除。 @note 启动或 StorageModule，可阻塞。 */
[[nodiscard]] esp_err_t clearCandidate() noexcept;
#else
/** @brief 4G 未编入时的空实现。 @param text: 忽略的候选文本。 @retval 恒 false。 */
[[nodiscard]] inline bool validText([[maybe_unused]] std::string_view text) noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现。 @retval 默认空配置。 */
[[nodiscard]] inline Config load() noexcept
{
    return {};
}
/** @brief 4G 未编入时的空实现。 @retval 恒 false。 */
[[nodiscard]] inline bool loadEnable() noexcept
{
    return false;
}
/** @brief 4G 未编入时的空实现。 @param cfg: 忽略的配置。 @retval ESP_ERR_NOT_SUPPORTED。 */
[[nodiscard]] inline esp_err_t save([[maybe_unused]] const Config &cfg) noexcept
{
    return ESP_ERR_NOT_SUPPORTED;
}
/** @brief 4G 未编入时的空实现。 @param cfg: 忽略的配置。 @retval ESP_ERR_NOT_SUPPORTED。 */
[[nodiscard]] inline esp_err_t saveCandidate([[maybe_unused]] const Config &cfg) noexcept
{
    return ESP_ERR_NOT_SUPPORTED;
}
/** @brief 4G 未编入时的空实现。 @param[out] out: 清零。 @param[out] ioError: 置 false。 @retval 恒 false。 */
[[nodiscard]] inline bool loadCandidate(Config &out, bool *ioError = nullptr) noexcept
{
    out = {};
    if (ioError != nullptr) {
        *ioError = false;
    }
    return false;
}
/** @brief 4G 未编入时的空实现。 @retval ESP_OK。 */
[[nodiscard]] inline esp_err_t clearCandidate() noexcept
{
    return ESP_OK;
}
#endif

} // namespace app::net_store
