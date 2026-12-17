// GNSS 工作模式与 gnss.base 持久化绑定、轮询推进与命令处理（ADR-0014 §2.4-§2.6）。
// 线程：load*/save* 由启动期单线程或持锁读写；cmdMode()/pollWorkMode() 仅 kIo 任务；非 ISR。
// 堆：不使用。

#include "modules/gnss/GnssModule.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>

#include "AppContext.hpp"
#include "def/GnssSubDef.hpp"
#include "fw/Lock.hpp"
#include "modules/gnss/GnssBaseConfig.hpp"
#include "modules/gnss/GnssKeys.hpp"
#include "modules/gnss/GnssModulePrivate.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "rtos/EspStatus.hpp"

namespace app {
namespace {

/**
 * @brief 读 2 字节小端 u16。
 * @param in: 至少 2 字节的输入视图。
 * @retval val: 小端解码后的 uint16_t。
 */
uint16_t readU16Le(std::span<const uint8_t> in) noexcept
{
    constexpr unsigned kByteShift = 8U;
    return static_cast<uint16_t>(in[0U]) |
           static_cast<uint16_t>(static_cast<uint16_t>(in[1U]) << kByteShift);
}

/**
 * @brief 写 2 字节小端 u16。
 * @param v: 待编码 u16。
 * @param out: 目标字节切片（至少 2 字节）。
 */
void writeU16Le(uint16_t v, std::span<uint8_t> out) noexcept
{
    constexpr unsigned kByteShift = 8U;
    constexpr uint16_t kMask = 0xFFU;
    out[0U] = static_cast<uint8_t>(v & kMask);
    out[1U] = static_cast<uint8_t>((v >> kByteShift) & kMask);
}

/**
 * @brief 校验所有字段，只有整条记录有效时才返回基站配置。
 * @param bytes: 完整落盘记录。
 * @param[out] cfg: 解码目标。
 * @param[out] rtcmOverride: 是否启用显式 RTCM 表。
 * @retval true 整条记录合法。
 * @note 纯函数，调用方仅在成功后发布结果。
 */
bool decodeBaseRecord(std::span<const uint8_t> bytes, GnssBaseConfig &cfg,
                      bool &rtcmOverride) noexcept
{
    using gnss_store::BaseRecord;
    if (bytes.size() != sizeof(BaseRecord)) {
        return false;
    }
    std::array<uint8_t, sizeof(BaseRecord)> raw{};
    std::ranges::copy(bytes, raw.begin());
    const auto record = std::bit_cast<BaseRecord>(raw);
    // SmartBase 当前没有运行实现，沿用原启动加载范围。
    if (record.mode > static_cast<uint8_t>(WorkModeKind::kBase) ||
        record.baseType > static_cast<uint8_t>(BaseType::kFixed) ||
        (record.msm != GnssBaseConfig::kMsm4 && record.msm != GnssBaseConfig::kMsm7) ||
        record.rtcmOverride > 1U) {
        return false;
    }
    cfg.svyS = readU16Le(record.svyS);
    cfg.svyAccCm = readU16Le(record.svyAccCm);
    cfg.svyToS = readU16Le(record.svyToS);
    cfg.fixLatE9 = decodeI64Le(record.fixLat);
    cfg.fixLonE9 = decodeI64Le(record.fixLon);
    cfg.fixHeightMm = decodeI32Le(record.fixHeight);
    if (cfg.svyS < GnssBaseConfig::kMinSvyS || cfg.svyS > GnssBaseConfig::kMaxSvyS ||
        cfg.svyAccCm < GnssBaseConfig::kMinSvyAccCm ||
        cfg.svyAccCm > GnssBaseConfig::kMaxSvyAccCm ||
        cfg.svyToS < cfg.svyS + GnssBaseConfig::kMinSvyToMarginS ||
        cfg.svyToS > GnssBaseConfig::kMaxSvyToS || cfg.fixLatE9 < -GnssBaseConfig::kMaxLatE9 ||
        cfg.fixLatE9 > GnssBaseConfig::kMaxLatE9 || cfg.fixLonE9 < -GnssBaseConfig::kMaxLonE9 ||
        cfg.fixLonE9 > GnssBaseConfig::kMaxLonE9 ||
        cfg.fixHeightMm < GnssBaseConfig::kMinHeightMm ||
        cfg.fixHeightMm > GnssBaseConfig::kMaxHeightMm || !cfg.decodeRtcmOut(record.rtcmOut)) {
        return false;
    }
    // 模式及坐标来源均已校验范围。
    cfg.mode = static_cast<WorkModeKind>(record.mode);
    cfg.baseType = static_cast<BaseType>(record.baseType);
    cfg.msm = record.msm;
    rtcmOverride = record.rtcmOverride != 0U;
    return true;
}

/**
 * @brief 解析并校验 kSurvey 子包。
 * @param args: 子包载荷。
 * @param[out] cfg: 待更新配置。
 * @retval true: 参数合法；false: 非法。
 */
bool decodeBaseSurveyPatch(std::span<const uint8_t> args, GnssBaseConfig &cfg) noexcept
{
    constexpr size_t kSurveyBytes = 8U;
    if ((args.size() != kSurveyBytes) || (args[1U] != static_cast<uint8_t>(BaseType::kSurvey))) {
        return false;
    }
    const uint16_t svyS = readU16Le(args.subspan(2U, 2U));
    const uint16_t accCm = readU16Le(args.subspan(4U, 2U));
    const uint16_t toS = readU16Le(args.subspan(6U, 2U));
    if ((svyS < GnssBaseConfig::kMinSvyS) || (svyS > GnssBaseConfig::kMaxSvyS) ||
        (accCm < GnssBaseConfig::kMinSvyAccCm) || (accCm > GnssBaseConfig::kMaxSvyAccCm) ||
        (toS < (svyS + GnssBaseConfig::kMinSvyToMarginS)) || (toS > GnssBaseConfig::kMaxSvyToS)) {
        return false;
    }
    cfg.baseType = BaseType::kSurvey;
    cfg.svyS = svyS;
    cfg.svyAccCm = accCm;
    cfg.svyToS = toS;
    return true;
}

/**
 * @brief 解析并校验 kFixed 子包。
 * @param args: 子包载荷。
 * @param[out] cfg: 待更新配置。
 * @retval true: 参数合法；false: 非法。
 */
bool decodeBaseFixedPatch(std::span<const uint8_t> args, GnssBaseConfig &cfg) noexcept
{
    constexpr size_t kFixedBytes = 22U;
    if ((args.size() != kFixedBytes) || (args[1U] != static_cast<uint8_t>(BaseType::kFixed))) {
        return false;
    }
    const int64_t lat = decodeI64Le(args.subspan(2U, GnssBaseConfig::kFixCoordBlobBytes));
    const int64_t lon = decodeI64Le(args.subspan(10U, GnssBaseConfig::kFixCoordBlobBytes));
    const int32_t hMm = decodeI32Le(args.subspan(18U, GnssBaseConfig::kFixHeightBlobBytes));
    if ((lat < -GnssBaseConfig::kMaxLatE9) || (lat > GnssBaseConfig::kMaxLatE9) ||
        (lon < -GnssBaseConfig::kMaxLonE9) || (lon > GnssBaseConfig::kMaxLonE9) ||
        (hMm < GnssBaseConfig::kMinHeightMm) || (hMm > GnssBaseConfig::kMaxHeightMm)) {
        return false;
    }
    cfg.baseType = BaseType::kFixed;
    cfg.fixLatE9 = lat;
    cfg.fixLonE9 = lon;
    cfg.fixHeightMm = hMm;
    return true;
}

/**
 * @brief 解析并校验 kRtcm 子包。
 * @param args: 子包载荷。
 * @param[out] cfg: 待更新配置。
 * @retval true: 参数合法；false: 非法。
 */
bool decodeBaseRtcmPatch(std::span<const uint8_t> args, GnssBaseConfig &cfg) noexcept
{
    constexpr size_t kRtcmBytes = 2U + ::gnss::kBaseRtcmCount;
    if ((args.size() != kRtcmBytes) ||
        ((args[1U] != GnssBaseConfig::kMsm4) && (args[1U] != GnssBaseConfig::kMsm7))) {
        return false;
    }
    for (size_t i = 0U; i < ::gnss::kBaseRtcmCount; ++i) {
        if (!GnssBaseConfig::isValidRateCode(static_cast<int8_t>(args[2U + i]))) {
            return false;
        }
    }
    cfg.msm = args[1U];
    for (size_t i = 0U; i < ::gnss::kBaseRtcmCount; ++i) {
        cfg.rtcmOut[i] = static_cast<int8_t>(args[2U + i]);
    }
    return true;
}

/**
 * @brief 解析并校验 kSetBase 子包参数到 cfg。
 * @param cmd: 待解码命令（verb == kSetBase）。
 * @param[in,out] cfg: 待更新的配置副本。
 * @retval true: 参数长度与范围合法；false: 非法参数。
 */
bool decodeBasePatch(const fw::Command &cmd, GnssBaseConfig &cfg) noexcept
{
    if (cmd.argLen == 0U || cmd.argLen > cmd.args.size()) {
        return false;
    }
    const auto args = std::span{cmd.args}.first(cmd.argLen);
    switch (static_cast<BasePatchKind>(args[0U])) {
    case BasePatchKind::kMode:
        if ((args.size() != 2U) || (args[1U] > static_cast<uint8_t>(WorkModeKind::kBase))) {
            return false;
        }
        cfg.mode = static_cast<WorkModeKind>(args[1U]);
        return true;
    case BasePatchKind::kSurvey:
        return decodeBaseSurveyPatch(args, cfg);
    case BasePatchKind::kFixed:
        return decodeBaseFixedPatch(args, cfg);
    case BasePatchKind::kRtcm:
        return decodeBaseRtcmPatch(args, cfg);
    default:
        return false;
    }
}

/** @brief 仅在 GnssModule 初始化后加自旋锁（早于 data.init() 的单线程期直接访问）。 */
struct OptionalMuxGuard {
    /**
     * @brief 按需对共享自旋锁上锁。
     * @param mux: DataCenter 自旋锁。
     * @param locked: true 时持锁。
     */
    explicit OptionalMuxGuard(portMUX_TYPE &mux, bool locked) noexcept
        : lock_(locked ? rtos::spinLockOps(mux) : fw::LockOps{})
    {
        if (lock_.lock != nullptr) {
            lock_.lock(lock_.ctx);
        }
    }
    /** @brief 若构造时持锁则在析构时释放。 */
    ~OptionalMuxGuard() noexcept
    {
        if (lock_.unlock != nullptr) {
            lock_.unlock(lock_.ctx);
        }
    }
    OptionalMuxGuard(const OptionalMuxGuard &) = delete;
    OptionalMuxGuard &operator=(const OptionalMuxGuard &) = delete;

private:
    fw::LockOps lock_{};
};

} // namespace

/**
 * @brief 跨任务安全读取 gnss.base 完整配置副本。
 * @retval cfg: 当前生效或默认的 gnss.base 配置。
 */
GnssBaseConfig GnssModule::readBaseConfig() noexcept
{
    const OptionalMuxGuard guard(app::data::DataCenter::sharedMux(), initialized_);
    return base_cfg_.has_value() ? *base_cfg_ : GnssBaseConfig::defaults();
}

void GnssModule::writeBaseConfig(const GnssBaseConfig &cfg, bool rtcmOverride) noexcept
{
    const OptionalMuxGuard guard(app::data::DataCenter::sharedMux(), initialized_);
    base_cfg_ = cfg;
    base_rtcm_override_ = rtcmOverride;
}

bool gnss_store::validBaseRecord(std::span<const uint8_t> bytes) noexcept
{
    GnssBaseConfig cfg{};
    bool rtcmOverride = false;
    return decodeBaseRecord(bytes, cfg, rtcmOverride);
}

fw::Result GnssModule::loadBaseRecord(void *, std::span<const uint8_t> in) noexcept
{
    GnssBaseConfig cfg{};
    bool rtcmOverride = false;
    if (!decodeBaseRecord(in, cfg, rtcmOverride)) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.writeBaseConfig(cfg, rtcmOverride);
    return fw::Result::kOk;
}

fw::Result GnssModule::saveBaseConfig(const GnssBaseConfig &cfg, bool rtcmOverride) noexcept
{
    gnss_store::BaseRecord record{};
    record.mode = static_cast<uint8_t>(cfg.mode);
    record.baseType = static_cast<uint8_t>(cfg.baseType);
    record.msm = cfg.msm;
    record.rtcmOverride = rtcmOverride ? 1U : 0U;
    writeU16Le(cfg.svyS, record.svyS);
    writeU16Le(cfg.svyAccCm, record.svyAccCm);
    writeU16Le(cfg.svyToS, record.svyToS);
    encodeI64Le(cfg.fixLatE9, record.fixLat);
    encodeI64Le(cfg.fixLonE9, record.fixLon);
    encodeI32Le(cfg.fixHeightMm, record.fixHeight);
    size_t len = 0U;
    if (!cfg.encodeRtcmOut(record.rtcmOut, len)) {
        return fw::Result::kInvalidArg;
    }
    const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(record)>>(record);
    return store::writeBlob(gnss_store::kBaseRecordKey, bytes) == ESP_OK ? fw::Result::kOk
                                                                         : fw::Result::kIoError;
}

/**
 * @brief 在 kIo 任务内整条提交基站配置，成功后更新快照。
 * @param cmd: kSetBase 子包指令。
 * @param[out] result: 执行结果。
 */
void GnssModule::cmdSetBase(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    GnssBaseConfig next{};
    bool curRtcmOverride = false;
    {
        // 启动期单线程加载后，仅 kIo 写入 base_cfg_ / base_rtcm_override_；此处加锁与写侧保持对称。
        const OptionalMuxGuard guard(app::data::DataCenter::sharedMux(), initialized_);
        next = base_cfg_.has_value() ? *base_cfg_ : GnssBaseConfig::defaults();
        curRtcmOverride = base_rtcm_override_;
    }
    if (!decodeBasePatch(cmd, next)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const auto kind = static_cast<BasePatchKind>(cmd.args[0U]);
    const bool rtcmOverride = curRtcmOverride || kind == BasePatchKind::kRtcm;
    result.status = saveBaseConfig(next, rtcmOverride);
    if (fw::isOk(result.status)) {
        writeBaseConfig(next, rtcmOverride);
    }
}

/**
 * @brief 处理 GnssSubVerb::kMode（工作模式切换）命令。
 * @param cmd: 指令载荷（args[0]=目标模式，args[1]=是否自动保存）。
 * @param nowMs: 当前单调时间（ms）。
 * @param result: 受理结果及 WorkMode 序号。
 */
void GnssModule::cmdMode(const fw::Command &cmd, uint32_t nowMs, fw::CommandResult &result) noexcept
{
    constexpr size_t kModeArgBytes = 2U;
    if ((cmd.argLen != kModeArgBytes) || !work_mode_.has_value()) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    if (cmd.args[0U] == static_cast<uint8_t>(WorkModeKind::kSmartBase)) {
        result.status = fw::Result::kNotSupported;
        return;
    }
    if (cmd.args[0U] > static_cast<uint8_t>(WorkModeKind::kBase)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    auto &wm = *work_mode_;
    if (pending_apply_ != PendingApply::kNone) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto target = static_cast<WorkModeKind>(cmd.args[0U]);
    const bool saveOnSuccess = cmd.args[1U] != 0U;
    wm.requestMode(target, saveOnSuccess);
    pollWorkMode(nowMs);
    result.detail = std::bit_cast<int32_t>(wm.status().seq);
    result.status = fw::Result::kOk;
}

GnssBaseConfig GnssModule::catalogBaseConfig() noexcept
{
    constexpr uint32_t kMsPerSecond = 1000U;
    GnssBaseConfig cfg{};
    bool rtcmOverride = false;
    {
        // 与 writeBaseConfig 对称加锁，原子读取基站配置和覆盖标志。
        const OptionalMuxGuard guard(app::data::DataCenter::sharedMux(), initialized_);
        cfg = base_cfg_.has_value() ? *base_cfg_ : GnssBaseConfig::defaults();
        rtcmOverride = base_rtcm_override_;
    }
    const auto model = controller().detected().probe.model;
    const auto catalog = data::outputCatalog(model);
    const bool hasRtcm = std::ranges::any_of(
        catalog, [](const auto &desc) { return desc.cls == ::gnss::MsgClass::kRtcm; });
    if (!hasRtcm) {
        return cfg; // 保留其余驱动的既有基站定义。
    }
    for (size_t slot = 0U; slot < ::gnss::kBaseRtcmIds.size(); ++slot) {
        const auto *desc = ::gnss::findMsg(catalog, ::gnss::kBaseRtcmIds[slot]);
        if (desc == nullptr) {
            cfg.rtcmOut[slot] = 0;
        } else if (out_cfg_.period(desc->id).has_value() ||
                   (!rtcmOverride && cfg.msm == GnssBaseConfig::kMsm4)) {
            const uint32_t period =
                data::resolveOutputPeriod(out_cfg_, *desc, model, ensureRoverCfg().rateHz);
            // RTCM 取值域均为 0 或 1..10 整秒，负数是既有基站配置的秒编码。
            cfg.rtcmOut[slot] = static_cast<int8_t>(-static_cast<int32_t>(period / kMsPerSecond));
        }
    }
    return cfg;
}

/**
 * @brief 驱动工作模式状态机并发布 gnssWorkMode 快照及 SAVECONFIG 请求。
 * @param nowMs: 当前单调时间（ms）。
 */
void GnssModule::pollWorkMode(uint32_t nowMs) noexcept
{
    if (!work_mode_.has_value() || pending_apply_ != PendingApply::kNone) {
        return;
    }
    auto &wm = *work_mode_;
    // 启动波特率对齐与随后的模块保存未完成前先让出控制器，避免 modeStep 与之交叠。
    if (boot_baud_pending_ || boot_baud_in_flight_ || boot_baud_save_in_flight_) {
        return;
    }
    const auto cfgSnapshot = catalogBaseConfig();
    const auto &rover = ensureRoverCfg();
    bool needSave = false;
    uint16_t hAccCm = parser().fix().hAccCm;
    const auto bestAccMm = best_pos_acc_mm_;
    if (bestAccMm.has_value()) {
        constexpr uint32_t kMmPerCm = 10U;
        // 向上取整，毫米值高于整厘米门限时不会提前通过 survey-in。
        const uint32_t cm = (*bestAccMm + kMmPerCm - 1U) / kMmPerCm;
        constexpr uint32_t kMaxValidCm = ::gnss::kU16Unknown - 1U;
        hAccCm = static_cast<uint16_t>(std::min(cm, kMaxValidCm)); // 已限制到有效值范围。
    }
    const bool forwarding = wm.shouldForwardRtcm();
    const bool changed = wm.poll(controller(), cfgSnapshot, rover.port, rover.rateHz,
                                 rover.useConfiguredPort, hAccCm, nowMs, needSave);
    if (wm.inFlight() && controller().state() == ::gnss::State::kMaintenance) {
        active_maintenance_ = ::gnss::Maintenance::kMode;
    }
    if (needSave) {
        requestReceiverSave();
    }
    if (changed) {
        ctx().data.gnssWorkMode.write(wm.status());
    }
    if (forwarding != wm.shouldForwardRtcm()) {
        if (wm.shouldForwardRtcm()) {
            publishStatus(nowMs, cfgSnapshot.toPeriodsMs());
        } else {
            publishStatus(nowMs);
        }
    }
    if (wm.inFlight() && controller().state() == ::gnss::State::kMaintenance) {
        pollController(nowMs);
    }
}

} // namespace app
