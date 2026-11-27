// 0x0A Nav GSV 长应答的私有装配，供 LinkService 与手机路由共享。
// 启动期装配一次，运行时仅由同一个链路任务访问，非 ISR。
#pragma once

#include <span>

#include "core/Transport.hpp"

namespace core {

inline constexpr uint16_t kNavGsvId = 0x0AU;

struct NavGsvReply {
    using Reserve = fw::Status (*)(SessionHandle, ReplyCredit &) noexcept;

    std::span<uint8_t> buffer{};
    Reserve reserve = nullptr;
    // 只在路由同步处理当前 0x0A 时借出 buffer。
    bool active = false;
    size_t length = 0U;
};

inline constinit NavGsvReply s_navGsvReply{};

} // namespace core
