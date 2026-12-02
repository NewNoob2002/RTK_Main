// 0x0A/0x61 Nav 长应答的私有装配，供 LinkService 与手机路由共享。
// 启动期装配一次，运行时仅由同一个链路任务访问，非 ISR。
#pragma once

#include <span>

#include "core/Reply.hpp"
#include "core/Transport.hpp"
#include "proto/Frame.hpp"

namespace core {

inline constexpr uint16_t kNavGsvId = 0x0AU;

struct NavGsvReply {
    using Reserve = fw::Status (*)(SessionHandle, ReplyCredit &) noexcept;

    std::span<uint8_t> buffer{};
    Reserve reserve = nullptr;
    // 只在路由同步处理当前 Nav 长应答 时借出 buffer。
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
