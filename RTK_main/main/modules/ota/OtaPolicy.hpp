// OTA 启动回滚判定（ADR-0019 §2.5），不依赖 IDF。
// 纯函数，任意任务或 ISR 可调用。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace app::ota {

/// 构建标识取 ELF SHA256 的前 4 字节（8 位十六进制），与 IDF 启动日志的前缀一致（ADR-0019 §2.6）。
inline constexpr size_t kElfIdBytes = 4U;
using ElfIdText = std::array<char, kElfIdBytes * 2U + 1U>;

/**
 * @brief 将镜像描述符中的 ELF SHA256 前缀格式化为小写十六进制
 * @param sha: app_elf_sha256 字段，不足 kElfIdBytes 时返回空视图
 * @param[out] out: 调用方缓冲，返回视图引用其内容
 * @retval 8 位十六进制视图；输入过短时为空
 * @note 纯函数，不阻塞。
 */
[[nodiscard]] constexpr std::string_view elfIdText(std::span<const uint8_t> sha,
                                                   ElfIdText &out) noexcept
{
    if (sha.size() < kElfIdBytes) {
        out[0] = '\0';
        return {};
    }
    constexpr std::string_view kHex = "0123456789abcdef";
    constexpr unsigned kNibbleBits = 4U;
    constexpr unsigned kNibbleMask = 0x0FU;
    for (size_t i = 0U; i < kElfIdBytes; ++i) {
        out[i * 2U] = kHex[sha[i] >> kNibbleBits];
        out[(i * 2U) + 1U] = kHex[sha[i] & kNibbleMask];
    }
    out[kElfIdBytes * 2U] = '\0';
    return {out.data(), kElfIdBytes * 2U};
}

enum class BootOutcome : uint8_t { kFailed, kReady };
enum class RollbackAction : uint8_t { kNone, kConfirm, kInvalidate };

/// OTA 确认门控纳入观察的活跃执行器上限（kLink、kIo、kNet）。
inline constexpr size_t kMaxConfirmExecutors = 3U;

/** 单个执行器的活跃标记与轮次计数，用于 OTA 确认前校验任务仍在推进。 */
struct ExecutorSample {
    bool active = false;
    uint32_t rounds = 0U;
};

using ExecutorSnapshot = std::array<ExecutorSample, kMaxConfirmExecutors>;

/**
 * @brief 判定所有在基线时处于活跃状态的执行器是否均已推进至少一轮
 * @param baseline: 达到确认延时瞬间采样的执行器基线快照
 * @param current: 当前采样的执行器快照
 * @retval true 至少有一个活跃执行器，且每个基线活跃执行器仍活跃并推进了轮次
 * @retval false 无活跃执行器，或任一基线活跃执行器已停摆/轮次停滞
 * @note 纯函数，使用 != 比较，允许 uint32_t 轮次计数回绕。
 */
[[nodiscard]] constexpr bool executorsProgressed(const ExecutorSnapshot &baseline,
                                                 const ExecutorSnapshot &current) noexcept
{
    bool anyActive = false;
    for (size_t i = 0U; i < kMaxConfirmExecutors; ++i) {
        if (!baseline[i].active) {
            continue;
        }
        anyActive = true;
        if (!current[i].active || (current[i].rounds == baseline[i].rounds)) {
            return false;
        }
    }
    return anyActive;
}

/**
 * @brief 判定运行镜像的回滚动作
 * @param pendingVerify: 运行槽是否处于 pending_verify，其他状态不需处理
 * @param outcome: 启动是否正常完成
 * @param readyMs: 完成启动的单调时钟（ms）
 * @param nowMs: 当前单调时钟（ms）
 * @param delayMs: 确认延时（ms），小于时钟周期
 * @retval kNone 非待确认镜像或尚未达到延时
 * @retval kConfirm 待确认镜像正常运行达到延时
 * @retval kInvalidate 待确认镜像启动失败
 * @note 使用无符号差值，允许单调时钟在延时窗口内回绕。
 */
[[nodiscard]] constexpr RollbackAction rollbackAction(bool pendingVerify, BootOutcome outcome,
                                                      uint32_t readyMs, uint32_t nowMs,
                                                      uint32_t delayMs) noexcept
{
    if (!pendingVerify) {
        return RollbackAction::kNone;
    }
    if (outcome == BootOutcome::kFailed) {
        return RollbackAction::kInvalidate;
    }
    return nowMs - readyMs >= delayMs ? RollbackAction::kConfirm : RollbackAction::kNone;
}

} // namespace app::ota
