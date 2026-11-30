// 链路 GNSS 侧：RTCM 统计复位、固件/位置信息同步与 GNSS 流下行（ADR-0012 §2.7）。
// 启动期由组合根初始化一次；poll 与命令只在 kLink 执行器任务；蓝牙 API 可阻塞，非 ISR 安全。
#include "modules/bt_link/BtLinkModule.hpp"
#include "modules/bt_link/BtLinkModulePrivate.hpp"
#include "AppContext.hpp"

#include <algorithm>
#include <cstdlib>
#include <cinttypes>
#include <cstring>
#include "fw/Atomic.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "core/LinkService.hpp"
#if RTK_GNSS_ENABLED
#include "def/GnssSubDef.hpp"
#endif
#include "proto/Frame.hpp"
#include "rtos/EspStatus.hpp"

// 回复信用按整帧预留；协议帧长一旦超过预留量，commit 会拒绝并永久占住该会话的预留，
// 使会话再也不能恢复。在此处绑定两者，避免只改一侧。
static_assert(proto::kMaxFrame <= SPP_SERVER_REPLY_RESERVE,
              "reply reserve must cover a full protocol frame");
static_assert(fw::kAtomicUsable<TaskHandle_t>, "wake_task_ must be lock-free");

namespace app {

#if RTK_GNSS_ENABLED
using detail::kGnssClockJitterMs;
using detail::kGnssFixStaleMs;
// PHONE 会话连接即推的默认 NMEA 掩码（P1 Rev B）：GGA/GST/RMC/GSA/GSV。
constexpr uint32_t kDefaultNmeaPushMask = (1U << static_cast<uint32_t>(::gnss::OutputMsg::kGga)) |
                                          (1U << static_cast<uint32_t>(::gnss::OutputMsg::kGst)) |
                                          (1U << static_cast<uint32_t>(::gnss::OutputMsg::kRmc)) |
                                          (1U << static_cast<uint32_t>(::gnss::OutputMsg::kGsa)) |
                                          (1U << static_cast<uint32_t>(::gnss::OutputMsg::kGsv));
#endif

void BtLinkModule::applyRtcmReset() noexcept
{
    uint32_t resetVersion = 0;
    const uint32_t reset = ctx().data.rtcmReset.read(resetVersion);
    if (resetVersion != reset_version_) {
        reset_version_ = resetVersion;
        retired_demux_ = {};
        rtcm_snapshot_ = {};
        rtcm_snapshot_.baseTxFrames = 0U;
        rtcm_snapshot_.baseTxBytes = 0U;
#if RTK_GNSS_ENABLED
        base_rtcm_frames_base_ = base_rtcm_frames_.load(std::memory_order_relaxed);
        base_rtcm_bytes_base_ = base_rtcm_bytes_.load(std::memory_order_relaxed);
        base_rtcm_ring_drop_base_ = ctx().data.baseRtcmRing.dropFrames();
#endif
        rtcm_snapshot_.resetEpoch = reset;
        for (auto &entry : sessions_) {
            if (entry.demux.has_value()) {
                entry.demux->resetStats();
            }
            entry.seenResyncs = 0U;
            entry.seenUnknown = 0U;
        }
    }
}

#if RTK_GNSS_ENABLED
void BtLinkModule::syncGnssInfo(uint32_t nowMs) noexcept
{
    if (!device_service_.has_value()) {
        return;
    }
    auto &deviceInfo = device_service_->info();
    if (!cached_gnss_fix_.has_value()) {
        cached_gnss_fix_.emplace();
    }
    auto &cachedFix = *cached_gnss_fix_;
    uint32_t fixVer = 0;
    const auto fix = ctx().data.gnssFix.read(fixVer);
    if (fixVer != gnss_fix_version_) {
        gnss_fix_version_ = fixVer;
        cachedFix = fix.fix;
    }
    const bool withinWindow = (nowMs - cachedFix.updateMs <= kGnssFixStaleMs) ||
                              (cachedFix.updateMs - nowMs <= kGnssClockJitterMs);
    const bool fixFresh = cachedFix.valid && (cachedFix.updateMs != 0U) && withinWindow;
    const uint8_t fixQ = (fixFresh && (cachedFix.quality != ::gnss::FixQuality::kUnknown))
                             ? static_cast<uint8_t>(cachedFix.quality)
                             : proto::alarm::kValueUnknown;
    deviceInfo.fixQuality = fixQ;

    uint32_t statusVer = 0;
    const auto gnssSt = ctx().data.gnssStatus.read(statusVer);
    if (statusVer != gnss_status_version_) {
        gnss_status_version_ = statusVer;
        deviceInfo.gnssRunning = gnssSt.enabled && (gnssSt.state == ::gnss::State::kRunning);
        if (gnssSt.model != ::gnss::Model::kUnknown) {
            deviceInfo.board.assign(::gnss::modelName(gnssSt.model));
        }
        if (gnssSt.fwVersion[0] != '\0') {
            deviceInfo.boardFw.assign(std::string_view{gnssSt.fwVersion.data()});
        }
        syncGnssOutput(gnssSt);
    }

    uint32_t snVer = 0U;
    const auto boardSn = ctx().data.gnssBoardSn.read(snVer);
    if (snVer != gnss_sn_version_) {
        gnss_sn_version_ = snVer;
        size_t snLen = 0U;
        while ((snLen < boardSn.size()) && (boardSn[snLen] != '\0')) {
            ++snLen;
        }
        deviceInfo.boardSn.assign(std::string_view{boardSn.data(), snLen});
    }
}

/** @brief 同步已应用的输出周期及 App 能力。仅 kLink。 @param gnssSt: 靠近当前的 GNSS 状态。 */
void BtLinkModule::syncGnssOutput(const GnssStatus &gnssSt) noexcept
{
    if (gnssSt.state != ::gnss::State::kRunning) {
        // kOutput 的 appliedMask 是本轮进行中的位图，沿用上一份完整计划。
        return;
    }
    gnss_supported_known_ = gnssSt.model != ::gnss::Model::kUnknown;
    constexpr uint32_t kGsvBit = 1U << static_cast<uint32_t>(::gnss::OutputMsg::kGsv);
    gnss_supported_mask_ = gnssSt.appliedMask & gnssSt.supportedMask & kGsvBit;
    for (size_t i = 0U; i < gnssSt.rxPeriodMs.size(); ++i) {
        const auto bit = 1U << i;
        gnss_module_periods_[i] =
            ((gnssSt.appliedMask & gnssSt.supportedMask & bit) != 0U) ? gnssSt.rxPeriodMs[i] : 0U;
        if (gnss_module_periods_[i] != 0U) {
            gnss_supported_mask_ |= bit;
        }
    }
    if (gnss_service_.has_value()) {
        gnss_service_->setSupportedMask(gnss_supported_mask_);
    }
    applyGnssStreamMask();
}

uint32_t BtLinkModule::effectiveSupportedMask() const noexcept
{
    constexpr uint32_t kFallbackSupported = core::services::kGnssDefaultSupportedMask |
                                            (1U << static_cast<uint32_t>(::gnss::OutputMsg::kGsv));
    return gnss_supported_known_ ? gnss_supported_mask_ : kFallbackSupported;
}

void BtLinkModule::applyGnssStreamMask() noexcept
{
    const uint32_t defaultMask =
        gnss_default_push_ ? (kDefaultNmeaPushMask & effectiveSupportedMask()) : 0U;
    const uint32_t explicitMask = gnss_service_.has_value() ? gnss_service_->activeMask() : 0U;
    const uint32_t effectiveMask = defaultMask | (explicitMask & gnss_supported_mask_);
    std::array<uint32_t, core::services::kGnssMsgCount> periodsMs{};
    if (gnss_service_.has_value()) {
        for (size_t i = 0U; i < core::services::kGnssMsgCount; ++i) {
            // 仅显式订阅的语句按其 interval 节流；默认直传语句周期为 0（沿用模块输出）。
            if ((explicitMask & (1U << i)) != 0U) {
                periodsMs[i] = gnss_service_->periodMs(i);
            }
        }
    }
    ctx().data.gnssAppSub.setSubscription(effectiveMask, periodsMs);
    if (gnss_reader_attached_ && !streamNeedsSync()) {
        std::array<uint32_t, ::gnss::kOutputMsgCount> requested{};
        std::copy(periodsMs.begin(), periodsMs.end(), requested.begin());
        static_cast<void>(ctx().data.gnssAppRing.setMask(gnss_reader_id_, effectiveMask, requested,
                                                         gnss_module_periods_));
    }
    if (effectiveMask != gnss_applied_mask_) {
        gnss_applied_mask_ = effectiveMask;
        fw::trace(fw::TraceCat::kGnss, static_cast<uint8_t>(GnssSubTrace::kAppMask), 0U,
                  effectiveMask, (effectiveMask == 0U) ? 1U : 0U);
    }
}

void BtLinkModule::onPhoneSessionOpen(core::SessionHandle handle) noexcept
{
    if (phone_session_handle_ != 0U) {
        resetGnssStreamSession();
    }
    phone_session_handle_ = handle;
    ++phone_session_epoch_;
    stream_lifecycle_changed_ = true;
    gnss_default_push_ = true;
    gnss_explicit_sub_ = false;
    applyGnssStreamMask();
}

void BtLinkModule::onPhoneProductFrame(core::SessionHandle handle,
                                       std::span<const uint8_t> wire) noexcept
{
    if ((handle != phone_session_handle_) || (wire.size() <= proto::kOfsSender) ||
        (link_manager_.role(handle) != core::Role::kPhone)) {
        return;
    }
    if ((wire[proto::kOfsSender] == proto::sender::kApp) && gnss_default_push_ &&
        !gnss_explicit_sub_) {
        gnss_default_push_ = false;
        applyGnssStreamMask();
    }
}

void BtLinkModule::recheckPhoneSessionRole(core::SessionHandle handle) noexcept
{
    if ((handle == phone_session_handle_) && (link_manager_.role(handle) != core::Role::kPhone)) {
        resetGnssStreamSession();
    }
}

core::services::GnssQueryResult BtLinkModule::onGnssQuery(void *ctx, uint16_t msgId,
                                                          std::span<uint8_t> dst) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    const auto idx = core::services::GnssService::typeIndexOf(msgId);
    if ((self == nullptr) || !idx.has_value()) {
        return {};
    }
    const auto typeIdx = static_cast<uint8_t>(*idx);
    if ((typeIdx == static_cast<uint8_t>(::gnss::OutputMsg::kGga)) &&
        !self->ctx().data.ggaAllowed()) {
        // Q1：GGA 质量门控阻断期间，0x04 查询回失败（GnssService 编码 02 02）。
        return {};
    }
    const auto res = self->ctx().data.gnssLatest.query(typeIdx, dst);
    if (res.oversize) {
        // queryOversize 在 GnssService 内于本回调返回后自增，先累加 1 再写快照避免少计当前次。
        const uint32_t cur =
            self->gnss_service_.has_value() ? (self->gnss_service_->queryOversizeCount() + 1U) : 1U;
        self->ctx().data.gnssAppSub.setQueryOversizeTotal(cur);
        fw::trace(fw::TraceCat::kGnss, static_cast<uint8_t>(GnssSubTrace::kAppDrop), 0U, 1U,
                  typeIdx);
    }
    return res;
}

void BtLinkModule::onGnssMask(void *ctx, uint32_t mask) noexcept
{
    auto *self = static_cast<BtLinkModule *>(ctx);
    if (self == nullptr) {
        return;
    }
    if (mask != 0U) {
        self->gnss_explicit_sub_ = true;
    }
    self->applyGnssStreamMask();
}

void BtLinkModule::resetGnssStreamSession() noexcept
{
    phone_session_handle_ = 0U;
    stream_lifecycle_changed_ = true;
    gnss_default_push_ = false;
    gnss_explicit_sub_ = false;
    if (gnss_service_.has_value()) {
        gnss_service_->resetSession();
    }
    applyGnssStreamMask();
}

/** @brief 组合 GNSS 路由并保留 0x05 的特殊应答。仅启动期。
 * @param service: GNSS 服务。 @retval 三组路由表。 */
auto BtLinkModule::gnssRoutes(core::services::GnssService &service) noexcept
    -> std::array<core::RouteTable, kGnssRouteTables>
{
    constexpr size_t kSatsIndex = static_cast<size_t>(::gnss::OutputMsg::kSatsInfo);
    constexpr uint16_t kSatsId = 0x0005U;
    static constexpr core::Route kSatsRoute{kSatsId, core::kRolePhone,
                                            &BtLinkModule::onSatsRequest};
    const auto routes = service.routes();
    return {{{&service, routes.first(kSatsIndex)},
             {this, std::span{&kSatsRoute, 1U}},
             {&service, routes.subspan(kSatsIndex + 1U)}}};
}

/** @brief 按模块周期处理 0x05 的快速订阅回执。仅 kLink。
 * @param context: 链路实例。 @param frame: 请求。 @param nowMs: 当前时刻。
 * @param reply: 应答存储。 @retval 既有服务的派发结果。 */
core::DispatchResult BtLinkModule::onSatsRequest(void *context, const proto::FrameView &frame,
                                                 uint32_t nowMs, core::Reply &reply) noexcept
{
    // 该路由注册时绑定 BtLinkModule，并在路由注册前构造 GNSS 服务。
    auto &self = *static_cast<BtLinkModule *>(context);
    if (!self.gnss_service_.has_value()) {
        return core::DispatchResult::kNoReply;
    }
    auto &service = *self.gnss_service_;
    constexpr size_t kSats = static_cast<size_t>(::gnss::OutputMsg::kSatsInfo);
    const auto result = service.routes()[kSats].handler(&service, frame, nowMs, reply);
    if (result != core::DispatchResult::kReply || frame.interval == 0U ||
        (frame.type != proto::msg_type::kQuery && frame.type != proto::msg_type::kSet)) {
        return result;
    }
    // 协议 interval 按有符号 8 位编码。
    const auto ps = service.intervalToPeriodMs(static_cast<int8_t>(frame.interval));
    const auto pm = self.gnss_module_periods_[kSats];
    if (pm == 0U || ps >= pm) {
        return result;
    }
    const auto replyType = (core::appKindFromSender(frame.sender) == core::AppKind::kSurvey)
                               ? proto::msg_type::kSetRes
                               : proto::msg_type::kQueryRes;
    constexpr std::array<uint8_t, 2> kOk{1U, 1U};
    if (!isOk(proto::buildFrame(reply.buf, frame.msgId, proto::sender::kDevice, replyType, kOk,
                                reply.len))) {
        reply.len = 0U;
        return core::DispatchResult::kNoReply;
    }
    return result;
}

/** @brief 将 GNSS 环写入通知交给 SPP worker。kIo，非 ISR。
 * @param context: 此通知不需要上下文。 */
void BtLinkModule::onGnssReady(void *context) noexcept
{
    static_cast<void>(context);
    spp_server_pull_wake();
}

/** @brief 复制 GNSS 租约的指定块，必要时跨物理环尾。仅 worker。
 * @param view: 仍受租约保护的记录。 @param dst: 目标块。 @param offset: 记录内偏移。 */
void BtLinkModule::copyGnssChunk(const fw::FanoutView &view, std::span<uint8_t> dst,
                                 size_t offset) noexcept
{
    if (offset < view.first.size()) {
        const size_t first = std::min(dst.size(), view.first.size() - offset);
        std::memcpy(dst.data(), view.first.subspan(offset, first).data(), first);
        dst = dst.subspan(first);
        offset = 0U;
    } else {
        offset -= view.first.size();
    }
    if (!dst.empty()) {
        std::memcpy(dst.data(), view.second.subspan(offset, dst.size()).data(), dst.size());
    }
}

/** @brief 探测、复制或取消一条 PHONE 输出记录。仅 worker，非阻塞、非 ISR。
 * @param context: 生命周期由 set_pull 注册保护的链路模块。
 * @param dst: merge 缓冲，NULL 为探测或取消。 @param cap: 预算或本块长度。
 * @retval 探测返回整条长度，复制返回块长，其他情况返回 0。 */
size_t BtLinkModule::onPhonePull(void *context, uint8_t *dst, size_t cap) noexcept
{
    // set_pull 传入当前 BtLinkModule 实例，解绑等到本轮结束后才复用读者。
    auto &self = *static_cast<BtLinkModule *>(context);
    auto &data = self.ctx().data;
    auto &view = self.pull_view_;
    auto &offset = self.pull_offset_;
    auto &total = self.pull_size_;
    if (dst == nullptr) {
        if (cap == 0U) {
            if (!view.first.empty()) {
                static_cast<void>(data.gnssAppRing.cancel(view.lease));
            }
            view = {};
            return 0U;
        }
        offset = 0U;
        total = data.baseRtcmRing.nextLength();
        if (total != 0U) {
            return (total <= cap) ? total : 0U;
        }
        constexpr uint32_t kGgaBit = 1U << data::GnssAppPriority::kProtectedType;
        std::array<uint32_t, data::kGnssAppMsgCount> skipped{};
        const auto result = data.gnssAppRing.peek(self.gnss_reader_id_, view, rtos::nowMs(),
                                                  data.ggaAllowed() ? 0U : kGgaBit, skipped);
        data.gnssAppSub.addSkipped(skipped);
        if (!fw::isOk(result)) {
            return 0U;
        }
        total = view.first.size() + view.second.size();
        if (total > cap) {
            static_cast<void>(data.gnssAppRing.cancel(view.lease));
            view = {};
            return 0U;
        }
        return total;
    }
    if (view.first.empty()) {
        if (!data.baseRtcmRing.copyChunk({dst, cap}, offset)) {
            return 0U;
        }
        offset += cap;
        if (offset == total) {
            self.base_rtcm_frames_.fetch_add(1U, std::memory_order_relaxed);
            // 基站 RTCM 最多 1029 B。
            self.base_rtcm_bytes_.fetch_add(static_cast<uint32_t>(total),
                                            std::memory_order_relaxed);
        }
        return cap;
    }
    copyGnssChunk(view, {dst, cap}, offset);
    offset += cap;
    if (offset == total) {
        static_cast<void>(data.gnssAppRing.commit(view.lease, rtos::nowMs()));
        data.gnssAppSub.addTxSent(view.type);
        view = {};
    }
    return cap;
}

#endif

} // namespace app
