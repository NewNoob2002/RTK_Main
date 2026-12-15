// 围栏判定与报警快照（FenceModule 单写，IndicatorModule / BtLinkModule 只读）。
// 纯值类型，全零初值保 AppContext 落 .bss；不分配堆，线程安全由 DataCenter 槽的锁保证。
#pragma once

#include <array>
#include <cstdint>

namespace app {

/** 围栏单写快照：统一向本地指示器、OLED 与外置喇叭提供同一份判定事实。 */
struct FenceAlarmSnapshot {
    static constexpr size_t kNameBytes = 16U;

    uint8_t slot{};
    uint8_t warnType{};      // 1=enter, 2=exit
    uint8_t activeOutputs{}; // bit0=LED, bit1=motor, bit2=beep
    uint8_t sound{};         // 报警档案音型 0..3
    bool hasAlarm{};
    bool audible{}; // activeOutputs 含蜂鸣位；仅光/禁声时为 false
    bool fixValid{};
    bool hasEnabledFence{};
    std::array<char, kNameBytes> name{};
};

} // namespace app
