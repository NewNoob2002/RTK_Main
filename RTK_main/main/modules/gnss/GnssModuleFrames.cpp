// GNSS 模块分流入口：DemuxSink 回调、整帧/拒绝分发与子对象访问器（ADR-0005、ADR-0010 §2.7）。
// 线程：init() 启动前单线程；start()/wait()/poll()/onCommand 仅 kIo 任务；keys/load/save 由 storage 与 kIo 调用。
// 均非 ISR；不分配堆。实时路径只用 GnssTrace；文本诊断经 FW_LOG*（ADR-0009 §2.12）：状态变化 I，逐帧/逐句 D。

#include "SppServer.h"
#include "modules/gnss/GnssModule.hpp"
#include "modules/gnss/GnssModulePrivate.hpp"

#include <bit>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/task.h"

#include "AppContext.hpp"
#include "def/GnssDef.hpp"
#include "def/GnssSubDef.hpp"
#include "demux/decoders/Nmea.hpp"
#include "demux/decoders/Rtcm3.hpp"
#include "demux/decoders/Ubx.hpp"
#include "demux/decoders/UnicoreHash.hpp"
#include "demux/decoders/UnicoreBin.hpp"
#include "fw/Status.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "gnss/Receiver.hpp"
#include "GstAccuracy.hpp"
#include "modules/gnss/GnssKeys.hpp"
#include "modules/storage/StorageModule.hpp"
#include "rtos/EspStatus.hpp"

namespace app {

using detail::kLogTagBytes;
using detail::kRejectReasonBytes;
using detail::rejectCauseName;
using detail::traceGnssSub;

namespace {

constexpr std::array kMeasuredDecoders{
    &demux::nmea::kDecoder, &demux::unicore_hash::kDecoder, &demux::unicore_bin::kDecoder,
    &demux::ubx::kDecoder,  &demux::rtcm3::kDecoder,        &::gnss::bestpos::kDecoder,
};
static_assert(kMeasuredDecoders.size() == GnssDemuxMeasurement::kDecoderCount);

constexpr size_t kNmeaOverhead = 6U; // '$' + "*hh\r\n"

} // namespace

/** @brief 发布定位与当前毫米精度。仅 kIo，非 ISR。 */
void GnssModule::publishFix() noexcept
{
    const auto hAcc = best_pos_acc_mm_ ? best_pos_acc_mm_ : gst_acc_mm_;
    const auto source = best_pos_acc_mm_ ? data::GnssAccuracySource::kBestPos
                                         : (gst_acc_mm_ ? data::GnssAccuracySource::kGst
                                                        : data::GnssAccuracySource::kUnknown);
    const auto mm = hAcc.value_or(data::kUnknownHAccMm);
    ctx().data.gnssAccuracy.write({mm, source});
    ctx().data.gnssFix.write({parser().fix(), mm});
}

/** @brief 清理 NMEA 与 BESTPOS 定位状态。仅 kIo，非 ISR。 */
void GnssModule::resetFix() noexcept
{
    best_pos_acc_mm_.reset();
    ctx().data.gnssAccuracy.write({});
    gst_acc_mm_.reset();
    parser().reset();
    ctx().data.gnssFix.write({});
}

/** @brief BESTPOS 超时时回退至 GST 并刷新快照。 @param nowMs: 单调时钟。 @note 仅 kIo。 */
void GnssModule::expireBestPos(uint32_t nowMs) noexcept
{
    const uint32_t period = ::gnss::catalogPlanPeriod(controller().outputPlan(),
                                                      ::gnss::catalogSlot(::gnss::kBestPosId));
    constexpr uint32_t kExpiryPeriods = 3U;
    if (best_pos_acc_mm_ && (period == 0U || nowMs - best_pos_ms_ > kExpiryPeriods * period)) {
        best_pos_acc_mm_.reset();
        publishFix();
    }
}

void GnssModule::DemuxSink::onFrame(const demux::Decoder &decoder, uint8_t /*index*/,
                                    std::span<const uint8_t> frame) noexcept
{
    if (owner_ != nullptr) {
        for (size_t i = 0U; i < kMeasuredDecoders.size(); ++i) {
            if (kMeasuredDecoders[i] == &decoder) {
                // 两个下标表同序，分流帧长不超过工作区的 4096 B。
                owner_->demux_measurement_.recordFrame(static_cast<GnssDecoderKind>(i),
                                                       static_cast<uint32_t>(frame.size()));
                break;
            }
        }
        owner_->handleFrame(decoder, frame);
    }
}

void GnssModule::DemuxSink::onReject(const demux::Decoder &decoder, uint8_t /*index*/,
                                     std::span<const uint8_t> prefix, demux::RejectCause cause,
                                     bool last) noexcept
{
    if (owner_ != nullptr) {
        owner_->handleReject(decoder, prefix, cause, last);
    }
}

::gnss::Controller &GnssModule::controller() noexcept
{
    if (!controller_.has_value()) {
        std::abort();
    }
    return *controller_;
}

::gnss::NmeaParser &GnssModule::parser() noexcept
{
    if (!parser_.has_value()) {
        std::abort();
    }
    return *parser_;
}

demux::Demux &GnssModule::streamDemux() noexcept
{
    if (!demux_.has_value()) {
        std::abort();
    }
    return *demux_;
}

/**
 * @brief 处理来自 GNSS RX 侧的一条 RTCM3 帧，触发自测观察并推入基站转发环。
 * @param frame: 完整 RTCM3 线路帧字节。
 */
void GnssModule::handleRxRtcmFrame(std::span<const uint8_t> frame) noexcept
{
    constexpr size_t kMinRtcmMsgBytes = 5U;
    constexpr size_t kHeaderBytes = 3U;
    constexpr unsigned kRtcmMsgShift = 4U;
    uint16_t msgId = 0U;
    if (frame.size() >= kMinRtcmMsgBytes) {
        msgId = static_cast<uint16_t>(
            (static_cast<uint32_t>(frame[kHeaderBytes]) << kRtcmMsgShift) |
            (static_cast<uint32_t>(frame[kHeaderBytes + 1U]) >> kRtcmMsgShift));
    }
    if (work_mode_.has_value()) {
        auto &wm = *work_mode_;
        wm.onRtcmFrame(msgId);
        if (wm.shouldForwardRtcm() && ctx().data.phoneStreamReady.load(std::memory_order_acquire) &&
            ctx().data.baseRtcmRing.push(frame)) {
            spp_server_pull_wake();
        }
    }
}

/**
 * @brief 更新最新句缓存并向 App 环发布原始语句。
 * @param cls: 接收机驱动判定的报文类型。
 * @param frame: 完整帧字节。
 * @param now: 当前单调时间（ms）。
 */
void GnssModule::publishAppFrame(::gnss::OutputMsg cls, std::span<const uint8_t> frame,
                                 uint32_t now) noexcept
{
    const auto catalog = controller().receiver().catalog(controller().detected().probe.model);
    const auto *desc = ::gnss::findMsg(catalog, ::gnss::outputMsgId(cls));
    if (desc == nullptr || (desc->sinks & ::gnss::kSinkApp) == 0U) {
        return;
    }
    cls = desc->appType;
    const auto type = static_cast<uint8_t>(cls);
    if (type >= ::gnss::kOutputMsgCount) {
        return;
    }
    bool cache = cls != ::gnss::OutputMsg::kGsv;
    if (cls == ::gnss::OutputMsg::kGga && gga_gate_.has_value()) {
        // 瞬时查询及 NTRIP 仍使用通过质量门的最新快照。
        cache = gga_gate_->evaluate(frame);
        publishGgaGateStatus();
    }
    if (cache) {
        if (!ctx().data.gnssLatest.update(type, frame)) {
            traceGnssSub(GnssSubTrace::kAppDrop, 2U, type);
        } else if (cls == ::gnss::OutputMsg::kGga) {
            ctx().data.gatedGgaMs.store(now, std::memory_order_release);
        }
    }
    if (ctx().data.gnssAppRing.write(type, frame) == fw::Result::kInvalidArg) {
        ctx().data.gnssAppSub.addRingOversize(type);
        traceGnssSub(GnssSubTrace::kAppDrop, 0U, type);
    }
}

void GnssModule::logValsetIssue(const char *kind, std::span<const uint32_t> keys) noexcept
{
    constexpr size_t kKeysTextBytes = 64U;
    std::array<char, kKeysTextBytes> keysText{};
    static_cast<void>(::gnss::ublox::formatValsetKeys(keys, keysText));
    FW_LOGW(fw::TraceCat::kGnss, "<ubx> VALSET %s (n=%lu keys=%s)", kind,
            static_cast<unsigned long>(keys.size()), keysText.data());
}

void GnssModule::handleUbxFrame(std::span<const uint8_t> frame, uint32_t nowMs) noexcept
{
    std::span<const uint32_t> keys{};
    const auto reply = valset_tracker_.onFrame(frame, nowMs, keys);
    if (reply == ::gnss::ublox::ValsetReplyKind::kNak) {
        logValsetIssue("NAK", keys);
        if (::gnss::ublox::containsNmeaHighPrecKeys(keys)) {
            FW_LOGW(fw::TraceCat::kGnss,
                    "<ubx> NMEA high-precision VALSET NAK, degrading to base port config");
        }
        return;
    }
    if ((reply == ::gnss::ublox::ValsetReplyKind::kAck) ||
        (reply == ::gnss::ublox::ValsetReplyKind::kUnmatched)) {
        return;
    }
    std::array<char, 16U> sn{};
    if (::gnss::ublox::parseSecUniqId(frame, sn) > 0U) {
        ctx().data.gnssBoardSn.write(sn);
        FW_LOGI(fw::TraceCat::kGnss, "<ubx> boardSn %s", sn.data());
    }
}

/** @brief 处理 NMEA 定位与 GST 精度帧并刷新快照。 @param cls: 帧分类。 @param frame: 已校验帧。 @param nowMs: 当前单调时钟（ms）。 @note 仅 kIo。 */
void GnssModule::handleNmeaFrame(::gnss::OutputMsg cls, std::span<const uint8_t> frame,
                                 uint32_t nowMs) noexcept
{
    expireBestPos(nowMs);
    const auto res = parser().feed(frame, nowMs);
    if (res == ::gnss::NmeaResult::kAux && cls == ::gnss::OutputMsg::kGst) {
        // kAux 表示 GST 形状和字段已由 NMEA 解析器验证。
        const auto body = frame.subspan(1U, frame.size() - kNmeaOverhead);
        if (!::gnss::parseGstAccuracy(body, gst_acc_mm_)) {
            gst_acc_mm_.reset();
        }
    }
    if ((res == ::gnss::NmeaResult::kFix) || (res == ::gnss::NmeaResult::kAux)) {
        publishFix();
    } else if (res == ::gnss::NmeaResult::kSatsReady) {
        // GGA 触发卫星轮发布时已在同一次 feed() 中更新 fix_（G-A §4.1），须同步刷新定位槽。
        publishFix();
        ctx().data.gnssSats.write(parser().sats());
    }
}

/** @brief 分发接收机帧。 @param decoder: 帧来源。 @param frame: 已校验的帧。 @note 仅 kIo。 */
void GnssModule::handleFrame(const demux::Decoder &decoder, std::span<const uint8_t> frame) noexcept
{
    if (&decoder == &demux::ubx::kDecoder && frame.size() > ::gnss::kNavSatMaxFrame &&
        ::gnss::ublox::hasNavSatHeader(frame)) {
        ctx().data.gnssLatest.noteNavSatOversize();
        return;
    }

    // 文本日志不经中断路径：本函数只由 kIo 任务的 feed() 调用（ADR-0009 §2.11）。
    std::array<char, kLogTagBytes> tag{};
    controller().receiver().frameTag(decoder, frame, tag);
    FW_LOGD(fw::TraceCat::kGnss, "<rx> %s, %lu bytes", tag.data(),
            static_cast<unsigned long>(frame.size()));
    fw::tlogHex(fw::TraceCat::kGnss, frame);

    const uint32_t now = rtos::nowMs();
    // 读回窗口内先把这一行取走（只在 kIo 任务里写交接缓冲），再交给状态机计数与计时。
    if (controller().state() == ::gnss::State::kReadback) {
        appendReadbackLine(decoder, frame);
    }
    ppp_seq_.onFrame(controller().receiver(), decoder, frame, now);
    sat_seq_.onFrame(controller().receiver(), decoder, frame, now);
    controller().onFrame(decoder, frame, now);
    if (&decoder == &::gnss::bestpos::kDecoder) {
        if (const auto sample = ::gnss::bestpos::parse(frame)) {
            if (sample->hAccMm) {
                best_pos_acc_mm_ = sample->hAccMm;
                best_pos_ms_ = now;
            } else {
                best_pos_acc_mm_.reset();
            }
            publishFix();
        }
        return;
    }
    const auto &receiver = controller().receiver();
    const auto cls = receiver.classifyFrame(decoder, frame);
    if (&decoder == &demux::nmea::kDecoder) {
        handleNmeaFrame(cls, frame, now);
    } else if (&decoder == &demux::rtcm3::kDecoder) {
        handleRxRtcmFrame(frame);
    } else if (&decoder == &demux::ubx::kDecoder) {
        handleUbxFrame(frame, now);
    }
    // 按接收机目录把原始帧交给最新帧缓存与 App 扇出环。
    publishAppFrame(cls, frame, now);
}

void GnssModule::handleReject(const demux::Decoder &decoder, std::span<const uint8_t> prefix,
                              demux::RejectCause cause, bool last) noexcept
{
    // 只在“该起点已无其它候选”时输出一行，避免多解码器并行尝试时刷屏（ADR-0009 §2.11）。
    if (!last || prefix.empty()) {
        return;
    }
    std::array<char, kRejectReasonBytes> reason{};
    const std::size_t len = (decoder.explain != nullptr) ? decoder.explain(prefix, reason) : 0U;
    const char *text = (len != 0U) ? reason.data() : rejectCauseName(cause);
    FW_LOGD(fw::TraceCat::kGnss, "<rx> %s rejected %lu bytes: %s", decoder.name,
            static_cast<unsigned long>(prefix.size()), text);
    fw::tlogHex(fw::TraceCat::kGnss, prefix);
}

} // namespace app
