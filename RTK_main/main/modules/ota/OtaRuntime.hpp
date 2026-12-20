// OTA 槽查询、启动回滚和 otadata 操作仲裁（ADR-0019）。
// 启动、kLink、httpd、控制台任务调用，非 ISR。
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "esp_ota_ops.h"
#include "fw/Status.hpp"
#include "modules/ota/OtaPolicy.hpp"

namespace app::ota {

enum class Operation : uint8_t { kIdle, kUpload, kConfirm, kRollback };
enum class SwitchResult : uint8_t { kOk, kBusy, kNoValidOther, kFlash };

/** @brief 取定长 app 描述符字段。 @param field: 原始字段。 @retval 截至首个 NUL 的视图。 @note 不阻塞。 */
[[nodiscard]] std::string_view imageText(std::span<const char> field) noexcept;

/** @brief 读取槽状态。 @param part: 槽指针，可空。 @retval 槽状态，读不到时为 undefined。 @note 可访问 Flash。 */
[[nodiscard]] esp_ota_img_states_t partitionState(const esp_partition_t *part) noexcept;

/** @brief 取得契约状态名。 @param state: IDF OTA 槽状态。 @retval 静态的小写名称。 @note 不阻塞。 */
[[nodiscard]] const char *stateName(esp_ota_img_states_t state) noexcept;

/** @brief 标记另一槽已开始写入，在成功提交前抑制其版本显示。 @note 仅 httpd 调用，不阻塞。 */
void markOtherSlotDirty() noexcept;

/** @brief 清除另一槽的未完成写入标记。 @note 仅 httpd 成功提交后调用，不阻塞。 */
void clearOtherSlotDirty() noexcept;

/**
 * @brief 读取另一应用槽的可信版本号；查询失败或本次启动写入未完成时返回空
 * @param part: 另一应用槽指针，可空
 * @param[out] desc: 调用方提供的描述符缓冲；返回非空时其 version 字段有效
 * @retval 指向 desc.version 的版本视图；不可信或不可读时返回 std::nullopt
 * @note 可访问 Flash；返回值生命周期与 desc 一致。
 */
[[nodiscard]] std::optional<std::string_view> otherSlotVersion(const esp_partition_t *part,
                                                               esp_app_desc_t &desc) noexcept;

/** @brief 尝试独占 OTA 状态修改。 @param op: 非空闲操作。 @retval true 已取得。 @retval false 其他操作占用。 @note 不阻塞。 */
[[nodiscard]] bool beginOperation(Operation op) noexcept;

/** @brief 释放 OTA 状态修改权。 @note 仅当前所有者调用，不阻塞。 */
void endOperation() noexcept;

/** @brief 查询上传或手动切槽是否在进行或已提交待重启。 @retval true OTA 会话占用。 @retval false 无此类操作。 @note 不阻塞。 */
[[nodiscard]] bool transferBusy() noexcept;

/**
 * @brief 验证另一槽并设置为启动槽，成功时保留 OTA 与重启权供调用端回执后重启。
 * @param[out] desc: 成功时填充目标镜像描述符。
 * @retval kOk 已设启动槽；其他表示忙、无合法镜像或写失败，均释放已获取的操作权。
 * @note 启动、HTTP 或控制台任务，可等待 Flash，非 ISR。
 */
[[nodiscard]] SwitchResult switchToOther(esp_app_desc_t &desc) noexcept;

/** @brief 保存最近上传结果。 @param result: 生命周期覆盖本次启动的静态字符串。 @note httpd 调用，不阻塞。 */
void rememberUpload(const char *result) noexcept;

/** @brief 查询最近上传结果。 @retval 静态结果字符串，无上传时为 none。 @note 不阻塞。 */
[[nodiscard]] const char *lastUpload() noexcept;

/** @brief 启动成功后发布待确认状态及计时起点。 @note 仅启动任务调用，可访问 Flash。 */
void bootReady() noexcept;

/** @brief 对启动失败的待确认镜像尝试立即回滚。 @note 仅启动任务调用，可重启。 */
void bootFailed() noexcept;

/** @brief 查询待确认状态是否已武装（无锁快速路径，稳态避免无谓采样执行器）。 @retval true 等待确认。 @note 任意任务，不阻塞。 */
[[nodiscard]] bool confirmationArmed() noexcept;

/**
 * @brief 检查确认延时及活跃执行器轮次进展，均达标时执行一次确认
 * @param executors: 当前活跃执行器快照（至少 kLink 活跃；达延时后须全部推进至少一轮）
 * @note 仅 kLink 调用，确认时访问 Flash。
 */
void pollConfirmation(const ExecutorSnapshot &executors) noexcept;

/** @brief 标记当前运行镜像有效。 @retval kOk 确认成功。 @retval 其他 IDF 失败映射。 @note 调用者须独占 OTA 操作，可访问 Flash。 */
[[nodiscard]] fw::Status confirm() noexcept;

/** @brief 标记当前运行镜像无效并重启。 @retval 失败时返回 IDF 状态映射；成功会重启。 @note 调用者须独占 OTA 操作或尚未启动业务。 */
[[nodiscard]] fw::Status invalidateAndReboot() noexcept;

} // namespace app::ota
