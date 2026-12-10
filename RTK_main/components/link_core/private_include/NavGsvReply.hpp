// 0x0A/0x11/0x61 Nav 长应答的私有装配，供 LinkService 与手机路由共享。
// 启动期装配一次，运行时必须满足三条不变量（纯组件不引入 FreeRTOS 头，不变量由链路单任务架构与断言共同保证）：
// 1. 线程归属：仅 kLink 单任务访问（dispatchPending / pollDeferred），非 ISR，不得从其他任务或回调并发读写。
// 2. 同步借出：仅在单次路由分发或延迟轮询调用期间置 active=true 借出 buffer，调用返回前必须复位 active=false，
//    不得嵌套借出，也不得跨轮询保留对 buffer 的引用。
// 3. 深拷贝释放：sendReply() 经 commitReply() 将 buffer.first(length) 深拷贝进每会话 SPP TX 环后立即清零 length，
//    发送后同一 buffer 即可被下一条消息或另一 SPP 通道安全复用。
#pragma once

#include <span>

#include "core/Reply.hpp"
#include "core/Transport.hpp"
#include "proto/Frame.hpp"

namespace core {

inline constexpr uint16_t kNavGsvId = 0x0AU;
inline constexpr uint16_t kNavMountpointsId = 0x11U;
inline constexpr uint16_t kNavFenceDetailId = 0x61U;
inline constexpr uint16_t kNavFenceEditId = 0x62U;

struct NavGsvReply {
    using Reserve = fw::Status (*)(SessionHandle, ReplyCredit &) noexcept;

    std::span<uint8_t> buffer{};
    Reserve reserve = nullptr;
    // 仅在当前 Nav 长应答的同步路由或轮询中置 true，不得嵌套借出；sendReply 深拷贝并清零 length 后可立即复用。
    bool active = false;
    size_t length = 0U;
    void *fenceContext = nullptr;
    size_t (*fence)(void *, const proto::FrameView &, std::span<uint8_t>,
                    DeferredHook &) noexcept = nullptr;
};

/**
 * @brief 取链路任务持有的专用应答状态。
 * @retval 状态引用，启动期配置后由链路任务独占。
 * @note 非 ISR。
 */
inline NavGsvReply &navGsvReply() noexcept
{
    static constinit NavGsvReply state{};
    return state;
}

} // namespace core
