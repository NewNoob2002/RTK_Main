// ADR-0027。仅 kLink 调用，无堆、无阻塞。v2 控制与状态走有序队列，v1 状态保留最新值槽。
#pragma once
#include <algorithm>
#include <array>
#include "core/AlarmExtV2.hpp"
#include "core/CommandRouter.hpp"
#include "core/Transport.hpp"
#include "DevProtoAlarmV2.h"

namespace app::speaker {
inline constexpr size_t kSnapshotBytes = 5U;
inline constexpr uint8_t kTestReason = 5U;
inline constexpr uint8_t kRemoved = 3U;
inline constexpr uint16_t kRestartSeconds = 10U;
struct State {
    bool configured{};
    bool pairing{};
    bool removed{};
    uint32_t revision{};
    std::array<uint8_t, kSnapshotBytes> previous{};
};
inline constinit State s_state{};

/** @brief 编码已协商的状态。 @param s: 基础状态。 @param type: 推送或应答。 @param[out] reply: 完整帧。 @retval true 编码成功。 */
inline bool encode(const proto::alarm::Status &s, uint8_t type, core::Reply &reply) noexcept
{
    const auto &ext = core::s_speaker;
    spk_status_t v{};
    v.base = {s.seq, s.state, s.level, s.fixQuality, s.batteryPct, s.flags, s.uptimeMs};
    if (ext.low) {
        v.base.flags |= 8U;
    }
    v.fence_id = UINT8_MAX;
    v.sound = UINT8_MAX;
    v.event_id = ext.event;
    if ((s.flags & proto::alarm::kFlagTestOverride) != 0U) {
        v.reason = kTestReason;
    } else if (ext.remote) {
        v.reason = UINT8_MAX;
    } else if (s.level != 0U && ext.slot != UINT8_MAX) {
        v.reason = 1U;
        v.fence_id = ext.slot;
        v.sound = ext.sound;
    }
    std::array<uint8_t, SPK_STATUS_LEN> data{};
    if (spk_encode_status(&v, data.data(), data.size()) == 0U) {
        return false;
    }
    reply.len = spk_frame(reply.buf.data(), reply.buf.size(), DEV_PROTO_ALARM_MSG_STATUS,
                          proto::sender::kDevice, type, data.data(), data.size());
    return reply.len != 0U;
}

/** @brief 仅对已准入的报警器协商。 @param self: 设备信息。 @param frame: 请求。 @param[out] reply: 身份应答。 @retval 路由结果。 */
inline core::DispatchResult hello(const void *self, const proto::FrameView &frame, uint32_t,
                                  core::Reply &reply) noexcept
{
    spk_hello_t req{};
    if (frame.type != proto::msg_type::kPush || frame.sender != DEV_PROTO_SENDER_ALARM ||
        !spk_decode_hello(frame.payload.data(), frame.payload.size(), &req) || req.version < 2U) {
        return core::DispatchResult::kNoReply;
    }
    const auto &info = *static_cast<const core::DeviceInfo *>(self);
    auto &ext = core::s_speaker;
    spk_accept_t response{};
    response.version = 2U;
    response.caps = 1U;
    response.accepted = (!ext.peer || ext.peer == ext.current) ? 1U : 0U;
    const auto fw = info.fwVer.view().substr(0, sizeof(response.fw));
    std::ranges::copy(fw, std::begin(response.fw));
    std::ranges::copy(info.sn.view(), std::begin(response.serial));
    std::array<uint8_t, SPK_ACCEPT_LEN> data{};
    if (spk_encode_accept(&response, data.data(), data.size()) == 0U) {
        return core::DispatchResult::kNoReply;
    }
    reply.len = spk_frame(reply.buf.data(), reply.buf.size(), SPK_HELLO, proto::sender::kDevice,
                          proto::msg_type::kPush, data.data(), data.size());
    if (reply.len == 0U) {
        return core::DispatchResult::kNoReply;
    }
    if (response.accepted != 0U) {
        ext.peer = ext.current;
        s_state.configured = false;
        s_state.removed = false;
    }
    return core::DispatchResult::kReply;
}
inline constexpr std::array kRoutes{
    core::Route{SPK_HELLO, core::kRoleAlarm,
                [](void *self, const proto::FrameView &frame, uint32_t now,
                   core::Reply &reply) noexcept { return hello(self, frame, now, reply); }}};

/** @brief 发送有序帧。 @param tx: 传输层。 @param id: 消息号。 @param data: 负载。 @retval true 已入队。 */
inline bool send(core::Transport &tx, uint16_t id, std::span<const uint8_t> data) noexcept
{
    const auto peer = core::s_speaker.peer;
    if (!peer) {
        return false;
    }
    std::array<uint8_t, DEV_PROTO_HEADER_LEN + SPK_PARAMS_LEN + DEV_PROTO_CRC_LEN> buf{};
    const auto len = spk_frame(buf.data(), buf.size(), id, proto::sender::kDevice,
                               id == SPK_CONTROL ? proto::msg_type::kPush : proto::msg_type::kSet,
                               data.data(), data.size());
    core::ReplyCredit credit{};
    if (len == 0U || !fw::isOk(tx.reserveReply(*peer, credit))) {
        return false;
    }
    return fw::isOk(tx.commitReply(credit, std::span{buf}.first(len)));
}

/** @brief 尽力通知链路事件。 @param tx: 传输层。 @param event: 协议事件。 */
inline void control(core::Transport &tx, uint8_t event) noexcept
{
    const spk_control_t value{event, event == 2U ? kRestartSeconds : uint16_t{0}};
    std::array<uint8_t, SPK_CONTROL_LEN> bytes{};
    if (spk_encode_control(&value, bytes.data(), bytes.size()) != 0U) {
        static_cast<void>(send(tx, SPK_CONTROL, bytes));
    }
}
} // namespace app::speaker
