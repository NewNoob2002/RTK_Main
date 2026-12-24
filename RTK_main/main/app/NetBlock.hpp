// 4G 运行态块（ADR-0021 §2.1 / N1 裁决 #11）：执行器、控制存储与 NetModule 运行态合为一块，
// 仅在“kNormal 启动、板型有 4G 且蜂窝 UART 有效”时由启动期 boot_alloc 一次性分配（BootBuffers.cpp:91-92，含 Wi-Fi 配网模式）；其余情况零静态 RAM。
#pragma once

#include <cstddef>
#include <bit>
#include <cstdint>
#include <span>
#include <new>

#include "AppConfig.hpp"
#if RTK_CELLULAR_ENABLED
#include "AppContext.hpp"
#include "modules/net/NetModule.hpp"

namespace app {

/** kNet 执行器命令队列深度：该执行器只挂 NetModule 一个模块，控制台命令串行投递，4 足够。 */
inline constexpr size_t kNetQueueDepth = 4U;

/** 启动期 boot_alloc 外供的 4G 运行态块；构造见 constructNetBlock。 */
struct NetBlock {
    rtos::Executor executor{};
    ExecutorControlStorage<kNetQueueDepth> storage{};
    NetModule::Runtime runtime{};
};

#if defined(ESP_PLATFORM)
// 43138bc 的 NetBlock/FenceModule 分别为 7984/2192 B。其他静态段增量在 IDF size 中核对。
inline constexpr size_t kNetBlockBaseBytes = 7984U;
inline constexpr size_t kFenceModuleBaseBytes = 2192U;
// ESP32 实测请求缓冲 +192 B，分块状态和发送偏移合计 +8 B，围栏统计 +8 B，首次越界时延 +28 B（对齐后 +32 B）。
// 0x12 v1：caster 状态码、各连接槽 TLS 校验开关与槽位校验位，ESP32 实测 +16 B（13608→13624）。
// G6-2：cfg.* 精确重放缓冲、16 键有界交接、终态缓存键表与配置端口等，ESP32 实测合计 +1784 B
// （13624→15408）。
inline constexpr size_t kNetFenceGrowthBytes = 5232U;
#if RTK_FENCE_ENABLED
static_assert(sizeof(NetBlock) + sizeof(FenceModule) <=
              kNetBlockBaseBytes + kFenceModuleBaseBytes + kNetFenceGrowthBytes);
#else
static_assert(sizeof(NetBlock) <= kNetBlockBaseBytes + kNetFenceGrowthBytes);
#endif
#endif

/**
 * @brief 在外供内存上构造 NetBlock
 * @param mem: 启动期分配的内存，须不小于 sizeof(NetBlock) 且按 alignof(NetBlock) 对齐
 * @retval 构造好的块；内存不足或未对齐返回 nullptr
 * @note 仅启动任务单线程调用；不分配堆，非 ISR。
 */
[[nodiscard]] inline NetBlock *constructNetBlock(std::span<uint8_t> mem) noexcept
{
    if (mem.size() < sizeof(NetBlock) ||
        (std::bit_cast<std::uintptr_t>(mem.data()) % alignof(NetBlock)) != 0U) {
        return nullptr;
    }
    return ::new (static_cast<void *>(mem.data())) NetBlock{};
}

} // namespace app
#endif // RTK_CELLULAR_ENABLED
