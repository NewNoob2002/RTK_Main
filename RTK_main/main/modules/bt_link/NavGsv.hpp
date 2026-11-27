// 紧凑 Nav GSV 编码，输入为已发布的卫星表。
// 纯函数，无分配、不阻塞。调用者独占输出缓冲。
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "gnss/Types.hpp"

namespace app {

/**
 * @brief 按 GP、GL、GA、GB、GQ、GI 顺序编码已合并的卫星，每句最多四颗。
 * @param table: 一个已发布历元。空表输出 GP 空组。
 * @param[out] out: 目标缓冲。容量不足时缩短当前组并结束输出。
 * @retval 有效字节数。连一条完整语句都放不下则返回 0。
 * @note 线程安全、非 ISR。
 */
[[nodiscard]] size_t encodeNavGsv(const gnss::SatTable &table, std::span<uint8_t> out) noexcept;

} // namespace app
