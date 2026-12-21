// ADR-0027。仅 kLink 调用，无堆、无阻塞。v2 控制与状态走有序队列，v1 状态保留最新值槽。
#pragma once
#include <algorithm>
#include <array>
#include "core/AlarmExtV2.hpp"
#include "core/CommandRouter.hpp"
#include "core/Transport.hpp"
#include "def/SpeakerControl.hpp"
#include "def/SpeakerStatus.hpp"
#include "DevProtoAlarmV2.h"

namespace app::speaker {
inline constexpr size_t kSnapshotBytes = 6U;
inline constexpr uint8_t kTestReason = 5U;
inline constexpr uint16_t kRestartSeconds = 10U;
inline constexpr uint32_t kParamRetryMs = 2000U;
inline constexpr uint8_t kMaxParamRetries = 3U;

/** BtLink 独占的喇叭 v2 会话与业务状态（与 link_core 解耦）。 */
struct State {
    bool configured{};
    bool acked{};
    bool pairing{};
    bool removed{};
    bool remote{};
    bool low{};
    bool audible{};
    bool ringing{};
    uint8_t slot{UINT8_MAX};
    uint8_t sound{UINT8_MAX};
    uint8_t retries{};
    uint16_t event{};
    uint32_t sentRevision{};
    uint32_t ackedRevision{};
    uint32_t sentAtMs{};
    std::array<uint8_t, kSnapshotBytes> previous{};
    // 参数回读（P2 未显式设置时只 QUERY，不 SET；alarm_protocol.md §4.5）。
    bool queried{};       // 本次会话已收到 0xB3 查询应答
    bool queryPending{};  // 已发 QUERY，等待应答
    bool readbackValid{}; // readback 有效（跨会话保留，供离线显示与单字段合并）
    spk_params_t readback{};
    // 0x45/网页快照的数据源（kLink 独占）。
    uint8_t txLevel{};          // 最近编码进 0x40 的 level
    uint8_t txSound{UINT8_MAX}; // 最近编码进 0x40 的 sound
    spk_hello_t hello{};        // 最近一次被接受的 HELLO
    bool helloValid{};
    speaker_status::HelloExt helloExt{}; // SPK3：HELLO 70 B 尾部扩展（断链后保留）
    bool helloExtValid{};
    spk_heartbeat_t heartbeat{}; // 本次在线会话最近一次心跳（含 power_flags）
    bool heartbeatValid{};
    uint32_t heartbeatMs{};
};
inline constinit State s_state{};

/** @brief 编码已协商的状态。 @param s: 基础状态。 @param type: 推送或应答。 @param[out] reply: 完整帧。 @retval true 编码成功。 */
inline bool encode(const proto::alarm::Status &s, uint8_t type, core::Reply &reply) noexcept
{
    const auto &sp = s_state;
    spk_status_t v{};
    v.base = {s.seq, s.state, s.level, s.fixQuality, s.batteryPct, s.flags, s.uptimeMs};
    if (sp.low) {
        v.base.flags |= 8U;
    }
    v.fence_id = UINT8_MAX;
    v.sound = UINT8_MAX;
    v.event_id = sp.event;
    if ((s.flags & proto::alarm::kFlagTestOverride) != 0U) {
        v.reason = kTestReason;
    } else if (sp.remote) {
        v.reason = UINT8_MAX;
    } else if (s.level != 0U && sp.audible && sp.slot != UINT8_MAX) {
        v.reason = 1U;
        v.fence_id = sp.slot;
        v.sound = sp.sound;
    }
    std::array<uint8_t, SPK_STATUS_LEN> data{};
    if (spk_encode_status(&v, data.data(), data.size()) == 0U) {
        return false;
    }
    reply.len = spk_frame(reply.buf.data(), reply.buf.size(), DEV_PROTO_ALARM_MSG_STATUS,
                          proto::sender::kDevice, type, data.data(), data.size());
    if (reply.len != 0U) {
        // 记录实际下发给喇叭的等级与音型，供 0x45 @60/@61 与网页显示。
        s_state.txLevel = v.base.level;
        s_state.txSound = v.sound;
    }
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
        s_state.acked = false;
        s_state.queried = false;
        s_state.queryPending = false;
        s_state.retries = 0U;
        s_state.removed = false;
        s_state.hello = req;
        s_state.helloValid = true;
        s_state.helloExtValid = speaker_status::decodeHelloExt(frame.payload, s_state.helloExt);
    }
    return core::DispatchResult::kReply;
}

/** @brief 处理喇叭对 SPK_PARAMS (0xB3) 的应答：SET 应答仅成功码 1 确认当前版本；
 * QUERY 应答（等待中且 ≥16 B）记为回读值，失败码或短载荷忽略并由重试补发。
 * @param frame: 收到的应答帧。 @retval core::DispatchResult::kNoReply 总是无后续回复。 */
inline core::DispatchResult paramsAck(const void *, const proto::FrameView &frame, uint32_t,
                                      core::Reply &) noexcept
{
    if (frame.sender == DEV_PROTO_SENDER_ALARM && core::s_speaker.active() &&
        frame.type == proto::msg_type::kSetRes && !frame.payload.empty() &&
        frame.payload[0] == 1U) {
        s_state.acked = true;
        s_state.ackedRevision = s_state.sentRevision;
        s_state.retries = 0U;
    } else if (frame.sender == DEV_PROTO_SENDER_ALARM && core::s_speaker.active() &&
               frame.type == proto::msg_type::kQueryRes && s_state.queryPending) {
        spk_params_t params{};
        if (spk_decode_params(frame.payload.data(), frame.payload.size(), &params)) {
            s_state.readback = params;
            s_state.readbackValid = true;
            s_state.queried = true;
            s_state.queryPending = false;
            s_state.retries = 0U;
        }
    }
    return core::DispatchResult::kNoReply;
}

inline constexpr std::array kRoutes{
    core::Route{SPK_HELLO, core::kRoleAlarm,
                [](void *self, const proto::FrameView &frame, uint32_t now,
                   core::Reply &reply) noexcept { return hello(self, frame, now, reply); }},
    core::Route{SPK_PARAMS, core::kRoleAlarm,
                [](void *self, const proto::FrameView &frame, uint32_t now,
                   core::Reply &reply) noexcept { return paramsAck(self, frame, now, reply); }}};

/** @brief 发送有序帧。 @param tx: 传输层。 @param id: 消息号。 @param type: 帧类型（0xB3 回读用 QUERY，其余 SET/PUSH）。 @param data: 负载。 @retval true 已入队。 */
inline bool send(core::Transport &tx, uint16_t id, uint8_t type,
                 std::span<const uint8_t> data) noexcept
{
    const auto peer = core::s_speaker.peer;
    if (!peer) {
        return false;
    }
    std::array<uint8_t, DEV_PROTO_HEADER_LEN + SPK_PARAMS_LEN + DEV_PROTO_CRC_LEN> buf{};
    const auto len = spk_frame(buf.data(), buf.size(), id, proto::sender::kDevice, type,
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
    const spk_control_t value{event,
                              event == speaker_ctrl::kEventRestart ? kRestartSeconds : uint16_t{0}};
    std::array<uint8_t, SPK_CONTROL_LEN> bytes{};
    if (spk_encode_control(&value, bytes.data(), bytes.size()) != 0U) {
        static_cast<void>(send(tx, SPK_CONTROL, proto::msg_type::kPush, bytes));
    }
}
} // namespace app::speaker
