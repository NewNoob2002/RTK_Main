// kLink 独占的业务告警状态机，不调用 IDF，不分配堆。
#pragma once
#include "board/PowerLogic.hpp"
#include "def/NetLostConfig.hpp"
#include "def/OledAlarm.hpp"

namespace app::indicator {

struct AlarmInputs {
    bool normalBoot{};
    bool recoveryMode{};
    bool shutdown{};
    bool netAvailable{};
    bool netEnabled{};
    bool pdpUp{};
    bool ntripEnabled{};
    bool ntripUp{}; // 流接收或拉取源表。
    bool mqttEnabled{};
    bool mqttUp{};
    bool usbKnown{};
    bool usbPresent{};
    uint8_t batteryPct = board::kBatteryPctUnknown;
    bool hasEnabledFence{};
    bool fixValid{};
    oled::AlarmSnapshot fence{};
};

struct AlarmUpdate {
    oled::AlarmSnapshot display{};
    unsigned business{};
    bool wake{};
};

class AlarmCoordinator {
public:
    /**
     * @brief 合并业务告警，仅在新批次或测试请求时更新序号。
     * @param in: 当前业务采样及围栏赢家。
     * @param cfg: 长断网参数。
     * @param test: 最新控制台测试请求，空位表示撤销。
     * @param nowMs: 单调毫秒。
     * @retval OLED 输出、实际播放位与唤醒标记。
     * @note 单写者，测试覆盖不改变真实指示器。
     */
    [[nodiscard]] AlarmUpdate update(const AlarmInputs &in, const store::NetLostConfig &cfg,
                                     const oled::AlarmSnapshot &test, uint32_t nowMs) noexcept
    {
        using enum oled::AlarmKind;
        const bool active = in.normalBoot && !in.recoveryMode && !in.shutdown;
        auto next = active ? in.fence : oled::kNoAlarm;
        constexpr uint32_t kMsPerSecond = 1000U;
        constexpr uint32_t kPrecisionDelayMs = 5000U;
        if (network_.elapsed(active && cfg.enable && in.netAvailable && in.netEnabled &&
                                 disconnected(in, cfg.monitorMask),
                             nowMs, cfg.thresholdS * kMsPerSecond)) {
            next.pending |= alarmBit(kNetwork);
        }
        const bool battery =
            active && in.usbKnown && !in.usbPresent && in.batteryPct != board::kBatteryPctUnknown;
        const bool low = (previous_.pending & alarmBit(kLowBattery)) != 0U;
        if (battery && in.batteryPct < board::kLowBatteryPct + (low ? 2U : 0U)) {
            next.pending |= alarmBit(kLowBattery);
        }
        seenFix_ = active && (seenFix_ || in.fixValid);
        if (precision_.elapsed(seenFix_ && in.hasEnabledFence && !in.fixValid, nowMs,
                               kPrecisionDelayMs)) {
            next.pending |= alarmBit(kPrecisionLost);
        }

        const bool rise = (next.pending & ~previous_.pending) != 0U ||
                          ((next.pending & alarmBit(kFenceEnter)) &&
                           next.fenceEnterName != previous_.fenceEnterName) ||
                          ((next.pending & alarmBit(kFenceExit)) &&
                           next.fenceExitName != previous_.fenceExitName);
        const bool request = test.sequence != testSequence_;
        testSequence_ = test.sequence;
        const bool wasTesting = testing_;
        testing_ = !in.shutdown && !rise && (request ? test.pending != 0U : testing_);
        const bool batch = rise || (request && testing_);
        if (batch) {
            ++sequence_;
        }
        const bool wake =
            batch || wasTesting != testing_ || (!testing_ && next.pending != previous_.pending);
        previous_ = next;
        auto display = testing_ ? test : next;
        display.sequence = sequence_;
        return {display, next.pending, wake};
    }

private:
    /** @brief 判断被选且启用的链路是否掉线。 @param in: 本拍采样。 @param mask: 监控位。 @retval true 至少一路掉线。 @note 纯函数。 */
    [[nodiscard]] static bool disconnected(const AlarmInputs &in, uint8_t mask) noexcept
    {
        return ((mask & 1U) && !in.pdpUp) || ((mask & 2U) && in.ntripEnabled && !in.ntripUp) ||
               ((mask & 4U) && in.mqttEnabled && !in.mqttUp);
    }
    struct Timer {
        uint32_t start{};
        bool running{};
        bool fired{};
        /** @brief 判定连续失效时长。 @param down: 当前失效。 @param now: 单调毫秒。 @param limit: 阈值毫秒。 @retval true 已到期。 @note 锁存到恢复，容忍时钟回绕。 */
        bool elapsed(bool down, uint32_t now, uint32_t limit) noexcept
        {
            if (!running || !down) {
                start = now;
                fired = false;
            }
            running = down;
            fired = down && (fired || now - start >= limit);
            return fired;
        }
    };
    Timer network_{};
    Timer precision_{};
    oled::AlarmSnapshot previous_{};
    uint32_t sequence_{};
    uint32_t testSequence_{};
    bool testing_{};
    bool seenFix_{};
};
} // namespace app::indicator
