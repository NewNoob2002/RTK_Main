// P2 电源按键消抖、启动分支与关机序列纯状态机实现（B2）。
// 无 IDF/FreeRTOS 依赖，可在主机与目标固件共用；不阻塞、不分配堆。
#include "board/PowerLogic.hpp"

#include <algorithm>
#include <array>

namespace app::board {

const char *bootModeName(BootMode mode) noexcept
{
    switch (mode) {
    case BootMode::kNormal:
        return "normal";
    case BootMode::kChargeStandby:
        return "charge_standby";
    default:
        return "unknown";
    }
}

const char *powerOnReasonName(PowerOnReason reason) noexcept
{
    switch (reason) {
    case PowerOnReason::kKey:
        return "key";
    case PowerOnReason::kCharge:
        return "charge";
    case PowerOnReason::kLatch:
        return "latch";
    case PowerOnReason::kUnknown:
    default:
        return "unknown";
    }
}

const char *shutdownReasonName(ShutdownReason reason) noexcept
{
    switch (reason) {
    case ShutdownReason::kKey:
        return "key";
    case ShutdownReason::kConsole:
        return "console";
    case ShutdownReason::kLowBattery:
        return "low_battery";
    case ShutdownReason::kPhone:
        return "phone";
    case ShutdownReason::kWeb:
        return "web";
    case ShutdownReason::kNone:
    default:
        return "none";
    }
}

const char *shutdownStageName(ShutdownStage stage) noexcept
{
    switch (stage) {
    case ShutdownStage::kIdle:
        return "idle";
    case ShutdownStage::kAnnounce:
        return "announce";
    case ShutdownStage::kSave:
        return "save";
    case ShutdownStage::kQuiesce:
        return "quiesce";
    case ShutdownStage::kCutPower:
        return "cut_power";
    default:
        return "unknown";
    }
}

const char *usbSourceName(UsbSource source) noexcept
{
    switch (source) {
    case UsbSource::kGpio:
        return "gpio";
    case UsbSource::kI2c:
        return "i2c";
    case UsbSource::kStat:
        return "stat";
    case UsbSource::kNone:
    default:
        return "none";
    }
}

ChargerInputStatus decodeSgmReg08(uint8_t rawReg08) noexcept
{
    return ChargerInputStatus{
        .ok = true,
        .powerGood = (rawReg08 & kSgmReg08PgBit) != 0U,
        .vbusStat = static_cast<uint8_t>((rawReg08 >> kSgmReg08VbusShift) & kSgmReg08VbusMask),
        .chrgStat = static_cast<uint8_t>((rawReg08 >> kSgmReg08ChrgShift) & kSgmReg08ChrgMask),
        .rawReg08 = rawReg08,
    };
}

void updateChargerSample(ChargerInputStatus &last, fw::Status status, uint8_t raw) noexcept
{
    if (status != fw::Status::kBusy) {
        last = fw::isOk(status) ? decodeSgmReg08(raw) : ChargerInputStatus{};
    }
}

UsbDetection decideUsbPresent(std::optional<bool> gpioPresent, const ChargerInputStatus &i2cStatus,
                              std::optional<bool> statActive) noexcept
{
    if (gpioPresent.has_value()) {
        return {*gpioPresent, UsbSource::kGpio};
    }
    if (i2cStatus.ok) {
        return UsbDetection{
            .present = i2cStatus.powerGood || (i2cStatus.vbusStat != 0U),
            .source = UsbSource::kI2c,
        };
    }
    if (statActive.has_value()) {
        return UsbDetection{
            .present = *statActive,
            .source = UsbSource::kStat,
        };
    }
    return UsbDetection{};
}

uint8_t batteryPercent(uint32_t mv) noexcept
{
    // P2_V3.1_IDF/main/user_src/user_battery.c:135-146，每个节点相差 10%。
    constexpr std::array<uint32_t, 11> kVoltageMv{3340U, 3440U, 3540U, 3600U, 3630U, 3670U,
                                                  3750U, 3860U, 3940U, 4050U, 4150U};
    constexpr uint32_t kPercentStep = 10U;
    constexpr uint8_t kFullBatteryPct = 100U;
    if (mv <= kVoltageMv.front()) {
        return 0U;
    }
    for (size_t i = 1U; i < kVoltageMv.size(); ++i) {
        if (mv < kVoltageMv[i]) {
            const uint32_t low = kVoltageMv[i - 1U];
            // i-1 在 0..9，插值结果为 0..99，可安全窄化。
            return static_cast<uint8_t>((i - 1U) * kPercentStep +
                                        (mv - low) * kPercentStep / (kVoltageMv[i] - low));
        }
    }
    return kFullBatteryPct;
}

namespace {

constexpr uint8_t kMaxChargingPct = 99U;
// 低温/4G 突发压降防护（4000 mAh 电池满载物理续航 ≥4 h）：
// 正常放电限速 90 s/1%（防几分钟虚掉 20%）；低电确认（LowBatteryMonitor）后才绕过限速直接跟随；
// 回温或卸载后原始值持续高出显示值 ≥10% 满 3 min 允许缓慢回升 1%。
constexpr uint32_t kDischargeStepMs = 90000U;
// ms，放电目标的平滑时间常数。4G 发射时单次读数会瞬间偏低十几个百分点；直接比较会在每个 90 s 节流点取到
// 最低值，显示一路跟随谷值（HIL 2026-12-22 1825L0001：显示 23%，同期实测 23%~41%、平均约 36%）。
constexpr uint32_t kDischargeSmoothMs = 60000U;
constexpr unsigned kSmoothShift = 16U;
constexpr uint8_t kDischargeReboundMarginPct = 10U;
constexpr uint32_t kDischargeReboundStepMs = 180000U;
constexpr uint32_t kStatDebounceMs = 10000U;
constexpr uint32_t kStatChargeDebounceMs = 2000U; // STAT 稳定为低才算充电，滤除故障闪烁
// STAT 由低变高后的防误判门槛，用于排除电压尚低时的中途停充，不代表电池规格。RN9523 截止电压为
// 4.35 V±20 mV（规格书 Rev1.0），截止后带载回落仍应高于此值，待实板核对。
constexpr uint32_t kStatFullMv = 4200U;
constexpr uint32_t kCvMv = 4180U;
constexpr uint32_t kJumpCaptureMs = 15000U;
constexpr uint32_t kMaxJumpMv = 500U;
constexpr uint16_t kBootJumpMv = 180U;
// 冷启动默认偏置无插电前基线，是上限估计：无充电芯片的 P2（v1.41，1825L0001）在 4G/GNSS 带载下插电
// 4 h 端电压仍约 3.78 V，固定扣 180 mV 使显示锁在约 30%（VPS 遥测 2026-12-15）。按插电时长线性衰减到 0，
// 让显示随查表值每分钟至多升 1% 逐步靠近；实测抬升后应据此标定。
constexpr uint32_t kBootBiasDecayMs = 30U * 60000U;
// RTC 延续记录：magic 'BT'，CRC-8/SMBUS 覆盖 word0 与 word1 高 24 位。
constexpr uint32_t kResumeMagic = 0x4254U;
constexpr unsigned kResumeMagicShift = 16U;
constexpr unsigned kResumePctShift = 8U;
constexpr uint32_t kResumeUsbBit = 0x80U;
constexpr uint32_t kResumePctMask = 0x7FU;
constexpr uint32_t kResumeByteMask = 0xFFU;
constexpr uint32_t kResumeHalfMask = 0xFFFFU;
constexpr unsigned kResumeHalfShift = 16U;
constexpr uint32_t kResumeBootBiasBit = 0x80000000U;
// SGM41513 REG08 CHRG_STAT：1 预充，2 快充，3 充电终止。
constexpr uint8_t kChrgStatPre = 1U;
constexpr uint8_t kChrgStatFast = 2U;
constexpr uint8_t kChrgStatDone = 3U;

/**
 * @brief 计算 RTC 延续记录的 CRC-8/SMBUS（多项式 0x07，初值 0）
 * @param word0: 第一个字 @param word1Top: 第二个字高 24 位（低字节为 0）
 * @retval CRC 字节
 * @note 纯计算。
 */
[[nodiscard]] uint32_t resumeCrc(uint32_t word0, uint32_t word1Top) noexcept
{
    constexpr uint32_t kPolynomial = 0x07U;
    constexpr uint32_t kTopBit = 0x80U;
    const std::array<uint32_t, 7U> bytes{
        (word0 >> 24U) & kResumeByteMask,    (word0 >> 16U) & kResumeByteMask,
        (word0 >> 8U) & kResumeByteMask,     word0 & kResumeByteMask,
        (word1Top >> 24U) & kResumeByteMask, (word1Top >> 16U) & kResumeByteMask,
        (word1Top >> 8U) & kResumeByteMask};
    uint32_t crc = 0U;
    for (const uint32_t byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0U; bit < 8U; ++bit) {
            const uint32_t feedback = (crc & kTopBit) != 0U ? kPolynomial : 0U;
            crc = ((crc << 1U) ^ feedback) & kResumeByteMask;
        }
    }
    return crc;
}

} // namespace

bool encodeBatteryResume(const BatteryResume &state, std::array<uint32_t, 2U> &words) noexcept
{
    if (state.pct > kBatteryBarFullPct || state.jumpMv > kBatteryResumeMaxJumpMv) {
        return false;
    }
    const uint32_t word0 = state.preMv | (static_cast<uint32_t>(state.jumpMv) << kResumeHalfShift) |
                           (state.bootBias ? kResumeBootBiasBit : 0U);
    const uint32_t flags = state.pct | (state.usbPresent ? kResumeUsbBit : 0U);
    const uint32_t word1Top = (kResumeMagic << kResumeMagicShift) | (flags << kResumePctShift);
    words[0] = word0;
    words[1] = word1Top | resumeCrc(word0, word1Top);
    return true;
}

/**
 * @brief 校验 magic 与 CRC-8 后解码延续状态
 * @param words: RTC 保留区读出的两个字（上电后内容未定义）
 * @retval 解码结果；magic、CRC 或字段越界时为空
 * @note 纯函数，线程和 ISR 安全。
 */
std::optional<BatteryResume> decodeBatteryResume(const std::array<uint32_t, 2U> &words) noexcept
{
    const uint32_t word0 = words[0];
    const uint32_t word1Top = words[1] & ~kResumeByteMask;
    if ((words[1] >> kResumeMagicShift) != kResumeMagic ||
        (words[1] & kResumeByteMask) != resumeCrc(word0, word1Top)) {
        return std::nullopt;
    }
    const uint32_t flags = (words[1] >> kResumePctShift) & kResumeByteMask;
    const uint32_t pct = flags & kResumePctMask;
    if (pct > kBatteryBarFullPct) {
        return std::nullopt;
    }
    return BatteryResume{
        .preMv = static_cast<uint16_t>(word0 & kResumeHalfMask), // 掩码 0xFFFF，不溢出
        .jumpMv = static_cast<uint16_t>((word0 >> kResumeHalfShift) &
                                        kBatteryResumeMaxJumpMv), // 掩码 0x7FFF，不溢出
        .pct = static_cast<uint8_t>(pct),                         // 已校验 <= 100
        .usbPresent = (flags & kResumeUsbBit) != 0U,
        .bootBias = (word0 & kResumeBootBiasBit) != 0U,
    };
}

std::optional<BatteryResume> BatteryEstimator::resumeState() const noexcept
{
    if (estimate_.pct > kBatteryBarFullPct || unplugRealign_) {
        return std::nullopt;
    }
    return BatteryResume{
        // 已钳位到 0xFFFF，不溢出
        .preMv = static_cast<uint16_t>(std::min<uint32_t>(preMv_, kResumeHalfMask)),
        // 冷启动偏置记录已衰减的值，接续后从该值继续衰减，避免每次复位重新从满偏置开始。
        // 钳位到 0x7FFF，不溢出
        .jumpMv = static_cast<uint16_t>(std::min<uint32_t>(
            bootBias_ ? bootBiasNowMv_ : estimate_.jumpMv, kBatteryResumeMaxJumpMv)),
        .pct = estimate_.pct,
        .usbPresent = usbPrev_,
        .bootBias = bootBias_,
    };
}

void BatteryEstimator::resume(const BatteryResume &state, uint32_t nowMs) noexcept
{
    *this = BatteryEstimator{};
    usbPrev_ = state.usbPresent;
    edgeMs_ = nowMs;
    stepMs_ = nowMs;
    preMv_ = state.preMv;
    estimate_.jumpMv =
        static_cast<uint16_t>(std::min<uint32_t>(state.jumpMv, kMaxJumpMv)); // <= 500
    // 满电判定需重新确认，接续时退回 99%，由 update 的满电分支照常处理。
    estimate_.pct = std::min(state.pct, kMaxChargingPct);
    // 记录中的冷启动偏置是复位前已衰减的值，从本次启动起按剩余值继续衰减。
    bootBias_ = state.bootBias;
    bootBiasMs_ = nowMs;
    bootBiasStartMv_ = std::min<uint32_t>(state.jumpMv, kMaxJumpMv);
    bootBiasNowMv_ = bootBiasStartMv_;
}

/**
 * @brief 根据本板充电来源推进截止检测
 * @param kind: 固定硬件能力
 * @param nowMs: 单调毫秒时钟
 * @param in: USB 已在位时的采样
 * @note 由估算器串行调用，不阻塞。
 */
void BatteryEstimator::updateChargeState(ChargeDetectKind kind, uint32_t nowMs,
                                         const BatteryEstimateInput &in) noexcept
{
    if (kind == ChargeDetectKind::kI2cCharger) {
        if (in.chrgStat.has_value()) {
            estimate_.charging = *in.chrgStat == kChrgStatPre || *in.chrgStat == kChrgStatFast;
            estimate_.chargeFull = *in.chrgStat == kChrgStatDone;
        }
        return;
    }
    if (kind == ChargeDetectKind::kStatPin) {
        updateStatPin(nowMs, in);
        return;
    }
    // 没有充电状态信号时不判满：充电器端电压很快就高于任何固定门槛，“电压+时长”会把 12%~50% 的电池
    // 报成 100%（VPS 遥测 2026-12-19~22，插电后均约 40 min 跳满）。
    estimate_.charging = true;
}

/**
 * @brief STAT 引脚来源：充电结论去抖，充电结束后结合电压门槛判满
 * @param nowMs: 单调毫秒时钟
 * @param in: USB 已在位时的采样
 * @note 仅 updateChargeState 调用。RN9523 与 SGM41513 的 STAT 语义一致：低=充电，高=截止或未充电，
 * 闪烁=故障。闪烁两个方向都达不到持续时间，因此既不算充电也不算充满。
 */
void BatteryEstimator::updateStatPin(uint32_t nowMs, const BatteryEstimateInput &in) noexcept
{
    if (in.statActive) {
        readySinceMs_.reset();
        if (!statLowSinceMs_) {
            statLowSinceMs_ = nowMs;
        }
        if (nowMs - *statLowSinceMs_ >= kStatChargeDebounceMs) {
            statLowSinceMs_ = nowMs - kStatChargeDebounceMs; // 单调饱和，避免时钟回绕
            statLowMs_ = nowMs;
            statSeen_ = true;
            estimate_.charging = true;
            estimate_.chargeFull = false;
        }
    } else {
        statLowSinceMs_.reset();
        if (!readySinceMs_) {
            readySinceMs_ = nowMs;
        }
        if (nowMs - *readySinceMs_ >= kStatDebounceMs) {
            // STAT 去抖单调饱和，长时间保持时也可等待电压门槛。
            readySinceMs_ = nowMs - kStatDebounceMs;
            estimate_.chargeFull |=
                statSeen_ && in.rawPct != kBatteryPctUnknown && in.mv >= kStatFullMv;
        }
    }
    if (estimate_.charging && nowMs - statLowMs_ >= kStatDebounceMs) {
        estimate_.charging = false;
    }
}

/**
 * @brief 捕获插电跃升并计算扣除极化偏置后的电压
 * @param nowMs: 单调毫秒时钟
 * @param mv: 本轮有效 ADC 电压（mV）
 * @retval 补偿电压（mV）
 * @note 由估算器在 USB 在位时串行调用，所有充电来源共用，不阻塞。
 */
uint32_t BatteryEstimator::compensatedMv(uint32_t nowMs, uint32_t mv) noexcept
{
    if (captureJump_) {
        captureJump_ = nowMs - edgeMs_ < kJumpCaptureMs;
        if (captureJump_ && mv > preMv_) {
            // 先钳位到 500 mV，窄化安全。
            const auto jumpMv = static_cast<uint16_t>(std::min(mv - preMv_, kMaxJumpMv));
            estimate_.jumpMv = std::max(estimate_.jumpMv, jumpMv);
        }
    } else if (preMv_ == 0U && estimate_.jumpMv == 0U) {
        estimate_.jumpMv = kBootJumpMv;
        preMv_ = mv - std::min<uint32_t>(mv, kBootJumpMv);
        bootBias_ = true;
        bootBiasMs_ = nowMs;
        bootBiasStartMv_ = kBootJumpMv;
    }
    uint32_t biasMv = estimate_.jumpMv;
    // 偏置从观测到的跃升平台开始衰减。若平台已进入 CV，保留补偿。
    const uint32_t jumpTopMv = std::min(preMv_, kCvMv) + biasMv;
    if (jumpTopMv < kCvMv && mv > jumpTopMv) {
        biasMv = biasMv * (kCvMv - std::min(mv, kCvMv)) / (kCvMv - jumpTopMv);
    }
    if (bootBias_) {
        const uint32_t elapsedMs = std::min(nowMs - bootBiasMs_, kBootBiasDecayMs);
        // 起点偏置 <= 500 mV（接续时钳位），乘积 < 2^32。
        bootBiasNowMv_ = bootBiasStartMv_ * (kBootBiasDecayMs - elapsedMs) / kBootBiasDecayMs;
        biasMv = std::min(biasMv, bootBiasNowMv_);
    }
    return mv - std::min(mv, biasMv);
}

/**
 * @brief USB 插拔沿：重置截止检测与跃升捕获
 * @param kind: 固定硬件能力 @param nowMs: 单调毫秒时钟 @param in: 本轮采样
 * @note 仅 update 在 usbPresent 变化时调用。
 */
void BatteryEstimator::onUsbEdge(ChargeDetectKind kind, uint32_t nowMs,
                                 const BatteryEstimateInput &in) noexcept
{
    usbPrev_ = in.usbPresent;
    edgeMs_ = nowMs;
    stepMs_ = nowMs;
    readySinceMs_.reset();
    statLowSinceMs_.reset();
    statSeen_ = false;
    lowPrev_ = false;
    smoothQ16_.reset();
    alignSumMv_ = 0U;
    alignCount_ = 0U;
    reboundSinceMs_.reset();
    unplugHold_ = !in.usbPresent && estimate_.pct != kBatteryPctUnknown;
    unplugRealign_ = unplugHold_ && kind != ChargeDetectKind::kI2cCharger;
    if (!in.usbPresent) {
        preMv_ = 0U;
    }
    estimate_.charging = false;
    estimate_.chargeFull = false;
    estimate_.jumpMv = 0U;
    bootBias_ = false;
    captureJump_ = kind == ChargeDetectKind::kUsbAdcOnly && in.usbPresent &&
                   estimate_.pct != kBatteryPctUnknown && preMv_ != 0U;
}

/**
 * @brief 插电时推进显示电量
 * @param kind: 固定硬件能力 @param nowMs: 单调毫秒时钟 @param in: 本轮有效采样
 * @note 仅 update 在 USB 在位且 ADC 有效时调用。
 */
void BatteryEstimator::stepUsb(ChargeDetectKind kind, uint32_t nowMs,
                               const BatteryEstimateInput &in) noexcept
{
    reboundSinceMs_.reset();
    // 充电时 ADC 读到的是充电器端电压（HIL 2026-12-09，P2 SGM41513：插电后 3,988→
    // 4,196 mV，扣除插电跃升后仍随 CV 衰减 6 min 内虚涨 84%→90%），无法反映电量：充电中冻结显示值，
    // 由芯片判满后显示 100%。冷启动带 USB 时没有插电前基线，按默认 180 mV 跃升估算初值。
    // STAT 从未拉低时无法区分“未充电”和“该脚无信号”，同样冻结，拔电后再按实测值对齐。
    const bool freeze = estimate_.charging || (kind == ChargeDetectKind::kStatPin && !statSeen_);
    const uint8_t target = std::min(batteryPercent(compensatedMv(nowMs, in.mv)), kMaxChargingPct);
    if (estimate_.pct == kBatteryPctUnknown) {
        estimate_.pct = target;
        stepMs_ = nowMs;
    } else if (freeze) {
        smoothQ16_.reset();
        stepMs_ = nowMs;
    } else {
        stepDischarge(nowMs, target, false);
    }
}

/**
 * @brief 设定放电平滑值起点
 * @param nowMs: 单调毫秒时钟 @param pct: 0..100
 * @note 显示值被直接设定时调用，使后续平滑从同一数值开始。
 */
void BatteryEstimator::seedSmooth(uint32_t nowMs, uint8_t pct) noexcept
{
    smoothQ16_ = static_cast<uint32_t>(pct) << kSmoothShift;
    smoothMs_ = nowMs;
}

/**
 * @brief 一阶平滑放电目标
 * @param nowMs: 单调毫秒时钟 @param rawTarget: 本轮换算电量 0..100
 * @retval 四舍五入后的平滑电量
 * @note 权重 dt/(tau+dt)，与轮询周期无关；首个样本直接起步。
 */
uint8_t BatteryEstimator::smoothTarget(uint32_t nowMs, uint8_t rawTarget) noexcept
{
    if (!smoothQ16_) {
        seedSmooth(nowMs, rawTarget);
        return rawTarget;
    }
    const int64_t dtMs = nowMs - smoothMs_;
    const int64_t current = *smoothQ16_;
    const int64_t delta = (static_cast<int64_t>(rawTarget) << kSmoothShift) - current;
    // 结果介于 current 与目标之间，即 0..100 的 Q16，可安全窄化。
    smoothQ16_ = static_cast<uint32_t>(current + delta * dtMs / (dtMs + kDischargeSmoothMs));
    smoothMs_ = nowMs;
    // Q16 值 <= 100，舍入后仍 <= 100，不溢出。
    return static_cast<uint8_t>((*smoothQ16_ + (1U << (kSmoothShift - 1U))) >> kSmoothShift);
}

/**
 * @brief 放电方向推进显示电量：正常放电每 90 s 至多降 1%；
 * 低温回温或卸载后若原始电量持续高于显示值 ≥10% 满 3 min，允许每 3 min 缓升 1%。
 * @param nowMs: 单调毫秒时钟 @param rawTarget: 本轮换算电量，平滑后再与显示值比较
 * @param allowRebound: 是否允许回温/卸载慢回弹（仅电池放电路径为 true）
 * @note 仅 update/stepUsb 调用。
 */
void BatteryEstimator::stepDischarge(uint32_t nowMs, uint8_t rawTarget, bool allowRebound) noexcept
{
    const uint8_t target = smoothTarget(nowMs, rawTarget);
    if (target < estimate_.pct) {
        reboundSinceMs_.reset();
        if (nowMs - stepMs_ >= kDischargeStepMs) {
            stepMs_ = nowMs;
            --estimate_.pct;
        }
        return;
    }
    if (nowMs - stepMs_ >= kDischargeStepMs) {
        // 单调饱和推进，避免连续稳定运行跨越 uint32_t 回绕后节流窗漂移。
        stepMs_ = nowMs - kDischargeStepMs;
    }
    if (!allowRebound || static_cast<unsigned>(target) <
                             static_cast<unsigned>(estimate_.pct) + kDischargeReboundMarginPct) {
        reboundSinceMs_.reset();
        return;
    }
    if (!reboundSinceMs_) {
        reboundSinceMs_ = nowMs;
    } else if (nowMs - *reboundSinceMs_ >= kDischargeReboundStepMs) {
        reboundSinceMs_ = nowMs;
        stepMs_ = nowMs;
        if (estimate_.pct < kBatteryBarFullPct) {
            ++estimate_.pct;
        }
    }
}

/**
 * @brief 推进拔电保持，到期后按来源重新对齐显示电量
 * @param nowMs: 单调毫秒时钟 @param in: 本轮采样 @param low: 已确认低电
 * @retval true 仍在保持，显示值不变
 * @note 仅 update 在电池供电且保持未结束时调用。
 */
bool BatteryEstimator::stepUnplugHold(uint32_t nowMs, const BatteryEstimateInput &in,
                                      bool low) noexcept
{
    const bool valid = in.rawPct != kBatteryPctUnknown;
    if (valid) {
        preMv_ = in.mv;
    }
    const uint32_t holdMs = unplugRealign_ ? kBatteryUnplugRealignMs : kBatteryUnplugHoldMs;
    // 已确认低电时提前结束保持，显示与报警、关机一致。
    const uint32_t elapsedMs = nowMs - edgeMs_;
    if (!low && elapsedMs < holdMs) {
        if (valid && elapsedMs >= kBatteryUnplugHoldMs) {
            // 窗口 30 s、轮询 10 ms、单值 <= 5 V，累计 < 2^24，不溢出。
            alignSumMv_ += in.mv;
            ++alignCount_;
        }
        return true;
    }
    if (valid) {
        // STAT/纯 ADC 来源插电期间的显示值只是冻结值，与实测的差距可能很大，按窗口平均电压双向一次对齐。
        // REG08 来源只向上对齐；低于显示值时交给放电分支每 90 s 降 1%，避免拔电后电量格整段跳回。
        if (unplugRealign_ && alignCount_ != 0U) {
            estimate_.pct = batteryPercent(alignSumMv_ / alignCount_);
            seedSmooth(nowMs, estimate_.pct);
            stepMs_ = nowMs;
        } else if (unplugRealign_ || in.rawPct > estimate_.pct) {
            estimate_.pct = kBatteryPctUnknown;
        }
        unplugHold_ = false;
        unplugRealign_ = false;
    }
    return false;
}

/**
 * @brief 电池供电时推进显示电量：低电期间跟随实测值，解除时重新对齐，其余按放电限速
 * @param nowMs: 单调毫秒时钟 @param in: 本轮有效采样 @param low: 已确认低电
 * @note 仅 update 在 USB 不在位且 ADC 有效时调用。
 */
void BatteryEstimator::stepBattery(uint32_t nowMs, const BatteryEstimateInput &in,
                                   bool low) noexcept
{
    preMv_ = in.mv;
    const bool recovered = lowPrev_ && !low && in.rawPct >= kLowBatteryClearPct;
    lowPrev_ = low || (lowPrev_ && !recovered);
    if (low) {
        // 解除确认前不显示解除阈值以上的数值。
        estimate_.pct = std::min<uint8_t>(in.rawPct, kLowBatteryClearPct - 1U);
    } else if (recovered || estimate_.pct == kBatteryPctUnknown) {
        estimate_.pct = in.rawPct;
    } else {
        stepDischarge(nowMs, in.rawPct, true);
        return;
    }
    seedSmooth(nowMs, in.rawPct);
    reboundSinceMs_.reset();
    stepMs_ = nowMs;
}

BatteryEstimate BatteryEstimator::update(ChargeDetectKind kind, uint32_t nowMs,
                                         const BatteryEstimateInput &in) noexcept
{
    const bool low = lowMonitor_.update(nowMs, !in.usbPresent, in.rawPct).low;
    if (in.usbPresent != usbPrev_) {
        onUsbEdge(kind, nowMs, in);
    }

    if (in.usbPresent) {
        updateChargeState(kind, nowMs, in);
        if (estimate_.chargeFull) {
            reboundSinceMs_.reset();
            estimate_.pct = kBatteryBarFullPct;
            return estimate_;
        }
        if (estimate_.pct == kBatteryBarFullPct) {
            // 芯片重新开始充电时，满电状态立即撤销。
            estimate_.pct = kMaxChargingPct;
            stepMs_ = nowMs;
        }
    } else if (unplugHold_ && stepUnplugHold(nowMs, in, low)) {
        return estimate_;
    }
    if (in.rawPct == kBatteryPctUnknown) {
        reboundSinceMs_.reset();
        smoothMs_ = nowMs; // 无效期间不计入下一样本的权重
        BatteryEstimate out = estimate_;
        out.pct = kBatteryPctUnknown;
        return out;
    }

    if (in.usbPresent) {
        stepUsb(kind, nowMs, in);
    } else {
        stepBattery(nowMs, in, low);
    }
    return estimate_;
}

LowBatteryStatus LowBatteryMonitor::update(uint32_t nowMs, bool onBattery, uint8_t pct,
                                           uint32_t holdMs) noexcept
{
    if (!onBattery || pct == kBatteryPctUnknown || (!low_ && pct >= kLowBatteryPct)) {
        *this = LowBatteryMonitor{};
        return {};
    }
    if (!sinceMs_) {
        sinceMs_ = nowMs;
    }
    const uint32_t elapsedMs = nowMs - *sinceMs_;
    low_ = low_ || elapsedMs >= std::min(kLowBatteryDebounceMs, holdMs);
    if (pct < kLowBatteryClearPct) {
        recoverMs_.reset();
        return {.low = low_, .shutdownDue = low_ && elapsedMs >= holdMs};
    }
    // 已回到解除阈值以上：确认期间保持低电，但不触发关机。
    if (!recoverMs_) {
        recoverMs_ = nowMs;
    }
    if (nowMs - *recoverMs_ >= kLowBatteryDebounceMs) {
        *this = LowBatteryMonitor{};
    }
    return {.low = low_};
}

namespace {

/** @brief 把百分比映射为 1..5 格（边界 20/40/60/80，100% 为 5 格）。 @param pct: 0..100。 @retval 格数。 */
[[nodiscard]] uint8_t barsFromPct(uint8_t pct) noexcept
{
    const uint8_t bars =
        static_cast<uint8_t>(pct / kBatteryBarStepPct + 1U); // pct<=255，结果 <=13，不溢出
    return bars > kBatteryBarsMax ? kBatteryBarsMax : bars;
}

} // namespace

void BatteryBars::reset() noexcept
{
    *this = BatteryBars{};
}

/**
 * @brief 按样本直接定格格数并清除迟滞/保持状态
 * @param pct: 有效电量 0..100
 * @note 纯内存操作。
 */
void BatteryBars::latch(uint8_t pct) noexcept
{
    latched_ = barsFromPct(pct);
    clearTimers();
    holdActive_ = false;
}

/** @brief 清除升降格计时 @note 纯内存操作。 */
void BatteryBars::clearTimers() noexcept
{
    downArmed_ = false;
    upArmed_ = false;
}

void BatteryBars::update(uint32_t nowMs, const BatteryBarsInput &in) noexcept
{
    const bool sessionChanged = seen_ && (in.simSession != session_);
    const bool unplugged = seen_ && usbPrev_ && !in.usbPresent;
    seen_ = true;
    session_ = in.simSession;
    usbPrev_ = in.usbPresent;

    full_ = in.usbPresent ? in.chargeFull
                          : (in.pct != kBatteryPctUnknown && in.pct >= kBatteryBarFullPct);
    pct_ = full_ ? kBatteryBarFullPct : in.pct;
    const bool valid = pct_ != kBatteryPctUnknown;
    charging_ = valid && in.charging && in.usbPresent && !full_;
    const uint8_t latchPct =
        charging_ ? std::min<uint8_t>(pct_, kBatteryBarStepPct * (kBatteryBarsMax - 1U) - 1U)
                  : pct_;
    if (!valid) {
        latched_ = 0U;
        clearTimers();
        holdActive_ = false;
        return;
    }
    if (latched_ == 0U || sessionChanged) {
        latch(latchPct);
        return;
    }
    if (unplugged) {
        holdActive_ = true;
        holdSinceMs_ = nowMs;
        clearTimers();
    }
    if (holdActive_) {
        if (in.usbPresent) {
            holdActive_ = false; // 保持期内重新插入：回到充电/滞回逻辑
        } else if ((nowMs - holdSinceMs_) >= kBatteryUnplugHoldMs) {
            latch(pct_);
            return;
        } else {
            return;
        }
    }
    if (full_) {
        latched_ = kBatteryBarsMax;
        clearTimers();
        return;
    }
    if (charging_) {
        // 只随估算值抬高起始格，留出最后一格做充电动画。
        if (pct_ < kBatteryBarFullPct) {
            latched_ = std::max(latched_, barsFromPct(latchPct));
        }
        latched_ = std::min<uint8_t>(latched_, kBatteryBarsMax - 1U);
        clearTimers();
        return;
    }
    stepHysteresis(nowMs, in.pct);
}

/**
 * @brief 放电/回弹滞回：持续低于下界降一格、持续高于上界升一格
 * @param nowMs: 当前单调时间（ms）
 * @param pctIn: 有效电量 0..100
 * @note 纯内存操作；调用方保证已定格（latched_ >= 1）。
 */
void BatteryBars::stepHysteresis(uint32_t nowMs, uint8_t pctIn) noexcept
{
    const int pct = static_cast<int>(pctIn);
    // 每次升降格后按新 latched_ 重新评估一轮（最多两轮）：条件仍成立则以 nowMs 重新武装计时，
    // 使 nextWakeMs 能覆盖连续多格（如 5 格突降到 10%，每 30 s 降一格）。
    for (int round = 0; round < 2; ++round) {
        const int lower = (static_cast<int>(latched_) - 1) * static_cast<int>(kBatteryBarStepPct);
        const int upper = static_cast<int>(latched_) * static_cast<int>(kBatteryBarStepPct);
        const bool wantDown =
            (latched_ > 1U) && (pct <= lower - static_cast<int>(kBatteryBarDownMarginPct));
        const bool wantUp = (latched_ < kBatteryBarsMax) &&
                            (pct >= upper + static_cast<int>(kBatteryBarUpMarginPct));
        upArmed_ = upArmed_ && wantUp;
        downArmed_ = downArmed_ && wantDown;
        if (wantDown) {
            if (!downArmed_) {
                downArmed_ = true;
                downSinceMs_ = nowMs;
                return;
            }
            if ((nowMs - downSinceMs_) < kBatteryBarDownHoldMs) {
                return;
            }
            latched_ = static_cast<uint8_t>(latched_ - 1U); // wantDown 保证 latched_ > 1
            downArmed_ = false;
        } else if (wantUp) {
            if (!upArmed_) {
                upArmed_ = true;
                upSinceMs_ = nowMs;
                return;
            }
            if ((nowMs - upSinceMs_) < kBatteryBarUpHoldMs) {
                return;
            }
            latched_ = static_cast<uint8_t>(latched_ + 1U); // wantUp 保证 latched_ < 5
            upArmed_ = false;
        } else {
            return;
        }
    }
}

BatteryBarsView BatteryBars::view(uint32_t nowMs) const noexcept
{
    BatteryBarsView out{};
    if (latched_ == 0U) {
        return out;
    }
    out.bars = latched_;
    if (full_) {
        out.bars = kBatteryBarsMax;
        return out;
    }
    if (charging_ && !holdActive_) {
        const uint32_t steps = static_cast<uint32_t>(kBatteryBarsMax - latched_) + 1U;
        out.bars = static_cast<uint8_t>(latched_ + (nowMs / kBatteryBarChargeStepMs) % steps);
        return out;
    }
    if (pct_ < kLowBatteryPct) {
        out.blinking = true;
        out.blinkOff = ((nowMs / kBatteryBarBlinkHalfMs) & 1U) != 0U;
    }
    return out;
}

uint32_t BatteryBars::nextWakeMs(uint32_t nowMs) const noexcept
{
    uint32_t wake = UINT32_MAX;
    const auto remain = [nowMs](uint32_t startMs, uint32_t holdMs) noexcept {
        const uint32_t elapsed = nowMs - startMs;
        return elapsed >= holdMs ? 0U : holdMs - elapsed;
    };
    const auto phase = [nowMs](uint32_t periodMs) noexcept {
        return periodMs - (nowMs % periodMs);
    };
    if (latched_ == 0U) {
        return wake;
    }
    if (holdActive_) {
        wake = remain(holdSinceMs_, kBatteryUnplugHoldMs);
    }
    if (downArmed_) {
        wake = std::min(wake, remain(downSinceMs_, kBatteryBarDownHoldMs));
    }
    if (upArmed_) {
        wake = std::min(wake, remain(upSinceMs_, kBatteryBarUpHoldMs));
    }
    if (full_) {
        return wake;
    }
    if (charging_ && !holdActive_) {
        if (latched_ < kBatteryBarsMax) {
            wake = std::min(wake, phase(kBatteryBarChargeStepMs));
        }
    } else if (pct_ < kLowBatteryPct) {
        wake = std::min(wake, phase(kBatteryBarBlinkHalfMs));
    }
    return wake;
}

PowerOnAction decidePowerOn(bool senseHigh, bool usbPresent) noexcept
{
    if (senseHigh) {
        return PowerOnAction::kHoldConfirm;
    }
    return usbPresent ? PowerOnAction::kChargeStandby : PowerOnAction::kHoldRecoverWarn;
}

void PowerKeySm::reset(uint32_t longPressMs) noexcept
{
    longPressMs_ = longPressMs < kKeyDebounceMs ? kKeyDebounceMs : longPressMs;
    initialized_ = false;
    armed_ = false;
    stablePressed_ = false;
    candidatePressed_ = false;
    pressing_ = false;
    longFired_ = false;
    candidateSinceMs_ = 0U;
    pressStartMs_ = 0U;
    lastHoldMs_ = 0U;
}

KeyEvent PowerKeySm::poll(uint32_t nowMs, bool rawPressed) noexcept
{
    if (!initialized_) {
        initialized_ = true;
        candidatePressed_ = rawPressed;
        candidateSinceMs_ = nowMs;
        // 启动时若按键仍被用户按住，须先看到一次稳定松开再开始计数。
        return KeyEvent::kNone;
    }

    if (rawPressed != candidatePressed_) {
        candidatePressed_ = rawPressed;
        candidateSinceMs_ = nowMs;
    } else if ((!armed_ || candidatePressed_ != stablePressed_) &&
               ((nowMs - candidateSinceMs_) >= kKeyDebounceMs)) {
        stablePressed_ = candidatePressed_;
        if (!stablePressed_) {
            if (!armed_) {
                armed_ = true;
                return KeyEvent::kNone;
            }
            if (pressing_) {
                const uint32_t heldMs = candidateSinceMs_ - pressStartMs_;
                const bool wasLong = longFired_;
                pressing_ = false;
                longFired_ = false;
                lastHoldMs_ = heldMs;
                if (!wasLong && (heldMs < kKeyShortMaxMs)) {
                    return KeyEvent::kShort;
                }
            }
            return KeyEvent::kNone;
        }
        if (armed_) {
            pressing_ = true;
            longFired_ = false;
            // 以按下沿作为计时起点，使 2500 ms 阈值与物理按住时长一致。
            pressStartMs_ = candidateSinceMs_;
        }
    }

    if (candidatePressed_ && pressing_ && !longFired_ &&
        ((nowMs - pressStartMs_) >= longPressMs_)) {
        longFired_ = true;
        lastHoldMs_ = nowMs - pressStartMs_;
        return KeyEvent::kLongHold;
    }
    return KeyEvent::kNone;
}

StandbyWakeAction StandbyWakeSm::confirmStandbyHold(uint32_t nowMs, bool longPress, bool senseHigh,
                                                    uint32_t timeoutMs) noexcept
{
    if (!active_) {
        if (!longPress) {
            return StandbyWakeAction::kNone;
        }
        active_ = true;
        startedMs_ = nowMs;
        streak_ = 0U;
        return StandbyWakeAction::kPress;
    }
    if (nowMs - startedMs_ >= timeoutMs) {
        active_ = false;
        return StandbyWakeAction::kTimeout;
    }
    // 在实际驱动 GPIO4 之后才采样，连续三轮读高才确认。
    streak_ = senseHigh ? streak_ + 1U : 0U;
    constexpr unsigned kHoldSamples = 3U;
    if (streak_ == kHoldSamples) {
        active_ = false;
        return StandbyWakeAction::kHeld;
    }
    return StandbyWakeAction::kNone;
}

bool ShutdownSm::request(ShutdownReason reason) noexcept
{
    if ((stage_ != ShutdownStage::kIdle) || (reason == ShutdownReason::kNone)) {
        return false;
    }
    stage_ = ShutdownStage::kAnnounce;
    reason_ = reason;
    lastReason_ = reason;
    stageEntered_ = false;
    cutFirstHigh_ = false;
    cutHigh_ = false;
    stageStartMs_ = 0U;
    cutToggleStartMs_ = 0U;
    return true;
}

ShutdownOutput ShutdownSm::step(uint32_t nowMs, bool saveDone, bool quiesceDone, bool senseHigh,
                                std::optional<bool> usbPresent, bool stageVisible,
                                bool cutReady) noexcept
{
    switch (stage_) {
    case ShutdownStage::kIdle:
        return ShutdownOutput{};
    case ShutdownStage::kAnnounce:
        if (!stageEntered_) {
            stageEntered_ = true;
            stageStartMs_ = nowMs;
            return ShutdownOutput{.stage = ShutdownStage::kAnnounce, .stageEntered = true};
        }
        if (!stageVisible) {
            return ShutdownOutput{.stage = ShutdownStage::kAnnounce};
        }
        stage_ = ShutdownStage::kSave;
        stageEntered_ = true;
        stageStartMs_ = nowMs;
        return ShutdownOutput{.stage = ShutdownStage::kSave, .stageEntered = true};
    case ShutdownStage::kSave: {
        const bool timedOut = !saveDone && ((nowMs - stageStartMs_) >= kShutdownSaveTimeoutMs);
        if (!stageVisible || (!saveDone && !timedOut)) {
            return ShutdownOutput{.stage = ShutdownStage::kSave};
        }
        stage_ = ShutdownStage::kQuiesce;
        stageEntered_ = true;
        stageStartMs_ = nowMs;
        return ShutdownOutput{
            .stage = ShutdownStage::kQuiesce,
            .stageEntered = true,
            .saveTimedOut = timedOut,
        };
    }
    case ShutdownStage::kQuiesce: {
        if (!stageVisible || !quiesceDone) {
            return ShutdownOutput{.stage = ShutdownStage::kQuiesce};
        }
        stage_ = ShutdownStage::kCutPower;
        stageEntered_ = true;
        stageStartMs_ = nowMs;
        cutToggleStartMs_ = nowMs;
        cutFirstHigh_ = true;
        cutHigh_ = true;
        cutUsbPresent_ = usbPresent.value_or(false);
        auto out = stepCutPower(nowMs, senseHigh, usbPresent, cutReady);
        out.stageEntered = true;
        return out;
    }
    case ShutdownStage::kCutPower:
        return stepCutPower(nowMs, senseHigh, usbPresent, cutReady);
    default:
        stage_ = ShutdownStage::kIdle;
        reason_ = ShutdownReason::kNone;
        return ShutdownOutput{};
    }
}

ShutdownOutput ShutdownSm::stepCutPower(uint32_t nowMs, bool senseHigh,
                                        std::optional<bool> usbPresent, bool cutReady) noexcept
{
    if ((nowMs - stageStartMs_) >= kShutdownCutTimeoutMs) {
        stage_ = ShutdownStage::kIdle;
        reason_ = ShutdownReason::kNone;
        stageEntered_ = false;
        cutHigh_ = false;
        return ShutdownOutput{.stage = ShutdownStage::kIdle, .cutTimedOut = true};
    }

    if (!cutReady || !usbPresent.has_value()) {
        cutFirstHigh_ = true;
        cutToggleStartMs_ = nowMs;
        cutHigh_ = false;
        return ShutdownOutput{.stage = ShutdownStage::kCutPower};
    }
    if (*usbPresent != cutUsbPresent_) {
        cutUsbPresent_ = *usbPresent;
        // 离开 USB 持续按压协议后，从实际进入本协议的时刻重新计首段。
        cutFirstHigh_ = true;
        cutToggleStartMs_ = nowMs;
    }

    if (*usbPresent) {
        // 有 USB 时持续拉高 GPIO4 直到 GPIO25 读到低（U3 关断），随后释放并请求重启进充电待机。
        if (!senseHigh) {
            cutHigh_ = false;
            return ShutdownOutput{.stage = ShutdownStage::kCutPower, .requestRestart = true};
        }
        cutHigh_ = true;
        return ShutdownOutput{.stage = ShutdownStage::kCutPower, .driveKeyHigh = true};
    }

    // 无 USB：首段高 2 s，随后低/高各 3.1 s 交替，低电平期采样 GPIO25。
    if (cutFirstHigh_) {
        if (!cutHigh_) {
            // 从未知样本或有 USB 低电平恢复为无 USB 时，自恢复时刻起算完整首段 2 s 高电平。
            cutHigh_ = true;
            cutToggleStartMs_ = nowMs;
        } else if ((nowMs - cutToggleStartMs_) >= kShutdownCutInitHighMs) {
            cutFirstHigh_ = false;
            cutHigh_ = false;
            cutToggleStartMs_ = nowMs;
        }
    } else if ((nowMs - cutToggleStartMs_) >= kShutdownCutToggleMs) {
        cutHigh_ = !cutHigh_;
        cutToggleStartMs_ = nowMs;
    }
    return ShutdownOutput{.stage = ShutdownStage::kCutPower, .driveKeyHigh = cutHigh_};
}

} // namespace app::board
