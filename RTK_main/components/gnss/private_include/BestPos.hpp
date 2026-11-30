// CM680 的 BESTPOSB 帧、定位标准差与输出配置。
// 线程/ISR 安全：纯计算，缓冲区由调用方独占。无堆。
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "demux/Decoder.hpp"
#include "gnss/Receiver.hpp"

namespace gnss::bestpos {

extern const demux::Decoder kDecoder;
inline constexpr uint32_t kOutputBit = 1U << kOutputMsgCount;
inline constexpr size_t kAxisCount = 3U;

struct Sample {
    uint32_t solStatus = 0U;
    uint32_t posType = 0U;
    uint8_t satsUsed = 0U;
    std::array<uint32_t, kAxisCount> axisMm{};
    std::optional<uint32_t> hAccMm{};
};

/**
 * @brief 从分流器已通过 CRC 的 OEM 帧提取 BESTPOS 数据。
 * @param frame: 完整二进制帧。
 * @retval BESTPOS 字段，未解算或标准差无效时 hAccMm 为空。其它消息或长度错误返回空。
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] std::optional<Sample> parse(std::span<const uint8_t> frame) noexcept;

/**
 * @brief 计算 BESTPOSB 输出周期。
 * @param rateHz: 定位频率，0 按默认 1 Hz 处理。
 * @retval 周期（毫秒）。
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] uint32_t periodMs(uint8_t rateHz) noexcept;

/**
 * @brief 生成 CM680 在 COM1 输出 BESTPOSB 的命令。
 * @param rateHz: 定位频率。
 * @param[out] out: 命令缓冲。
 * @retval kOk 成功，kInvalidArg 周期或缓冲不合法。
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] fw::Status buildOutput(uint8_t rateHz, CmdBuf &out) noexcept;

/**
 * @brief 判断 BESTPOS 是否仍在三个输出周期内。
 * @param receivedMs: 接收时的单调时钟。
 * @param nowMs: 当前单调时钟。
 * @param rateHz: 当前定位频率。
 * @retval true 仍新鲜，false 已超时；支持 uint32_t 时钟回绕。
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool isFresh(uint32_t receivedMs, uint32_t nowMs, uint8_t rateHz) noexcept;

/**
 * @brief 保留 GST 前六字段，重写末三项标准差及 NMEA 校验和。
 * @param frame: 已校验的 GST 帧。
 * @param axisMm: 已验证的纬度、经度与高度标准差（毫米）。
 * @param[out] out: 独立输出缓冲。
 * @retval 写入的字节数，格式不符或超长返回 0，调用方可转发原始句。
 * @note 仅任务上下文使用，包含整数格式化，非 ISR。
 */
[[nodiscard]] size_t rewriteGst(std::span<const uint8_t> frame,
                                const std::array<uint32_t, kAxisCount> &axisMm,
                                std::span<uint8_t> out) noexcept;

} // namespace gnss::bestpos
