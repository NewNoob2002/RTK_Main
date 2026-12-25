// NMEA 2000 运行态块（ADR-0032）：TWAI 驱动、协议栈与卫星表暂存合为一块，
// 仅在“正常启动、板型支持 CAN 且 PN 通讯位为 5”时从 BootArena 分配，其余情况零静态 RAM。
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <new>
#include <span>

#include "AppConfig.hpp"
#if RTK_N2K_ENABLED
#include "board/TwaiBus.hpp"
#if RTK_GNSS_ENABLED
#include "data/GnssFix.hpp"
#include "def/GnssDef.hpp"
#endif
#include "gnss/Types.hpp"
#include "n2k/Stack.hpp"

namespace app {

/** 启动期 BootArena 外供的 NMEA 2000 运行态块。 */
struct N2kBlock {
    board::TwaiBus bus{};
    n2k::Stack stack{};
#if RTK_GNSS_ENABLED
    GnssStatus statusScratch{};
    data::GnssFix fixScratch{};
#endif
    gnss::SatTable satScratch{};
    uint32_t lastSatReadMs = 0U;
};

/**
 * @brief 在外供内存上原地构造 N2kBlock
 * @param mem: 启动期分配的内存，须不小于 sizeof(N2kBlock) 且满足 alignof(N2kBlock) 对齐
 * @retval 构造好的块；容量不足或未对齐返回 nullptr
 * @note 仅启动任务单线程调用，不分配堆，非 ISR。
 */
[[nodiscard]] inline N2kBlock *constructN2kBlock(std::span<uint8_t> mem) noexcept
{
    if (mem.size() < sizeof(N2kBlock) ||
        (std::bit_cast<std::uintptr_t>(mem.data()) % alignof(N2kBlock)) != 0U) {
        return nullptr;
    }
    return ::new (static_cast<void *>(mem.data())) N2kBlock{};
}

} // namespace app
#endif // RTK_N2K_ENABLED
