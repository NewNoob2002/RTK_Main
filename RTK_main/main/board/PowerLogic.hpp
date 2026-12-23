// P2 电源按键消抖、启动分支与关机序列纯状态机（B2，无 IDF/FreeRTOS 依赖）。
// 纯值类型与确定性状态机；无共享可变全局，状态由调用方独占，线程/ISR 安全。
// 堆档位：禁止区；本文件不分配堆。
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "fw/Status.hpp"

namespace app::board {

/** 本次启动运行档：正常模式或插 USB 时的充电待机模式。 */
enum class BootMode : uint8_t {
    kNormal = 0,
    kChargeStandby,
};

/** 本次启动的开机原因，供 power status 与 HIL 诊断。 */
enum class PowerOnReason : uint8_t {
    kUnknown = 0,
    kKey,
    kCharge,
    kLatch,
};

/** P2 启动期读取 GPIO25 与 USB 后的电源保持分支结论。 */
enum class PowerOnAction : uint8_t {
    kHoldConfirm = 0, // GPIO25 已高：照 B1 流程确认保持，power_on=key
    kChargeStandby,   // GPIO25 低且 USB 在位：充电待机，不模拟按键，power_on=charge
    kHoldRecoverWarn, // GPIO25 低且无 USB：异常（按压过短），打 W 后照 B1 模拟按键
};

/** 按键状态机事件输出。 */
enum class KeyEvent : uint8_t {
    kNone = 0,
    kShort,
    kLongHold,
};

/** 关机请求来源（含低电关机，kPhone / kWeb 预留）。 */
enum class ShutdownReason : uint8_t {
    kNone = 0,
    kKey,
    kConsole,
    kLowBattery,
    kPhone,
    kWeb,
};

/** 关机序列阶段（严格按 kAnnounce -> kSave -> kQuiesce -> kCutPower 推进）。 */
enum class ShutdownStage : uint8_t {
    kIdle = 0,
    kAnnounce,
    kSave,
    kQuiesce,
    kCutPower,
};

/** 关机序列已完成里程碑位掩码（供 OLED 关机进度页只读消费）。 */
enum class ShutdownDoneBit : uint8_t {
    kAnnounced = 1U << 0U,       ///< 已进入关机流程（kAnnounce）
    kSaveFences = 1U << 1U,      ///< kLink / kIo 队尾保存栅栏已到达
    kSaveFlushed = 1U << 2U,     ///< NVS 延迟写与在途设置已落盘（进入 kQuiesce）
    kRadioQuiesced = 1U << 3U,   ///< SPP 已断开且扫描关闭请求已提交，或 SoftAP 已停用
    kPeripheralsSafe = 1U << 4U, ///< 外设输出已置安全电平
    kCutPower = 1U << 5U,        ///< 已进入断电动作阶段（kCutPower）
    kUsbOffReady = 1U << 6U,     ///< USB 路径 U3 已关断，等待最后一帧刷出后重启
    kBatteryOffReady = 1U << 7U, ///< 电池路径可准备终帧，断电动作由 OLED 握手放行
};

/**
 * @brief 取得关机完成里程碑位对应的 uint8_t 掩码
 * @param bit: 关机里程碑位枚举
 * @retval 对应位掩码
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t shutdownDoneBit(ShutdownDoneBit bit) noexcept
{
    return static_cast<uint8_t>(bit);
}

/** 关机序列降级结果位掩码（超时/失败后仍按基线策略强制下电或 USB 重启兜底，供 OLED 独立展示降级文案）。 */
enum class ShutdownDegradedBit : uint8_t {
    kSaveTimeout = 1U << 0U,       ///< kSave 超时（3 s）仍有未落盘项或未到达栅栏
    kPeripheralsFailed = 1U << 1U, ///< 外设安全电平配置返回错误
    kRadioTimeout = 1U << 2U,      ///< 蓝牙或 Wi-Fi SoftAP 静默断开超时
};

/**
 * @brief 取得关机降级结果位对应的 uint8_t 掩码
 * @param bit: 关机降级结果位枚举
 * @retval 对应位掩码
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t shutdownDegradedBit(ShutdownDegradedBit bit) noexcept
{
    return static_cast<uint8_t>(bit);
}

inline constexpr uint32_t kKeyPollPeriodMs = 10U;        // ms，按键轮询周期
inline constexpr uint32_t kKeyDebounceMs = 30U;          // ms，按键消抖时间
inline constexpr uint32_t kKeyShortMaxMs = 600U;         // ms，短按上限（与长按进度浮层起点对齐）
inline constexpr uint32_t kKeyHoldOverlayStartMs = 600U; // ms，正常模式长按进度浮层起显时刻
inline constexpr uint32_t kDefaultLongPressMs = 2500U;   // ms，默认长按关机/开机阈值
inline constexpr uint32_t kForcePowerOffHoldMs =
    8000U; // ms，OLED 卡死或未消费长按时持续按住的强制关机兜底阈值
// spiffs 上 NVS 大 blob 多页写耗时可能超过 1 s，落盘等待上限设为 3 s；30 s 断电兜底保持不变（PW1 §B）。
inline constexpr uint32_t kShutdownSaveTimeoutMs = 3000U; // ms，kSave 落盘等待上限
inline constexpr uint32_t kShutdownCutInitHighMs = 2000U; // ms，无 USB 时首段 GPIO4 高电平
inline constexpr uint32_t kShutdownCutToggleMs = 3100U;   // ms，无 USB 时高/低交替周期
inline constexpr uint32_t kShutdownCutTimeoutMs = 30000U; // ms，断电超时回退上限
inline constexpr uint32_t kMinStageVisibleMs = 250U;      // ms，短阶段留出肉眼识别时间
inline constexpr uint32_t kShutdownDisplayGraceMs = 100U; // ms，容纳在途帧和一次完整刷屏
inline constexpr uint32_t kShutdownFinalVisibleMs = 300U; // ms，终帧确认后留给用户阅读

// SGM41513 寄存器与位定义（BQ25601 兼容映射，待实板 `power charger` dump 核对）。
inline constexpr uint8_t kSgmReg00 = 0x00U;
inline constexpr uint8_t kSgmReg02 = 0x02U;  // [5:0] ICHG 充电电流
inline constexpr uint8_t kSgmReg03 = 0x03U;  // [7:4] IPRECHG，[3:0] ITERM
inline constexpr uint8_t kSgmReg08 = 0x08U;  // [7:5] VBUS_STAT，[4:3] CHRG_STAT，[2] PG_STAT
inline constexpr uint8_t kSgmReg0A = 0x0AU;  // [7] VBUS_GD
inline constexpr uint8_t kSgmRegCount = 12U; // REG00..REG0B 共 12 个寄存器

inline constexpr uint8_t kSgmReg08VbusShift = 5U;
inline constexpr uint8_t kSgmReg08VbusMask = 0x07U;
inline constexpr uint8_t kSgmReg08ChrgShift = 3U;
inline constexpr uint8_t kSgmReg08ChrgMask = 0x03U;
inline constexpr uint8_t kSgmReg08PgBit = 1U << 2U;
inline constexpr uint8_t kSgmReg0AVbusGdBit = 1U << 7U;

/** USB 在位检测来源（GPIO27 → I2C REG08 → GPIO2 STAT）。 */
enum class UsbSource : uint8_t {
    kNone = 0,
    kI2c,
    kStat,
    kGpio,
};

/** SGM41513 REG08 解码后的输入电源与充电状态。 */
struct ChargerInputStatus {
    bool ok = false;
    bool powerGood = false;
    uint8_t vbusStat = 0U;
    uint8_t chrgStat = 0U;
    uint8_t rawReg08 = 0U;
};

/** USB 在位判定结果。 */
struct UsbDetection {
    bool present = false;
    UsbSource source = UsbSource::kNone;
};

/**
 * @brief 取得 USB 检测来源的可读短名
 * @param source: 检测来源枚举
 * @retval 静态短名（gpio / i2c / stat / none）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *usbSourceName(UsbSource source) noexcept;

/**
 * @brief 解码 SGM41513 REG08（BQ25601 兼容位映射）
 * @param rawReg08: REG08 原始字节
 * @retval ok=true 且填好 powerGood / vbusStat / chrgStat / rawReg08 的结构
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] ChargerInputStatus decodeSgmReg08(uint8_t rawReg08) noexcept;

/**
 * @brief 更新 REG08 缓存，软件锁争用时沿用前次读数
 * @param[in,out] last: 前次样本，实际通信失败后置为无效
 * @param status: 本次事务状态
 * @param raw: 成功时的 REG08 字节
 * @note 由样本所有者调用，非阻塞。
 */
void updateChargerSample(ChargerInputStatus &last, fw::Status status, uint8_t raw) noexcept;

/**
 * @brief 依 GPIO27、SGM41513 REG08、GPIO2 STAT 的顺序判定 USB 在位
 * @param gpioPresent: GPIO27 的在位读数；未配置或配置失败时为 nullopt
 * @param i2cStatus: 在线充电芯片的 REG08 样本
 * @param statActive: STAT 低有效；未配置或配置失败时为 nullopt
 * @retval 在位标志及其来源
 * @note 纯函数，线程/ISR 安全。STAT 高无法区分无 USB 与充满。
 */
[[nodiscard]] UsbDetection decideUsbPresent(std::optional<bool> gpioPresent,
                                            const ChargerInputStatus &i2cStatus,
                                            std::optional<bool> statActive) noexcept;

inline constexpr uint8_t kBatteryPctUnknown = 0xFFU;
inline constexpr uint32_t kBatteryUnplugHoldMs = 60000U; // ms，拔 USB 后等待极化回落
// ms，STAT/纯 ADC 来源在上面 60 s 之后再取 30 s 平均电压对齐：单次 ADC 均值只覆盖约 0.2 s，4G 负载下相邻
// 读数可差 50 mV（48%~55%，HIL 2026-12-22 1825L0001）。
inline constexpr uint32_t kBatteryUnplugRealignMs = kBatteryUnplugHoldMs + 30000U;
inline constexpr uint8_t kLowBatteryPct = 10U;            // %，电池低电关机判定阈值
inline constexpr uint8_t kLowBatteryClearPct = 12U;       // %，低电解除阈值
inline constexpr uint32_t kLowBatteryDebounceMs = 30000U; // ms，低电进入与解除的持续时间
inline constexpr uint32_t kLowBatteryHoldMs = 120000U;    // ms，电池 <10% 连续 2 分钟触发低电关机
// TODO(PW1-HIL): 电压低于硬件保护阈值时可立即触发低电关机（不等待 120 s）。
// 来源：docs/tasks/PW1-shutdown-participants.md §B；需先在 CM680/F9P 实板测得保护截止电压与带载压降，实测前保持禁用。

/**
 * @brief 按旧 P2 电芯电压表作分段线性插值
 * @param mv: 校准及还原分压后的电池电压（mV）
 * @retval 0..100 的整数百分比，向下取整
 * @note 纯函数，可跨任务或从 ISR 调用。
 */
[[nodiscard]] uint8_t batteryPercent(uint32_t mv) noexcept;

/** 充电状态来源，启动时按实际探测与板级配置选定。 */
enum class ChargeDetectKind : uint8_t {
    kUsbAdcOnly = 0,
    kStatPin,
    kI2cCharger,
};

/** 单次估算输入，rawPct 始终为带载 ADC 换算值或未知。 */
struct BatteryEstimateInput {
    uint32_t mv = 0U;
    uint8_t rawPct = kBatteryPctUnknown;
    bool usbPresent = false;
    bool statActive = false;
    std::optional<uint8_t> chrgStat{}; // 仅成功刷新 REG08 的一轮提供新值
};

/** 发布给显示和控制台的估算结果，PW1 单独使用原始百分比。 */
struct BatteryEstimate {
    uint16_t jumpMv = 0U;
    uint8_t pct = kBatteryPctUnknown;
    bool charging = false;
    bool chargeFull = false;
};

/** 低电判断的单次结论。 */
struct LowBatteryStatus {
    bool low = false;         // 已确认低电，供报警、喇叭与显示直降使用
    bool shutdownDue = false; // 低电已持续到关机时长
};

/**
 * 低电判断状态机：<10% 持续 30 s 进入，≥12% 持续 30 s 解除，进入条件起算满 holdMs 关机。
 * 报警、喇叭、显示与关机都用它判定，避免各自的阈值和输入不同造成“只报警不关机”。
 */
class LowBatteryMonitor final {
public:
    /**
     * @brief 推进低电判断
     * @param nowMs: 当前单调时间（ms）
     * @param onBattery: 已可靠确认 USB 不在位
     * @param pct: 实测电量百分比，未知时用 kBatteryPctUnknown
     * @param holdMs: 关机所需时长（ms），小于进入去抖时长时进入也按它计
     * @retval 当前低电与关机结论；插电或电量未知时清除全部状态
     * @note 由调用方串行调用，不阻塞，支持 uint32_t 时钟回绕。
     */
    [[nodiscard]] LowBatteryStatus update(uint32_t nowMs, bool onBattery, uint8_t pct,
                                          uint32_t holdMs = kLowBatteryHoldMs) noexcept;

private:
    std::optional<uint32_t> sinceMs_{};   // 首次低于进入阈值
    std::optional<uint32_t> recoverMs_{}; // 低电中首次达到解除阈值
    bool low_ = false;
};

/** 软件复位前后延续的估算状态；只描述已知电量，USB 供电状态变化时不得沿用。 */
struct BatteryResume {
    uint16_t preMv = 0U;     // mV，插电前基线；0 表示无基线
    uint16_t jumpMv = 0U;    // mV，已捕获或默认的充电跃升，最大 kBatteryResumeMaxJumpMv
    uint8_t pct = 0U;        // 0..100，显示电量
    bool usbPresent = false; // 记录时 USB 在位
    bool bootBias = false;   // 跃升来自冷启动默认值（无插电前基线）
};

inline constexpr uint16_t kBatteryResumeMaxJumpMv =
    0x7FFFU; // mV，编码字段上限（远大于 500 mV 钳位）

/**
 * @brief 把延续状态编码为两个 RTC 字：word0=preMv|jumpMv|bootBias，word1=magic|usb|pct|CRC-8
 * @param state: pct 须在 0..100、jumpMv 不超过 kBatteryResumeMaxJumpMv
 * @param[out] words: 编码结果
 * @retval true 已编码
 * @retval false 输入越界，words 未修改
 * @note 纯函数，线程和 ISR 安全。
 */
[[nodiscard]] bool encodeBatteryResume(const BatteryResume &state,
                                       std::array<uint32_t, 2U> &words) noexcept;

/**
 * @brief 校验 magic 与 CRC-8 后解码延续状态
 * @param words: RTC 保留区读出的两个字（上电后内容未定义）
 * @retval 解码结果；magic、CRC 或字段越界时为空
 * @note 纯函数，线程和 ISR 安全。
 */
[[nodiscard]] std::optional<BatteryResume>
decodeBatteryResume(const std::array<uint32_t, 2U> &words) noexcept;

/** 电量估算值类型，由 kLink 独占。 */
class BatteryEstimator final {
public:
    /** 供静态组合根全零落 .bss 的构造标记；使用前须经默认构造或赋值重置。 */
    struct ZeroInit {};

    constexpr BatteryEstimator() noexcept = default;
    /** @brief 全零静态占位构造（仅用于 AppContext 落 .bss，init() 中按默认构造重置）。 */
    explicit constexpr BatteryEstimator(ZeroInit) noexcept : estimate_{.pct = 0U} {}
    /**
     * @brief 更新充电状态及经过跃升补偿、限速的显示电量
     * @param kind: 固定于本次启动的充电检测能力
     * @param nowMs: 单调毫秒时钟，允许 uint32_t 回绕
     * @param in: 本轮 USB、充电状态与电池采样
     * @retval 本轮估算结果，ADC 无效时可报告电量未知
     * @note 由调用方串行驱动，无堆分配，不阻塞；切换检测能力前应重置对象。
     */
    [[nodiscard]] BatteryEstimate update(ChargeDetectKind kind, uint32_t nowMs,
                                         const BatteryEstimateInput &in) noexcept;

    /**
     * @brief 导出可跨软件复位延续的状态
     * @retval 当前状态；电量未知，或拔电后尚未按实测值对齐时为空
     * @note 后一种情况保留插电时的旧记录，复位后因 USB 状态不一致被拒绝，从而直接用实测值起步。由持有者串行调用，不阻塞。
     */
    [[nodiscard]] std::optional<BatteryResume> resumeState() const noexcept;

    /**
     * @brief 软件复位后用上次的显示电量与跃升基线接续，避免插电重启时按默认偏置重算
     * @param state: decodeBatteryResume 的结果，usbPresent 须与本次启动一致
     * @param nowMs: 单调毫秒时钟
     * @note 仅在首次 update 之前调用；跳过插拔沿与冷启动默认偏置，不阻塞。
     */
    void resume(const BatteryResume &state, uint32_t nowMs) noexcept;

private:
    void updateChargeState(ChargeDetectKind kind, uint32_t nowMs,
                           const BatteryEstimateInput &in) noexcept;
    [[nodiscard]] uint32_t compensatedMv(uint32_t nowMs, uint32_t mv) noexcept;
    void updateStatPin(uint32_t nowMs, const BatteryEstimateInput &in) noexcept;
    void onUsbEdge(ChargeDetectKind kind, uint32_t nowMs, const BatteryEstimateInput &in) noexcept;
    void stepUsb(ChargeDetectKind kind, uint32_t nowMs, const BatteryEstimateInput &in) noexcept;
    [[nodiscard]] bool stepUnplugHold(uint32_t nowMs, const BatteryEstimateInput &in,
                                      bool low) noexcept;
    void stepBattery(uint32_t nowMs, const BatteryEstimateInput &in, bool low) noexcept;
    void stepDischarge(uint32_t nowMs, uint8_t rawTarget, bool allowRebound) noexcept;
    [[nodiscard]] uint8_t smoothTarget(uint32_t nowMs, uint8_t rawTarget) noexcept;
    void seedSmooth(uint32_t nowMs, uint8_t pct) noexcept;

    uint32_t edgeMs_ = 0U;
    uint32_t stepMs_ = 0U;
    uint32_t preMv_ = 0U;
    uint32_t bootBiasMs_ = 0U;                 // 冷启动默认偏置开始时刻
    uint32_t bootBiasStartMv_ = 0U;            // mV，计时起点的默认偏置
    uint32_t bootBiasNowMv_ = 0U;              // mV，最近一次按时间衰减后的默认偏置，供接续记录
    uint32_t smoothMs_ = 0U;                   // 最近一次更新放电平滑值的时刻
    std::optional<uint32_t> smoothQ16_{};      // %，Q16 放电平滑值；空表示下一样本重新起步
    uint32_t alignSumMv_ = 0U;                 // mV，拔电对齐窗口的电压累计
    uint32_t alignCount_ = 0U;                 // 上述累计的样本数
    uint32_t statLowMs_ = 0U;                  // 最近一次确认 STAT 稳定为低的时刻
    std::optional<uint32_t> statLowSinceMs_{}; // STAT 本次连续为低的起点
    std::optional<uint32_t> readySinceMs_{};   // STAT 本次连续为高的起点
    std::optional<uint32_t> reboundSinceMs_{}; // 放电回温/卸载慢回弹计时
    LowBatteryMonitor lowMonitor_{};           // 与 PowerModule 的低电判断同规则、同输入
    BatteryEstimate estimate_{};
    bool usbPrev_ = false;
    bool unplugHold_ = false;
    bool captureJump_ = false;
    bool lowPrev_ = false;       // 上一有效样本处于低电，用于解除时重新对齐
    bool statSeen_ = false;      // 本次插电期间 STAT 曾稳定为低，证明该脚有效且充过电
    bool unplugRealign_ = false; // 拔电保持结束时按实测值双向对齐
    bool bootBias_ = false;      // 当前跃升为无基线的默认估计，按时间衰减
};

// ---- OL7 电量格数（5 格，滞回抑制电压抖动） ----
inline constexpr uint8_t kBatteryBarsMax = 5U;      // 格，满格数；0 表示尚无有效样本
inline constexpr uint8_t kBatteryBarStepPct = 20U;  // %，每格宽度，格边界 20/40/60/80
inline constexpr uint8_t kBatteryBarFullPct = 100U; // %，满电判定（与 OLED 既有 full 判定一致）
// 锂电 3.6~3.9 V 平台区电压-电量曲线平坦，电压表估算百分比误差约 ±10~15 个百分点；
// 负载瞬态压降/回弹可达数十 mV。滞回幅度取 3/5 个百分点并配合持续时间，避免格数随负载来回跳。
inline constexpr uint8_t kBatteryBarDownMarginPct = 3U;   // %，低于当前格下界多少才开始计降格
inline constexpr uint8_t kBatteryBarUpMarginPct = 5U;     // %，高于当前格上界多少才开始计升格
inline constexpr uint32_t kBatteryBarDownHoldMs = 30000U; // ms，降格需持续时间
inline constexpr uint32_t kBatteryBarUpHoldMs =
    60000U; // ms，升格需持续时间（电压回弹更慢，需更久）
// 充电时 ADC 读数含充电电压抬升（约 +100~200 mV，折合数十个百分点），拔出 USB 后需等其回落再采样。
inline constexpr uint32_t kBatteryBarChargeStepMs = 500U; // ms，充电填充动画每步时长（<= 2 fps）
inline constexpr uint32_t kBatteryBarBlinkHalfMs = 500U;  // ms，低电闪烁半周期（1 Hz）

/** BatteryBars 的单次输入采样。 */
struct BatteryBarsInput {
    uint8_t pct = kBatteryPctUnknown; // 0..100，未知为 kBatteryPctUnknown
    bool usbPresent = false;          // USB 输入在位
    bool charging = false;            // 有效充电态（充电芯片报告或无芯片时 USB 在位且未满）
    bool chargeFull = false;          // USB 在位时由实际充电状态决定满电
    uint32_t simSession = 0U;         // power simbat 会话号；变化即立即重新定格
};

/** BatteryBars 的显示结论。 */
struct BatteryBarsView {
    uint8_t bars = 0U;     // 0..5；0 表示无有效样本（应画未知图标）
    bool blinking = false; // 低电闪烁生效
    bool blinkOff = false; // 闪烁处于熄灭相位：最后一格应隐藏
};

/**
 * 电量格数状态机：把 0..100 的电量百分比转为 1..5 格并以滞回/保持抑制抖动。
 * 纯值类型，无堆分配；由调用方串行驱动（OLED 任务），时钟支持 uint32_t 回绕。
 */
class BatteryBars final {
public:
    constexpr BatteryBars() noexcept = default;

    /** @brief 清除全部状态，下一有效样本直接定格。 @note 纯内存操作。 */
    void reset() noexcept;

    /**
     * @brief 喂入最新采样并推进定格/滞回/拔 USB 保持状态
     * @param nowMs: 当前单调时间（ms）
     * @param in: 本次采样
     * @note 由调用方串行调用，不阻塞。首个有效样本、simbat 会话变化、拔 USB 保持期满均直接按新样本定格（跳过滞回）。
     */
    void update(uint32_t nowMs, const BatteryBarsInput &in) noexcept;

    /**
     * @brief 取得 nowMs 时刻的显示格数与闪烁标志
     * @param nowMs: 当前单调时间（ms）
     * @retval 显示结论；充电中返回从当前格到满格的循环填充帧，充满返回 5 格常亮
     * @note 纯查询，不修改状态。
     */
    [[nodiscard]] BatteryBarsView view(uint32_t nowMs) const noexcept;

    /**
     * @brief 计算下一次需要重绘/重评估的最短等待
     * @param nowMs: 当前单调时间（ms）
     * @retval 毫秒数；UINT32_MAX 表示无需定时唤醒
     * @note 覆盖充电动画相位、低电闪烁相位、降/升格计时与拔 USB 保持期满。
     */
    [[nodiscard]] uint32_t nextWakeMs(uint32_t nowMs) const noexcept;

private:
    void latch(uint8_t pct) noexcept;
    void clearTimers() noexcept;
    void stepHysteresis(uint32_t nowMs, uint8_t pctIn) noexcept;

    uint8_t latched_ = 0U; // 已定格格数 1..5，0 = 无有效样本
    uint8_t pct_ = kBatteryPctUnknown;
    uint32_t session_ = 0U;
    uint32_t downSinceMs_ = 0U;
    uint32_t upSinceMs_ = 0U;
    uint32_t holdSinceMs_ = 0U;
    bool seen_ = false; // 已见过输入（session_/usbPrev_ 有效）
    bool usbPrev_ = false;
    bool full_ = false;
    bool charging_ = false;
    bool downArmed_ = false;
    bool upArmed_ = false;
    bool holdActive_ = false;
};

/**
 * @brief 取得启动运行档的可读短名
 * @param mode: 启动运行档
 * @retval 静态短名（normal 或 charge_standby）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *bootModeName(BootMode mode) noexcept;

/**
 * @brief 取得开机原因的可读短名
 * @param reason: 开机原因
 * @retval 静态短名（key / charge / latch / unknown）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *powerOnReasonName(PowerOnReason reason) noexcept;

/**
 * @brief 取得关机请求原因的可读短名
 * @param reason: 关机原因
 * @retval 静态短名（none / key / console / low_battery / phone / web）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *shutdownReasonName(ShutdownReason reason) noexcept;

/**
 * @brief 取得关机阶段的可读短名
 * @param stage: 关机阶段
 * @retval 静态短名（idle / announce / save / quiesce / cut_power）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *shutdownStageName(ShutdownStage stage) noexcept;

/**
 * @brief 按 GPIO25（U3 OUT）与 USB 在位状态决定 P2 启动分支
 * @param senseHigh: 拉 GPIO4 前 GPIO25 是否已高于保持阈值
 * @param usbPresent: USB 输入电源是否在位（依次采用 GPIO27、在线 REG08、STAT）
 * @retval kHoldConfirm GPIO25 已高，按键开机并确认保持
 * @retval kChargeStandby GPIO25 为低且 USB 在位，进入充电待机
 * @retval kHoldRecoverWarn GPIO25 为低且无 USB，异常恢复并补按保持
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] PowerOnAction decidePowerOn(bool senseHigh, bool usbPresent) noexcept;

// SGM41513 手册第 21 页要求输入持续 220 ms 才启动 REGN，余量留给后续输入检测。
inline constexpr uint32_t kBootUsbDetectionMs = 350U;
inline constexpr uint32_t kBootUsbPollMs = 20U;

/**
 * @brief 在初次启动判定异常时，有界重读 USB 状态
 * @param senseHigh: 初次 ADC 样本是否已达保持阈值
 * @param first: 初次 USB 检测结果
 * @param now: 返回单调毫秒的回调
 * @param wait: 等待指定毫秒的回调
 * @param readUsb: 重读 USB 状态的回调
 * @retval 第一次在位样本，或到期时最后一次结果
 * @note 仅启动任务调用，可阻塞，非 ISR。
 */
template <typename Clock, typename Wait, typename ReadUsb>
[[nodiscard]] UsbDetection waitForBootUsb(bool senseHigh, UsbDetection first, Clock now, Wait wait,
                                          ReadUsb readUsb) noexcept
{
    const uint32_t start = now();
    while (!senseHigh && !first.present) {
        const uint32_t elapsed = now() - start;
        if (elapsed >= kBootUsbDetectionMs) {
            break;
        }
        const uint32_t remaining = kBootUsbDetectionMs - elapsed;
        wait(remaining < kBootUsbPollMs ? remaining : kBootUsbPollMs);
        first = readUsb();
    }
    return first;
}

/**
 * 电源按键消抖与短按/长按判定状态机。
 * 启动若已处于按下态，须先观测到一次稳定松开后才开始计数；每次长按只触发一次 kLongHold。
 */
class PowerKeySm final {
public:
    /** 供静态组合根全零落 .bss 的构造标记；使用前须经 reset() 设置阈值。 */
    struct ZeroInit {};

    /**
     * @brief 构造按键状态机
     * @param longPressMs: 长按触发阈值（ms），小于消抖时长时按消抖时长处理
     * @note constexpr 构造，不访问硬件，不分配堆。
     */
    constexpr explicit PowerKeySm(uint32_t longPressMs = kDefaultLongPressMs) noexcept
        : longPressMs_(longPressMs < kKeyDebounceMs ? kKeyDebounceMs : longPressMs)
    {}
    /** @brief 全零静态占位构造（仅用于 AppContext 落 .bss，init() 中经 reset() 初始化）。 */
    constexpr explicit PowerKeySm(ZeroInit) noexcept : longPressMs_(0U) {}

    /**
     * @brief 重置内部状态并更新长按阈值
     * @param longPressMs: 长按触发阈值（ms），小于消抖时长时按消抖时长处理
     * @note 由持有者串行调用，不阻塞，非 ISR 限制无。
     */
    void reset(uint32_t longPressMs) noexcept;

    /**
     * @brief 以当前单调时间和原始按下状态推进按键状态机
     * @param nowMs: 单调时间（ms），支持 uint32_t 自然回绕
     * @param rawPressed: 本次采样的原始按键按下状态（true = 按下）
     * @retval KeyEvent::kNone 无新事件
     * @retval KeyEvent::kShort 稳定按下且小于 1000 ms 后稳定松开
     * @retval KeyEvent::kLongHold 持续按下达到 longPressMs（每次按下仅触发一次）
     * @note 由持有者串行调用，不阻塞、不分配堆。
     */
    [[nodiscard]] KeyEvent poll(uint32_t nowMs, bool rawPressed) noexcept;

    /**
     * @brief 查询最近一次消抖后的稳定按下状态
     * @retval true 当前处于稳定按下态
     * @retval false 当前处于稳定松开态或尚未采样
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] bool pressed() const noexcept
    {
        return stablePressed_;
    }

    /**
     * @brief 查询状态机是否已越过开机按住保护并进入就绪计数态
     * @retval true 已观测到稳定松开，后续按下正常计数
     * @retval false 尚未初始化或仍处于开机按住未松开状态
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] bool armed() const noexcept
    {
        return armed_;
    }

    /**
     * @brief 查询最近一次短按/长按的持续时间（ms）
     * @retval 持续时间（ms）
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] uint32_t lastHoldMs() const noexcept
    {
        return lastHoldMs_;
    }

    /**
     * @brief 查询当前是否处于已消抖按住且尚未触发长按的保持态
     * @retval true 正在按住计数中（可用于 UI 进度条/环填充）
     * @retval false 未按住、未解除开机保护或已触发过本次长按
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] bool holding() const noexcept
    {
        return pressing_ && !longFired_;
    }

    /**
     * @brief 查询当前按压物理按下沿的单调起点时间（ms）
     * @retval 按下起点（ms），仅在 holding() 或 pressed() 时有效
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] uint32_t pressStartMs() const noexcept
    {
        return pressStartMs_;
    }

    /**
     * @brief 查询当前配置的长按触发阈值（ms）
     * @retval 长按触发阈值（ms）
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] uint32_t longPressMs() const noexcept
    {
        return longPressMs_;
    }

private:
    uint32_t longPressMs_ = kDefaultLongPressMs;
    bool initialized_ = false;
    bool armed_ = false;
    bool stablePressed_ = false;
    bool candidatePressed_ = false;
    bool pressing_ = false;
    bool longFired_ = false;
    uint32_t candidateSinceMs_ = 0U;
    uint32_t pressStartMs_ = 0U;
    uint32_t lastHoldMs_ = 0U;
};

/** 充电待机保持确认输出，由 kLink 驱动按键和重启。 */
enum class StandbyWakeAction : uint8_t {
    kNone,
    kPress,
    kHeld,
    kTimeout,
};

/** 充电待机长按后逐轮确认数字保持电平。 */
class StandbyWakeSm final {
public:
    /**
     * @brief 推进待机保持确认
     * @param nowMs: 单调时钟（ms）
     * @param longPress: 本轮是否达到长按阈值
     * @param senseHigh: 当前 U3 OUT 数字电平
     * @param timeoutMs: 保持确认总时限（ms）
     * @retval 本轮是否开始模拟按压、已确认保持、超时或继续等待
     * @note 由同一任务每 10 ms 调用，非 ISR。
     */
    [[nodiscard]] StandbyWakeAction confirmStandbyHold(uint32_t nowMs, bool longPress,
                                                       bool senseHigh, uint32_t timeoutMs) noexcept;

    /**
     * @brief 查询当前是否正在驱动模拟按压并确认 U3 保持电平
     * @retval true 待机开机保持确认进行中
     * @retval false 空闲
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] bool active() const noexcept
    {
        return active_;
    }

    /**
     * @brief 查询本次待机开机保持确认开始的起点单调时间（ms）
     * @retval 确认起点（ms），仅在 active() 为 true 时有效
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] uint32_t startedMs() const noexcept
    {
        return startedMs_;
    }

private:
    uint32_t startedMs_ = 0U;
    unsigned streak_ = 0U;
    bool active_ = false;
};

/** 关机状态机单步输出动作，由硬件适配层执行 GPIO4/重启/日志。 */
struct ShutdownOutput {
    ShutdownStage stage = ShutdownStage::kIdle;
    bool stageEntered = false;
    bool saveTimedOut = false;
    bool driveKeyHigh = false;
    bool requestRestart = false;
    bool cutTimedOut = false;
};

/**
 * 电源关机序列状态机（announce -> save -> quiesce -> cut_power）。
 * 无阻塞，按单调毫秒时钟推进，支持无 USB 脉冲断电与有 USB 关 U3 后重启。
 */
class ShutdownSm final {
public:
    constexpr ShutdownSm() noexcept = default;

    /**
     * @brief 发起一次关机请求；关机进行中或原因为 kNone 时忽略
     * @param reason: 关机请求来源
     * @retval true 已受理并进入 kAnnounce
     * @retval false 正在关机中或参数为 kNone
     * @note 由持有者串行调用，不阻塞。
     */
    [[nodiscard]] bool request(ShutdownReason reason) noexcept;

    /**
     * @brief 推进关机状态机一步
     * @param nowMs: 单调时间（ms），支持 uint32_t 自然回绕
     * @param saveDone: kSave 阶段全部待落盘数据是否已写完
     * @param quiesceDone: kQuiesce 阶段外设静默与日志冲刷是否已完成
     * @param senseHigh: GPIO25（U3 OUT）当前数字电平是否为高
     * @param usbPresent: USB 输入电源当前是否在位，缺少有效样本时为 nullopt
     * @param stageVisible: 中间阶段是否可离开
     * @param cutReady: 是否允许开始 GPIO4 断电动作
     * @retval 本轮阶段、边沿标志及 GPIO4/重启控制输出
     * @note 由持有者串行调用，不阻塞、不分配堆。
     */
    [[nodiscard]] ShutdownOutput step(uint32_t nowMs, bool saveDone, bool quiesceDone,
                                      bool senseHigh, std::optional<bool> usbPresent,
                                      bool stageVisible = true, bool cutReady = true) noexcept;

    /**
     * @brief 查询是否正在执行关机序列
     * @retval true 处于 kAnnounce..kCutPower 任一阶段
     * @retval false 空闲态（kIdle）
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] bool active() const noexcept
    {
        return stage_ != ShutdownStage::kIdle;
    }

    /**
     * @brief 查询当前所处关机阶段
     * @retval 当前阶段枚举
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] ShutdownStage stage() const noexcept
    {
        return stage_;
    }

    /**
     * @brief 查询当前关机原因（空闲态为 kNone）
     * @retval 当前原因枚举
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] ShutdownReason reason() const noexcept
    {
        return reason_;
    }

    /**
     * @brief 查询最近一次被受理的关机原因（超时回退后仍保留，供 power status 显示）
     * @retval 最近原因枚举
     * @note 只读查询，不阻塞。
     */
    [[nodiscard]] ShutdownReason lastReason() const noexcept
    {
        return lastReason_;
    }

private:
    /**
     * @brief 推进 kCutPower 阶段（区分有 USB 与无 USB 两种断电协议及 30 s 超时）
     * @param nowMs: 当前单调时间（ms）
     * @param senseHigh: GPIO25 当前是否为高
     * @param usbPresent: USB 当前是否在位，缺少有效样本时为 nullopt
     * @param cutReady: 是否允许开始 GPIO4 断电动作
     * @retval 本轮输出动作
     * @note 仅 step() 在 kCutPower 阶段调用。
     */
    [[nodiscard]] ShutdownOutput stepCutPower(uint32_t nowMs, bool senseHigh,
                                              std::optional<bool> usbPresent,
                                              bool cutReady) noexcept;

    ShutdownStage stage_ = ShutdownStage::kIdle;
    ShutdownReason reason_ = ShutdownReason::kNone;
    ShutdownReason lastReason_ = ShutdownReason::kNone;
    bool stageEntered_ = false;
    bool cutFirstHigh_ = false;
    bool cutHigh_ = false;
    bool cutUsbPresent_ = false;
    uint32_t stageStartMs_ = 0U;
    uint32_t cutToggleStartMs_ = 0U;
};

} // namespace app::board
