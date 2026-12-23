// 系统模块跨模块共享类型与命令动词定义（拆自原 AppData.hpp 与 app_ids.hpp）。
// 只含类型与枚举定义，无运行期状态；由系统模块与 status/system 命令共用，线程/ISR 安全。
#pragma once

#include <array>
#include <cstdint>

#include "AppConfig.hpp"
#include "board/PowerLogic.hpp"
#include "NvsStore.h"
#include "rtos/ExecTrace.hpp"

namespace app {

/** kExec 追踪事件码：事件由 rtos 执行器发出，码值定义在 rtos/ExecTrace.hpp（组件依赖方向）。 */
using ExecTrace = rtos::ExecTrace;

// 码值是对外可观测契约：两边不一致会让控制台文本表解释错位，故编译期锁定。
static_assert(static_cast<uint8_t>(ExecTrace::kRoundOverrun) == 0U,
              "kExec 码值与 rtos/ExecTrace.hpp 不一致");
static_assert(static_cast<uint8_t>(ExecTrace::kCallDrop) == 1U,
              "kExec 码值与 rtos/ExecTrace.hpp 不一致");

/** kSys 网页配置模块实时追踪事件码（ADR-0009 §2.1：kLink 轮询与 httpd 回调禁格式化日志）。 */
enum class WebTrace : uint8_t {
    kWsConnect = 0,    // a=fd, b=gen
    kWsDisconnect = 1, // a=fd, b=gen
    kWsReject = 2,     // a=reason(1=unreg,2=frag,3=binary,4=too_long,5=ctrl_full), b=fd_or_len
    kWsBusy = 3,       // a=fd, b=reqId
    kWsTxErr = 4,      // a=fd, b=esp_err
    kWsCloseErr = 5,   // a=fd, b=esp_err
    kWsQueueErr = 6,   // a=esp_err, b=pending
    kIdleTrigger = 7,  // a=idle_s, b=act_seq
    kIdleAbort = 8,    // a=sta_count, b=act_seq
    kRebootCommit = 9, // a=kind, b=reason
    kDnsErr = 10,      // a=op(1=rx,2=tx), b=errno
    kOtaWrite = 11,    // a=bytes
};

/** kSys 电源按键与关机状态机实时追踪事件码（与 WebTrace 共享 kSys，码段从 32 起）。 */
enum class PowerTrace : uint8_t {
    kKeyShort = 32,          // a=short_count, b=held_ms
    kKeyLong = 33,           // a=long_count, b=boot_mode
    kShutdownStage = 34,     // a=stage, b=reason
    kShutdownAbort = 35,     // a=reason, b=elapsed_ms
    kBtScanSubmitError = 36, // a=esp_err_t
};
static_assert(static_cast<uint8_t>(PowerTrace::kKeyShort) >
                  static_cast<uint8_t>(WebTrace::kOtaWrite),
              "PowerTrace codes must not overlap WebTrace");

/** 系统模块命令动词。 */
enum class SystemVerb : uint8_t { kPublish };

/**
 * @brief 读取命令动词的数值编号
 * @param value: 待转换或写入的值
 * @retval 与枚举底层值相同的 uint8_t 动词
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t verb(SystemVerb value) noexcept
{
    return static_cast<uint8_t>(value);
}

/** 系统状态快照（蓝牙就绪、链路运行、SN/设备名、堆用量）。 */
struct SystemStatus {
    bool btReady = false;
    bool linkRunning = false;
    std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
    std::array<char, kDeviceNameBuf> deviceName{};
    uint32_t freeHeap = 0;
    uint32_t minFreeHeap = 0;
};
/** 系统工作模式；本轮只有 kNormal。 */
enum class Mode : uint8_t { kNormal };
/** 工作模式快照（含生效时刻）。 */
struct SystemMode {
    Mode mode = Mode::kNormal;
    uint32_t sinceMs = 0;
};

/** 电源按键与关机管理状态快照（kLink 更新，console、蓝牙与 OLED 只读）。 */
struct PowerSnapshot {
    // 供电标志共用一字节，给估算诊断留出空间并保持 OLED 快照大小。
    bool active : 1 = false;
    bool keyPressed : 1 = false;
    bool u3On : 1 = false;
    bool usbKnown : 1 = false;
    bool usbPresent : 1 = false;
    bool charging : 1 = false;
    bool chargeFull : 1 = false;
    bool batteryLow : 1 = false; // 已确认低电（LowBatteryMonitor），报警、喇叭与关机同源
    board::UsbSource usbSource = board::UsbSource::kNone;
    bool batteryAdcReady = false;
    bool chargerPresent = false;
    bool chargerOk = false;
    uint8_t chargerReg08 = 0U;
    uint8_t batteryPct = board::kBatteryPctUnknown;
    uint8_t batteryRawPct = board::kBatteryPctUnknown;
    board::ChargeDetectKind chargeDetectKind = board::ChargeDetectKind::kUsbAdcOnly;
    uint16_t chargeJumpMv = 0U;
    uint32_t batteryMv = 0U;
    board::BootMode bootMode = board::BootMode::kNormal;
    board::PowerOnReason powerOn = board::PowerOnReason::kUnknown;
    board::ShutdownStage shutdownStage = board::ShutdownStage::kIdle;
    board::ShutdownReason lastShutdown = board::ShutdownReason::kNone;
    uint8_t shutdownDoneMask = 0U;
    uint8_t shutdownDegradedMask = 0U;
    uint8_t shutdownDoneCount = 0U;
    uint8_t shutdownTotalCount = 0U;
    uint32_t shortPresses = 0U;
    uint32_t longPresses = 0U;
    const char *lastShutdownFault = nullptr; // 关机参与者静态名称，或断电失败。
    uint32_t batterySimSession = 0U; // power simbat 会话号（OL7：OLED 电量格据此立即重新定格）
};

} // namespace app
