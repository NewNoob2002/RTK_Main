// 服务器旧版 warning 下行到指示报警的纯决策（N3b）：只依据快照接收时刻判断新消息，不访问平台。
// 线程安全：否，仅 net 任务调用；非 ISR、不阻塞、不分配。
#pragma once

#include <cstdint>

#include "modules/net/MqttProto.hpp"

namespace app::net {

/** 服务器报警的指示动作。 */
enum class ServerWarningAction : uint8_t {
    kNone,  ///< 保持现状
    kStart, ///< 播放（或刷新）服务器报警，重置 10 min 安全超时
    kStop,  ///< 停止服务器报警
};

/** 服务器报警跟踪状态：记住上一条已处理消息的接收时刻及是否在播放。 */
struct ServerWarningState {
    uint32_t lastReceivedMs = 0U;
    bool seen = false;   ///< 已处理过至少一条消息
    bool active = false; ///< 已请求播放，等待停止、禁用或 MQTT 安全超时
};

/**
 * @brief 根据最新 warning 快照与 MQTT 可用性决定指示动作
 * @param[in,out] state: 跟踪状态
 * @param warning: MqttClient 的 warning 快照
 * @param allowed: MQTT 处于启用态（未关闭、未手动停止、未低电锁定、未关机；蓝牙与 Wi-Fi 模式一致）
 * @retval kStart 新的 "1"
 * @retval kStop 收到 "2"、安全超时或禁用，且此前在播放
 * @retval kNone 无新消息或无需改变
 * @note 纯函数式更新；"1" 重复到达时再次返回 kStart 以刷新超时。
 */
[[nodiscard]] constexpr auto stepServerWarning(ServerWarningState &state,
                                               const mqtt::Warning &warning, bool allowed) noexcept
    -> ServerWarningAction
{
    const bool fresh =
        warning.present && (!state.seen || warning.receivedMs != state.lastReceivedMs);
    if (fresh) {
        state.seen = true;
        state.lastReceivedMs = warning.receivedMs;
    }
    // MQTT 安全超时只把值改成 2，保留接收时间。外置喇叭也必须收到停止。
    if (!allowed || (warning.present && warning.value == 2U)) {
        if (state.active) {
            state.active = false;
            return ServerWarningAction::kStop;
        }
        return ServerWarningAction::kNone;
    }
    if (!fresh) {
        return ServerWarningAction::kNone;
    }
    if (warning.value == 1U) {
        state.active = true;
        return ServerWarningAction::kStart;
    }
    return ServerWarningAction::kNone;
}

} // namespace app::net
