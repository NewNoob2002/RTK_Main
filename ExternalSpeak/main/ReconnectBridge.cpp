// SPP 重连策略的 C/C++ 桥接实现，移植自 rtk_spp_peer。
// 仅由控制任务调用。

#include "ReconnectBridge.h"

#include <algorithm>
#include <cstdint>

#include "reconnect/Reconnect.hpp"

namespace {

static_assert(PEER_RC_STATE_IDLE == static_cast<uint8_t>(reconnect::State::kIdle));
static_assert(PEER_RC_STATE_DISCOVERING == static_cast<uint8_t>(reconnect::State::kDiscovering));
static_assert(PEER_RC_STATE_CONNECTING == static_cast<uint8_t>(reconnect::State::kConnecting));
static_assert(PEER_RC_STATE_CONNECTED == static_cast<uint8_t>(reconnect::State::kConnected));
static_assert(PEER_RC_STATE_BACKOFF == static_cast<uint8_t>(reconnect::State::kBackoff));
static_assert(PEER_RC_STATE_STOPPED == static_cast<uint8_t>(reconnect::State::kStopped));

constinit reconnect::Reconnector s_reconnector{};

/**
 * @brief 将 C++ 动作转换为 C 调用方使用的枚举与 SCN
 * @param act: 重连策略输出
 * @retval C 形式的动作
 */
peer_rc_action_t toCAction(const reconnect::Action &act) noexcept
{
    peer_rc_action_t out{};
    switch (act.type) {
    case reconnect::ActionType::kStartSdp:
        out.type = PEER_RC_ACT_START_SDP;
        out.scn = 0U;
        break;
    case reconnect::ActionType::kConnect:
        out.type = PEER_RC_ACT_CONNECT;
        out.scn = act.scn;
        break;
    case reconnect::ActionType::kNone:
    default:
        out.type = PEER_RC_ACT_NONE;
        out.scn = 0U;
        break;
    }
    return out;
}

/**
 * @brief 将策略状态转换为 C 枚举
 * @param state: 重连策略状态
 * @retval C 形式的状态
 */
peer_rc_state_t toCState(reconnect::State state) noexcept
{
    switch (state) {
    case reconnect::State::kIdle:
        return PEER_RC_STATE_IDLE;
    case reconnect::State::kDiscovering:
        return PEER_RC_STATE_DISCOVERING;
    case reconnect::State::kConnecting:
        return PEER_RC_STATE_CONNECTING;
    case reconnect::State::kConnected:
        return PEER_RC_STATE_CONNECTED;
    case reconnect::State::kBackoff:
        return PEER_RC_STATE_BACKOFF;
    case reconnect::State::kStopped:
        return PEER_RC_STATE_STOPPED;
    default:
        return PEER_RC_STATE_IDLE;
    }
}

} // namespace

extern "C" bool peer_rc_init(uint32_t seed)
{
    reconnect::Config cfg{};
    // 单次尝试 6 s 无结果按失败处理，给 LSTO（5 s）留出余量。
    cfg.attemptTimeoutMs = 6000U;
    return s_reconnector.configure(cfg, seed);
}

extern "C" void peer_rc_set_target(const uint8_t addr[PEER_RC_ADDR_LEN])
{
    if (addr == nullptr) {
        return;
    }
    reconnect::Addr target{};
    std::copy_n(addr, reconnect::kAddrLen, target.begin());
    s_reconnector.setTarget(target);
}

extern "C" void peer_rc_clear_target(void)
{
    s_reconnector.clearTarget();
}

extern "C" bool peer_rc_has_target(void)
{
    return s_reconnector.hasTarget();
}

extern "C" bool peer_rc_get_target(uint8_t outAddr[PEER_RC_ADDR_LEN])
{
    if ((outAddr == nullptr) || (!s_reconnector.hasTarget())) {
        return false;
    }
    const reconnect::Addr &target = s_reconnector.target();
    std::copy_n(target.begin(), reconnect::kAddrLen, outAddr);
    return true;
}

extern "C" bool peer_rc_start(uint32_t nowMs, peer_rc_action_t *out)
{
    reconnect::Action act{};
    const bool ok = s_reconnector.start(nowMs, act);
    if (out != nullptr) {
        *out = toCAction(act);
    }
    return ok;
}

extern "C" void peer_rc_stop(void)
{
    s_reconnector.stop();
}

extern "C" peer_rc_action_t peer_rc_poll(uint32_t nowMs)
{
    return toCAction(s_reconnector.poll(nowMs));
}

extern "C" peer_rc_action_t peer_rc_on_sdp_result(bool ok, uint8_t scn, uint32_t nowMs)
{
    return toCAction(s_reconnector.onSdpResult(ok, scn, nowMs));
}

extern "C" peer_rc_action_t peer_rc_on_open(uint32_t nowMs)
{
    return toCAction(s_reconnector.onOpen(nowMs));
}

extern "C" peer_rc_action_t peer_rc_on_connect_failed(uint32_t nowMs)
{
    return toCAction(s_reconnector.onConnectFailed(nowMs));
}

extern "C" peer_rc_action_t peer_rc_on_close(uint32_t nowMs)
{
    return toCAction(s_reconnector.onClose(nowMs));
}

extern "C" void peer_rc_get_status(uint32_t nowMs, peer_rc_status_t *out)
{
    if (out == nullptr) {
        return;
    }
    const reconnect::Stats &st = s_reconnector.stats();
    out->state = toCState(s_reconnector.state());
    out->next_attempt_in_ms = s_reconnector.nextAttemptIn(nowMs);
    out->attempts = st.attempts;
    out->sdp_queries = st.sdpQueries;
    out->failures = st.failures;
    out->connects = st.connects;
    out->disconnects = st.disconnects;
    out->last_delay_ms = st.lastDelayMs;
    out->has_target = s_reconnector.hasTarget();
    if (out->has_target) {
        const reconnect::Addr &target = s_reconnector.target();
        std::copy_n(target.begin(), reconnect::kAddrLen, out->target);
    } else {
        std::fill_n(out->target, PEER_RC_ADDR_LEN, 0U);
    }
}

extern "C" const char *peer_rc_state_name(peer_rc_state_t state)
{
    switch (state) {
    case PEER_RC_STATE_IDLE:
        return "idle";
    case PEER_RC_STATE_DISCOVERING:
        return "discovering";
    case PEER_RC_STATE_CONNECTING:
        return "connecting";
    case PEER_RC_STATE_CONNECTED:
        return "connected";
    case PEER_RC_STATE_BACKOFF:
        return "backoff";
    case PEER_RC_STATE_STOPPED:
        return "stopped";
    default:
        return "unknown";
    }
}
