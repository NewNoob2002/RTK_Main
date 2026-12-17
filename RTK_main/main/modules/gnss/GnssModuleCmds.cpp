// GNSS 模块命令侧：应用层指令解析（探测/复位/频率/输出/透传）与异步执行（ADR-0010 §2.7）。
// 线程：init() 启动前单线程；start()/wait()/poll()/onCommand 仅 kIo 任务；keys/load/save 由 storage 与 kIo 调用。
// 均非 ISR；不分配堆。实时路径只用 GnssTrace；文本诊断经 FW_LOG*（ADR-0009 §2.12）：状态变化 I，逐帧/逐句 D。

#include "modules/gnss/GnssModule.hpp"
#include "modules/gnss/GnssModulePrivate.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/task.h"

#include "AppContext.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "board/BoardProfile.hpp"
#include "def/GnssDef.hpp"
#include "def/GnssSubDef.hpp"
#include "demux/decoders/Nmea.hpp"
#include "demux/decoders/Rtcm3.hpp"
#include "demux/decoders/UnicoreHash.hpp"
#include "fw/Status.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "gnss/Receiver.hpp"
#include "modules/gnss/GnssKeys.hpp"
#include "modules/gnss/GnssConsoleValue.hpp"
#include "modules/storage/StorageModule.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "rtos/EspStatus.hpp"

namespace app {

using detail::isValidRateHz;

namespace {

/**
 * @brief 判断控制器是否处于配置/输出/读回瞬态（此时不可直写 NVS，须返回 kBusy）。
 * @param state: 控制器当前状态。
 * @retval true 处于瞬态。
 */
[[nodiscard]] bool isTransientApplyState(::gnss::State state) noexcept
{
    return (state == ::gnss::State::kConfiguring) || (state == ::gnss::State::kOutput) ||
           (state == ::gnss::State::kReadback);
}

} // namespace

/**
 * @brief 分派常规 GNSS 命令与扩展子命令（已在 kRunning 或允许状态下）。
 * @param cmd: 待执行指令。
 * @param nowMs: 当前时间。
 * @param result: 命令执行结果。
 */
void GnssModule::dispatchStandardCmd(const fw::Command &cmd, uint32_t nowMs,
                                     fw::CommandResult &result) noexcept
{
    switch (static_cast<GnssVerb>(cmd.verb)) {
    case GnssVerb::kProbe:
        if (cmd.argLen != 0U) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
        cmdProbe(nowMs, result);
        return;
    case GnssVerb::kReset:
        if (cmd.argLen != 0U) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
        cmdReset(nowMs, result);
        return;
    case GnssVerb::kSetRate:
        cmdSetRate(cmd, nowMs, result);
        return;
    case GnssVerb::kSend:
        sendRaw(cmd, result);
        return;
    default:
        break;
    }
    if (static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kSetOut) {
        cmdSetOut(cmd, nowMs, result);
        return;
    }
    if (static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kReadback) {
        startReadback(nowMs, result);
        return;
    }
    result.status = fw::Result::kNotSupported;
}

// 三组命令字共用 cmd.verb 一个字节，onCommand 先按维护命令分流；编号重叠会把别的命令当成维护命令。
static_assert(static_cast<uint8_t>(GnssSubVerb::kMode) >
                  static_cast<uint8_t>(GnssMaintenanceVerb::kBaud),
              "GnssSubVerb::kMode must not overlap GnssMaintenanceVerb");
static_assert(static_cast<uint8_t>(GnssSubVerb::kSetBase) >
                  static_cast<uint8_t>(GnssMaintenanceVerb::kBaud),
              "GnssSubVerb::kSetBase must not overlap GnssMaintenanceVerb");
static_assert(static_cast<uint8_t>(GnssSubVerb::kSetBase) >
                  static_cast<uint8_t>(GnssSubVerb::kMode),
              "GnssSubVerb::kSetBase must follow GnssSubVerb::kMode");
static_assert(static_cast<uint8_t>(GnssSubVerb::kReadback) <
                  static_cast<uint8_t>(GnssMaintenanceVerb::kSave),
              "GnssSubVerb::kReadback must not overlap GnssMaintenanceVerb");

/** @brief 序列空闲后派发维护、模式与常规命令。 @param cmd: 请求。 @param nowMs: 当前单调时间（ms）。 @param restart: 是否为探测/复位命令。 @param[out] result: 受理结果。 */
void GnssModule::dispatchIdleCmd(const fw::Command &cmd, uint32_t nowMs, bool restart,
                                 fw::CommandResult &result) noexcept
{
    if (static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kApplyPpp) {
        cmdApplyPpp(cmd, result);
        return;
    }
    if (static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kApplySatTrack) {
        cmdApplySatTrack(cmd, result);
        return;
    }
    const auto maintenanceVerb = static_cast<GnssMaintenanceVerb>(cmd.verb);
    if (maintenanceVerb == GnssMaintenanceVerb::kSave ||
        maintenanceVerb == GnssMaintenanceVerb::kFactoryReset ||
        maintenanceVerb == GnssMaintenanceVerb::kBaud) {
        cmdMaintenance(cmd, nowMs, result);
        return;
    }
    if (static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kMode) {
        cmdMode(cmd, nowMs, result);
        return;
    }
    if (static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kSetBase) {
        cmdSetBase(cmd, result);
        return;
    }
    if (restart && (applyTicketSeq_ != 0U || maintenanceTicketSeq_ != 0U)) {
        dispatchStandardCmd(cmd, nowMs, result);
        return;
    }
    const bool allowDuringSave = active_maintenance_ == ::gnss::Maintenance::kSave &&
                                 (static_cast<GnssVerb>(cmd.verb) == GnssVerb::kSetRate ||
                                  static_cast<GnssSubVerb>(cmd.verb) == GnssSubVerb::kSetOut);
    if (baud_deferred_ ||
        (controller().state() == ::gnss::State::kMaintenance && !allowDuringSave)) {
        result.status = fw::Result::kBusy;
        return;
    }
    dispatchStandardCmd(cmd, nowMs, result);
}

/** @brief 派发 kIo 命令，PPP/星座序列运行期间独占串口（允许 kProbe/kReset 打断）。 @param cmd: 请求。 @param[out] result: 受理结果。 */
void GnssModule::onCommand(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (!initialized_) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    if (cmd.verb == kGnssSaveFenceVerb) {
        result.status = cmd.argLen == 0U ? fw::Result::kOk : fw::Result::kInvalidArg;
        return;
    }
    const uint32_t now = rtos::nowMs();
    const auto subVerb = static_cast<GnssSubVerb>(cmd.verb);
    if (subVerb >= GnssSubVerb::kApplyRate && subVerb <= GnssSubVerb::kSaveReceiver) {
        cmdSetting(cmd, now, result);
        return;
    }
    if (subVerb == GnssSubVerb::kApplyCfgGroup) {
        cmdApplyCfgGroup(cmd, now, result);
        return;
    }
    if (subVerb == GnssSubVerb::kSetGgaGate) {
        cmdApplyGgaGate(cmd, result);
        return;
    }
    const auto verb = static_cast<GnssVerb>(cmd.verb);
    const bool restart = verb == GnssVerb::kProbe || verb == GnssVerb::kReset;
    if (ppp_seq_.active() || sat_seq_.active()) {
        if (restart) {
            dispatchStandardCmd(cmd, now, result);
        } else {
            result.status = fw::Result::kBusy;
        }
        return;
    }
    dispatchIdleCmd(cmd, now, restart, result);
}

void GnssModule::cmdSetting(const fw::Command &cmd, uint32_t nowMs,
                            fw::CommandResult &result) noexcept
{
    const auto verb = static_cast<GnssSubVerb>(cmd.verb);
    if (verb == GnssSubVerb::kApplyGgaGate) {
        cmdApplyGgaGate(cmd, result);
        return;
    }
    if (ppp_seq_.active() || sat_seq_.active() || baud_deferred_ ||
        pending_apply_ != PendingApply::kNone) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto st = controller().state();
    if (verb == GnssSubVerb::kSaveReceiver) {
        if (st != ::gnss::State::kRunning) {
            result.status = fw::Result::kBusy;
            return;
        }
        cmdMaintenance(cmd, nowMs, result);
        return;
    }
    if ((st == ::gnss::State::kMaintenance) &&
        (active_maintenance_ != ::gnss::Maintenance::kSave)) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto model = controller().detected().probe.model;
    if (verb == GnssSubVerb::kApplyRate) {
        if (model != ::gnss::Model::kUnknown) {
            const auto rates = controller().receiver().navRatesHz(model);
            if (cmd.argLen != 1U || std::ranges::find(rates, cmd.args[0]) == rates.end()) {
                result.status = fw::Result::kInvalidArg;
                return;
            }
        }
        cmdSetRate(cmd, nowMs, result);
    } else {
        cmdPatchOutput(cmd, nowMs, result);
    }
    if (fw::isOk(result.status) && pending_apply_ != PendingApply::kNone) {
        applyTicketSeq_ = cmd.seq;
        result.detail = fw::kDetailDeferred;
    }
}

/** @brief 校验并提交单条目录覆盖。 @param cmd: ID 与周期。 @param nowMs: 当前时间。 @param[out] result: 执行结果。 */
void GnssModule::cmdPatchOutput(const fw::Command &cmd, uint32_t nowMs,
                                fw::CommandResult &result) noexcept
{
    if (cmd.argLen != kOutputPatchBytes) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const auto id = static_cast<uint16_t>(cmd.args[0] | (static_cast<uint16_t>(cmd.args[1]) << 8U));
    uint32_t period = 0U;
    for (size_t i = 2U; i < kOutputPatchBytes; ++i) {
        period |= static_cast<uint32_t>(cmd.args[i]) << (8U * (i - 2U));
    }
    const auto model = controller().detected().probe.model;
    const auto *desc = ::gnss::findMsg(controller().receiver().catalog(model), id);
    if (desc == nullptr) {
        result.status = fw::Result::kNotSupported;
        return;
    }
    if (period != data::kUseOutputDefault &&
        !data::allowsOutputPeriod(*desc, model, ensureRoverCfg().rateHz, period)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    auto next = out_cfg_;
    result.status = next.set(id, period);
    if (fw::isOk(result.status)) {
        applyOutputConfig(next, nowMs, result);
    }
}

void GnssModule::completeSetting(uint32_t &seq, fw::Result status, int32_t detail) noexcept
{
    if (seq != 0U && ctx().ioExecutor != nullptr) {
        ctx().ioExecutor->complete(seq, {.seq = seq, .status = status, .detail = detail});
    }
    seq = 0U;
}

void GnssModule::abortPendingSettings() noexcept
{
    if (pending_apply_ != PendingApply::kNone) {
        restorePendingApply();
        controller().setOutputPlan(makePlan());
    }
    completeSetting(applyTicketSeq_, fw::Result::kInvalidState);
    completeSetting(maintenanceTicketSeq_, fw::Result::kInvalidState);
    maintenanceTicketTarget_ = 0U;
    if (ppp_seq_.active()) {
        ppp_seq_ = {};
    }
    completeSetting(ppp_ticket_seq_, fw::Result::kInvalidState);
    if (sat_seq_.active()) {
        sat_seq_ = {};
    }
    sat_rollback_in_flight_ = false;
    sat_replay_forced_gps_ = false;
    completeSetting(sat_ticket_seq_, fw::Result::kInvalidState);
}

void GnssModule::cmdProbe(uint32_t nowMs, fw::CommandResult &result) noexcept
{
    abortPendingSettings();
    // 人工重探：清空最近定位，避免旧定位在重探期间被当成当前值发布。
    manual_reprobe_ = true;
    resetFix();
    controller().requestReprobe(nowMs);
    pollController(nowMs);
    publishStatus(nowMs);
    result.status = fw::Result::kOk;
}

void GnssModule::cmdReset(uint32_t nowMs, fw::CommandResult &result) noexcept
{
    abortPendingSettings();
    // 人工复位：先清空定位再停/启控制器，重配流程由控制器自己推进。
    manual_reprobe_ = true;
    resetFix();
    controller().stop(nowMs);
    pollController(nowMs);
    controller().start(nowMs);
    pollController(nowMs);
    publishStatus(nowMs);
    result.status = fw::Result::kOk;
}

void GnssModule::cmdSetRate(const fw::Command &cmd, uint32_t nowMs,
                            fw::CommandResult &result) noexcept
{
    if ((cmd.argLen != 1U) || !isValidRateHz(cmd.args[0])) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    // 上一次变更尚未判定时拒绝：否则 pending_prev_* 会被暂存值覆盖，回滚到的不是 NVS 中的旧值。
    if (pending_apply_ != PendingApply::kNone) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto st = controller().state();
    if (isTransientApplyState(st)) {
        result.status = fw::Result::kBusy;
        return;
    }
    if (st != ::gnss::State::kRunning && st != ::gnss::State::kMaintenance) {
        // 与 kSetOut 一致：kOff/kPowerUp/kProbing/kFailed 无运行中接收机，直接落盘，下次配置按新频率执行。
        auto &rover = ensureRoverCfg();
        result.status = saveUserConfig(cmd.args[0], rover.gsv, out_cfg_, gga_gate_cfg_);
        if (!fw::isOk(result.status)) {
            return;
        }
        const bool changed = rover.rateHz != cmd.args[0];
        rover.rateHz = cmd.args[0];
        controller().setOutputPlan(makePlan());
        last_apply_ = GnssApply::kOk;
        ++apply_seq_;
        publishStatus(nowMs);
        if (changed) {
            ctx().storage.cfgChanged(settings::CfgGroup::kGnss, settings::cfgCaller(cmd));
        }
        ctx().data.configRev.fetch_add(1U, std::memory_order_release);
        result.status = fw::Result::kOk;
        return;
    }
    // 两阶段提交（ADR-0012 §2.4）：先暂存并重配，成功后才写 NVS；失败由 tickPendingApply 回滚。
    rate_caller_ = settings::cfgCaller(cmd);
    pending_has_if_rev_ = false;
    pending_if_rev_ = 0U;
    pending_prev_rate_ = ensureRoverCfg().rateHz;
    ensureRoverCfg().rateHz = cmd.args[0];
    pending_apply_ = PendingApply::kRate;
    apply_deferred_ = controller().state() == ::gnss::State::kMaintenance;
    if (!apply_deferred_) {
        beginPendingApply(nowMs);
    }
    result.status = fw::Result::kOk;
}

void GnssModule::cmdSetOut(const fw::Command &cmd, uint32_t nowMs,
                           fw::CommandResult &result) noexcept
{
    data::GnssOutConfig next{};
    if (cmd.argLen > cmd.args.size() ||
        !fw::isOk(data::GnssOutConfig::decode(std::span<const uint8_t>{cmd.args}.first(cmd.argLen),
                                              next))) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    applyOutputConfig(next, nowMs, result);
}

void GnssModule::applyOutputConfig(const data::GnssOutConfig &next, uint32_t nowMs,
                                   fw::CommandResult &result) noexcept
{
    if (pending_apply_ != PendingApply::kNone) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto st = controller().state();
    if (isTransientApplyState(st)) {
        result.status = fw::Result::kBusy;
        return;
    }
    if (work_mode_.has_value() && work_mode_->isBaseActive() && !work_mode_->shouldForwardRtcm()) {
        const auto catalog = controller().receiver().catalog(controller().detected().probe.model);
        if (std::ranges::any_of(catalog, [&](const auto &desc) {
                return desc.cls == ::gnss::MsgClass::kRtcm &&
                       out_cfg_.period(desc.id) != next.period(desc.id);
            })) {
            result.status = fw::Result::kBusy; // 自测期间保持其启动配置。
            return;
        }
    }
    if (st != ::gnss::State::kRunning && st != ::gnss::State::kMaintenance) {
        // 此阶段没有可下发的接收机，提交后更新下次配置所用的输出表。
        const auto &rover = ensureRoverCfg();
        result.status = saveUserConfig(rover.rateHz, rover.gsv, next, gga_gate_cfg_);
        if (!fw::isOk(result.status)) {
            return;
        }
        out_cfg_ = next;
        ctx().data.gnssOutCfg.write(out_cfg_);
        controller().setOutputPlan(makePlan());
        last_apply_ = GnssApply::kOk;
        ++apply_seq_;
        publishStatus(nowMs);
        ctx().data.configRev.fetch_add(1U, std::memory_order_release);
        return;
    }
    out_cfg_ = next;
    pending_apply_ = PendingApply::kOut;
    apply_deferred_ = controller().state() == ::gnss::State::kMaintenance;
    if (!apply_deferred_) {
        beginPendingApply(nowMs);
    }
    result.status = fw::Result::kOk;
}

void GnssModule::sendRaw(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    const auto st = controller().state();
    if ((st != ::gnss::State::kRunning) && (st != ::gnss::State::kFailed)) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    if ((cmd.argLen == 0U) || (cmd.argLen > cmd.args.size())) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    // 按字符查看命令字节。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto *command = reinterpret_cast<const char *>(cmd.args.data());
    const std::string_view text{command, cmd.argLen};
    if (text.find_first_of("\r\n") != std::string_view::npos ||
        text.find('\0') != std::string_view::npos ||
        detail::changesConnectedGnssBaud(text, board::gnssReceiverPort())) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    std::array<char, fw::kCommandArgBytes + 2U> line{};
    // argLen 已检查不超过固定 args；size_t 足以表示它。
    const auto len = static_cast<size_t>(cmd.argLen);
    std::memcpy(line.data(), cmd.args.data(), len);
    line[len] = '\r';
    line[len + 1U] = '\n';
    // Kconfig UART 号限制为 0..2。
    const auto port = static_cast<uart_port_t>(CONFIG_RTK_GNSS_UART_NUM);
    const int written = uart_write_bytes(port, line.data(), len + 2U);
    if (written < 0) {
        result.status = fw::Result::kIoError;
        return;
    }
    // 驱动返回非负写入字节数，最大为 line.size()，uint32_t 足以表示。
    uart_tx_bytes_ += static_cast<uint32_t>(written);
    result.status = fw::Result::kOk;
}

bool GnssModule::ggaAllowed() const noexcept
{
    return (context_ != nullptr) ? context_->data.ggaAllowed() : true;
}

bool GnssModule::decodeGgaGateChange(const fw::Command &cmd,
                                     ::gnss::GgaGateConfig &next) const noexcept
{
    constexpr uint8_t kValidFlags = kGgaGateFlagEnabled | kGgaGateFlagMinSats;
    if ((cmd.argLen != kGgaGateCmdArgLen) || (cmd.args[0] == 0U) ||
        ((cmd.args[0] & ~kValidFlags) != 0U)) {
        return false;
    }
    next = gga_gate_cfg_;
    if ((cmd.args[0] & kGgaGateFlagEnabled) != 0U) {
        if (cmd.args[1] > 1U) {
            return false;
        }
        next.enabled = (cmd.args[1] != 0U);
    }
    if ((cmd.args[0] & kGgaGateFlagMinSats) != 0U) {
        if (cmd.args[2] > ::gnss::GgaGateConfig::kMaxMinSats) {
            return false;
        }
        next.minSats = cmd.args[2];
    }
    return true;
}

void GnssModule::cmdApplyGgaGate(const fw::Command &cmd, fw::CommandResult &result) noexcept
{
    if (!ctx().bootConfig.userNvsReady || ctx().bootConfig.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    // rate / out 正在试配时，整条记录只能由其完成路径提交。
    if (pending_apply_ != PendingApply::kNone) {
        result.status = fw::Result::kBusy;
        return;
    }
    ::gnss::GgaGateConfig next{};
    if (!gga_gate_.has_value() || !decodeGgaGateChange(cmd, next)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    auto gate = *gga_gate_;
    if (!gate.setConfig(next)) {
        result.status = fw::Result::kInvalidArg;
        return;
    }
    const auto &rover = ensureRoverCfg();
    result.status = saveUserConfig(rover.rateHz, rover.gsv, out_cfg_, next);
    if (!fw::isOk(result.status)) {
        return;
    }
    const bool changed = gga_gate_cfg_.minSats != next.minSats;
    gga_gate_cfg_ = next;
    gga_gate_ = gate;
    publishGgaGateStatus();
    if (changed) {
        ctx().storage.cfgChanged(settings::CfgGroup::kGnss, settings::cfgCaller(cmd));
    }
    ctx().data.configRev.fetch_add(1U, std::memory_order_release);
}

void GnssModule::cmdApplyCfgGroup(const fw::Command &cmd, uint32_t nowMs,
                                  fw::CommandResult &result) noexcept
{
    if (!ctx().bootConfig.userNvsReady || ctx().bootConfig.safeDefaults) {
        result.status = fw::Result::kInvalidState;
        return;
    }
    if (ppp_seq_.active() || sat_seq_.active() || baud_deferred_ ||
        pending_apply_ != PendingApply::kNone) {
        result.status = fw::Result::kBusy;
        return;
    }
    const auto st = controller().state();
    if (isTransientApplyState(st) ||
        (st == ::gnss::State::kMaintenance && active_maintenance_ != ::gnss::Maintenance::kSave)) {
        result.status = fw::Result::kBusy;
        return;
    }
    uint8_t nextRate = 0U;
    ::gnss::GgaGateConfig nextGate{};
    const auto validation = validateCfgGroup(cmd, nextRate, nextGate);
    if (!fw::isOk(validation)) {
        result.status = validation;
        return;
    }
    // 复检 kLink 随作业传入的期望 cfg_rev，避免排队期间并发写入绕过版本冲突。
    if (cmd.argLen == kApplyCfgGroupIfRevArgBytes) {
        uint32_t expectedRev = 0U;
        std::memcpy(&expectedRev, &cmd.args[kApplyCfgGroupArgBytes], sizeof(expectedRev));
        if (expectedRev != ctx().storage.cfgRev()) {
            result.status = fw::Result::kInvalidState;
            result.detail = kCfgConflictDetail;
            return;
        }
    }
    const auto &rover = ensureRoverCfg();
    const bool rateChanged = nextRate != rover.rateHz;
    const bool gateChanged =
        nextGate.enabled != gga_gate_cfg_.enabled || nextGate.minSats != gga_gate_cfg_.minSats;
    if (!rateChanged && !gateChanged) {
        result.status = fw::Result::kOk;
        return;
    }
    const bool running = st == ::gnss::State::kRunning || st == ::gnss::State::kMaintenance;
    if (!running || !rateChanged) {
        applyCfgGroupNow(cmd, nextRate, nextGate, rateChanged, gateChanged, nowMs, result);
        return;
    }
    stageCfgGroupRate(cmd, nextRate, nextGate, gateChanged, nowMs, result);
}

fw::Result GnssModule::validateCfgGroup(const fw::Command &cmd, uint8_t &nextRate,
                                        ::gnss::GgaGateConfig &nextGate) noexcept
{
    constexpr uint8_t kRateBit = 1U;
    constexpr uint8_t kGateBit = 2U;
    if ((cmd.argLen != kApplyCfgGroupArgBytes && cmd.argLen != kApplyCfgGroupIfRevArgBytes) ||
        cmd.args[0] == 0U || (cmd.args[0] & ~(kRateBit | kGateBit)) != 0U) {
        return fw::Result::kInvalidArg;
    }
    const bool rateBit = (cmd.args[0] & kRateBit) != 0U;
    const bool gateBit = (cmd.args[0] & kGateBit) != 0U;
    const auto &rover = ensureRoverCfg();
    nextRate = rateBit ? cmd.args[1] : rover.rateHz;
    if (rateBit) {
        if (!isValidRateHz(nextRate)) {
            return fw::Result::kInvalidArg;
        }
        const auto model = controller().detected().probe.model;
        if (model != ::gnss::Model::kUnknown) {
            const auto rates = controller().receiver().navRatesHz(model);
            if (std::ranges::find(rates, nextRate) == rates.end()) {
                return fw::Result::kInvalidArg;
            }
        }
    }
    nextGate = gga_gate_cfg_;
    if (!gateBit) {
        return fw::Result::kOk;
    }
    if (!gga_gate_.has_value()) {
        return fw::Result::kNotSupported;
    }
    if (cmd.args[2] > ::gnss::GgaGateConfig::kMaxMinSats) {
        return fw::Result::kInvalidArg;
    }
    nextGate.minSats = cmd.args[2];
    return ::gnss::GgaGateConfig::isValid(nextGate) ? fw::Result::kOk : fw::Result::kInvalidArg;
}

void GnssModule::applyCfgGroupNow(const fw::Command &cmd, uint8_t nextRate,
                                  const ::gnss::GgaGateConfig &nextGate, bool rateChanged,
                                  bool gateChanged, uint32_t nowMs,
                                  fw::CommandResult &result) noexcept
{
    ::gnss::GgaQualityGate appliedGate{};
    bool applyGate = false;
    if (gateChanged) {
        if (!gga_gate_.has_value()) {
            result.status = fw::Result::kNotSupported;
            return;
        }
        appliedGate = *gga_gate_;
        if (!appliedGate.setConfig(nextGate)) {
            result.status = fw::Result::kInvalidArg;
            return;
        }
        applyGate = true;
    }
    auto &rover = ensureRoverCfg();
    const auto saved =
        saveUserConfig(nextRate, rover.gsv, out_cfg_, gateChanged ? nextGate : gga_gate_cfg_);
    if (!fw::isOk(saved)) {
        result.status = saved;
        return;
    }
    if (rateChanged) {
        rover.rateHz = nextRate;
        controller().setOutputPlan(makePlan());
        last_apply_ = GnssApply::kOk;
        ++apply_seq_;
    }
    if (applyGate) {
        gga_gate_cfg_ = nextGate;
        gga_gate_ = appliedGate;
        publishGgaGateStatus();
    }
    publishStatus(nowMs);
    ctx().storage.cfgChanged(settings::CfgGroup::kGnss, settings::cfgCaller(cmd));
    ctx().data.configRev.fetch_add(1U, std::memory_order_release);
    result.status = fw::Result::kOk;
}

void GnssModule::stageCfgGroupRate(const fw::Command &cmd, uint8_t nextRate,
                                   const ::gnss::GgaGateConfig &nextGate, bool gateChanged,
                                   uint32_t nowMs, fw::CommandResult &result) noexcept
{
    // 运行中改速须等控制器落地；门控变更暂存到频率提交成功后再一并生效。
    auto &rover = ensureRoverCfg();
    rate_caller_ = settings::cfgCaller(cmd);
    pending_prev_rate_ = rover.rateHz;
    rover.rateHz = nextRate;
    pending_gate_change_ = gateChanged;
    pending_gate_cfg_ = nextGate;
    pending_has_if_rev_ = cmd.argLen == kApplyCfgGroupIfRevArgBytes;
    pending_if_rev_ = 0U;
    if (pending_has_if_rev_) {
        std::memcpy(&pending_if_rev_, &cmd.args[kApplyCfgGroupArgBytes], sizeof(pending_if_rev_));
    }
    pending_apply_ = PendingApply::kRate;
    apply_deferred_ = controller().state() == ::gnss::State::kMaintenance;
    if (!apply_deferred_) {
        beginPendingApply(nowMs);
    }
    applyTicketSeq_ = cmd.seq;
    result.detail = fw::kDetailDeferred;
    result.status = fw::Result::kOk;
}

} // namespace app
