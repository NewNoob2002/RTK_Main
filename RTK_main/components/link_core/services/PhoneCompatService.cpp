// 处理手机 Nav/Survey 兼容指令（0x06 Survey、0x08..0x13、0x1D..0x1E、0x24..0x29、0x32..0x33、0x60..0x62）。
// 仅链路任务串行调用，非 ISR，不阻塞，不分配堆。
#include "PhoneCompatService.hpp"
#include "NavGsvReply.hpp"
#include "DevProtoNavGsv.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "proto/Bytes.hpp"

namespace core {

bool validAntennaHeight(std::span<const uint8_t, kAntennaHeightBytes> bytes) noexcept
{
    static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == kAntennaHeightBytes);
    proto::ByteReader reader{bytes};
    const uint64_t low = reader.u32();
    const uint64_t high = reader.u32();
    const auto height = std::bit_cast<double>((high << 32U) | low);
    constexpr double kMaxHeightMeters = 10.0;
    // 两个有界比较同时排除 NaN 和无穷大。
    return height >= 0.0 && height <= kMaxHeightMeters;
}

namespace services {
namespace {

constexpr uint16_t kSnPnId = 0x08U;
constexpr uint16_t kGsmInfoId = 0x09U;
static_assert(kNavGsvId == DEV_PROTO_NAV_GSV_ID);
constexpr uint16_t kNtripId = 0x12U;
constexpr uint16_t kReserved13Id = 0x13U;
constexpr uint16_t kOtaId = 0x1DU;
constexpr uint16_t kResetId = 0x1EU;
constexpr uint16_t kHeightId = 0x24U;
constexpr uint16_t kInsId = 0x25U;
constexpr uint16_t kAlignId = 0x26U;
constexpr uint16_t kHandNetId = 0x27U;
constexpr uint16_t kWifiCtlId = 0x28U;
constexpr uint16_t kBaseInfoId = 0x29U;
constexpr uint16_t kJsonServerId = 0x32U;
constexpr uint16_t kCaId = 0x34U;
constexpr uint16_t kFenceListId = 0x60U;
constexpr uint16_t kFenceDetailId = 0x61U;
constexpr uint16_t kFenceEditId = 0x62U;
// TODO(SV3/Q1): Configure App 的 GGA 质量门控配置报文等待 App 团队定义报文 ID 与负载格式后再经 settings::Service(Caller::kPhone) 接入。

constexpr size_t kSatOfsCutoff = 1U;
constexpr size_t kSatOfsGps = 4U;
constexpr size_t kSatOfsGlo = 5U;
constexpr size_t kSatOfsBds = 6U;
constexpr size_t kSatOfsGal = 7U;
constexpr size_t kSatOfsSbas = 8U;
constexpr size_t kSatMinSetLen = 9U;
constexpr size_t kSnPnReplyLen = 48U;
constexpr size_t kMountpointHeaderBytes = 4U;
constexpr size_t kNtripMinSetLen = 109U;
constexpr size_t kReserved13ReplyLen = 132U;
constexpr size_t kResetMinSetLen = 4U;
constexpr size_t kResetOfsFactory = 0U;
constexpr size_t kResetOfsReboot = 3U;
constexpr size_t kHeightReplyLen = 16U;
constexpr size_t kAlignReplyLen = 4U;
constexpr size_t kJsonServerMinSetLen = 38U;

constexpr size_t kPppReplyLen = 4U;
constexpr size_t kFenceListReplyLen = 1U;
constexpr size_t kWifiReplyLen = 8U;
constexpr size_t kWifiOfsState = 0U;
constexpr size_t kWifiOfsIp = 1U;
constexpr uint8_t kWifiOpen = 1U;
// SoftAP 固定地址，与 main/modules/web/WebServer.cpp:55 的 192.168.10.12/24 保持一致。
constexpr std::array<uint8_t, 4U> kWifiApIp{192U, 168U, 10U, 12U};
constexpr size_t kRouteCount = 21U;

constexpr std::array<uint8_t, 2U> kOk{1U, 1U};
constexpr std::array<uint8_t, 2U> kNtripFail{1U, 0U};
constexpr std::array<uint8_t, 2U> kFail{2U, 2U};
constexpr std::array<uint8_t, 2U> kZero2{};

/**
 * @brief 按手机协议生成应答帧。
 * @param msgId: 应答消息号。
 * @param type: 应答类型。
 * @param payload: 应答负载。
 * @param[out] reply: 应答缓冲。
 * @retval DispatchResult::kReply 组帧成功。
 * @retval DispatchResult::kNoReply 组帧失败。
 */
DispatchResult buildMsg(uint16_t msgId, uint8_t type, std::span<const uint8_t> payload,
                        Reply &reply) noexcept
{
    return fw::isOk(proto::buildFrame(reply.buf, msgId, proto::sender::kDevice, type, payload,
                                      reply.len))
               ? DispatchResult::kReply
               : DispatchResult::kNoReply;
}

/**
 * @brief 按原请求消息号生成应答帧。
 * @param frame: 原请求。
 * @param type: 应答类型。
 * @param payload: 应答负载。
 * @param[out] reply: 应答缓冲。
 * @retval 路由应答结果。
 */
DispatchResult build(const proto::FrameView &frame, uint8_t type, std::span<const uint8_t> payload,
                     Reply &reply) noexcept
{
    return buildMsg(frame.msgId, type, payload, reply);
}

/**
 * @brief 从路由 self 恢复 PhoneCompatService 引用。
 * @param self: 路由表绑定的服务指针。
 * @retval 服务引用。
 */
PhoneCompatService &serviceOf(void *self) noexcept
{
    // RouteTable 与钩子的 self 始终指向 PhoneCompatService 实例。
    return *static_cast<PhoneCompatService *>(self);
}

/**
 * @brief 轮询延迟的 PPP 应答并在完成时组帧。
 * @param ctx: PhoneCompatService 实例指针。
 * @param nowMs: 当前单调时钟（未用）。
 * @param[out] reply: 应答缓冲。
 * @retval true 已完成并组帧。
 * @retval false 仍在等待 kIo。
 */
bool pollPppDeferred(void *ctx, uint32_t nowMs, Reply &reply) noexcept
{
    static_cast<void>(nowMs);
    auto &service = serviceOf(ctx);
    if (service.ops.pppResult == nullptr) {
        service.pppWaiting = false;
        static_cast<void>(buildMsg(kPhonePppId, proto::msg_type::kSetRes, kFail, reply));
        return true;
    }
    const auto done = service.ops.pppResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.pppWaiting = false;
    static_cast<void>(buildMsg(kPhonePppId, proto::msg_type::kSetRes, *done ? kOk : kFail, reply));
    return true;
}

/**
 * @brief 取消挂起的 PPP 延迟应答状态并通知底层撤销异步凭据。
 * @param ctx: PhoneCompatService 实例指针。
 */
void cancelPppDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.pppWaiting = false;
    if (service.ops.cancelPpp != nullptr) {
        service.ops.cancelPpp(service.ops.ctx);
    }
}

/**
 * @brief 轮询延迟的 0x06 卫星配置应答并在完成时组帧。
 * @param ctx: PhoneCompatService 实例指针。
 * @param nowMs: 当前单调时钟（未用）。
 * @param[out] reply: 应答缓冲。
 * @retval true 已完成并组帧。
 * @retval false 仍在等待 kIo。
 */
bool pollSatDeferred(void *ctx, uint32_t nowMs, Reply &reply) noexcept
{
    static_cast<void>(nowMs);
    auto &service = serviceOf(ctx);
    if (service.ops.satConfigResult == nullptr) {
        service.satWaiting = false;
        static_cast<void>(buildMsg(kPhoneSatTrackId, proto::msg_type::kSetRes, kFail, reply));
        return true;
    }
    const auto done = service.ops.satConfigResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.satWaiting = false;
    static_cast<void>(
        buildMsg(kPhoneSatTrackId, proto::msg_type::kSetRes, *done ? kOk : kFail, reply));
    return true;
}

/**
 * @brief 取消挂起的 0x06 延迟应答状态并通知底层撤销异步凭据。
 * @param ctx: PhoneCompatService 实例指针。
 */
void cancelSatDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.satWaiting = false;
    if (service.ops.cancelSatConfig != nullptr) {
        service.ops.cancelSatConfig(service.ops.ctx);
    }
}

/**
 * @brief 轮询延迟的 0x24 天线高设置应答并在完成时组帧。
 * @param ctx: PhoneCompatService 实例指针。
 * @param nowMs: 当前单调时钟（未用）。
 * @param[out] reply: 应答缓冲。
 * @retval true 已完成并组帧。
 * @retval false 仍在等待设置服务执行。
 */
bool pollHeightDeferred(void *ctx, uint32_t nowMs, Reply &reply) noexcept
{
    static_cast<void>(nowMs);
    auto &service = serviceOf(ctx);
    if (service.ops.heightResult == nullptr) {
        service.heightWaiting = false;
        static_cast<void>(buildMsg(kHeightId, proto::msg_type::kSetRes, kFail, reply));
        return true;
    }
    const auto done = service.ops.heightResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.heightWaiting = false;
    static_cast<void>(buildMsg(kHeightId, proto::msg_type::kSetRes, *done ? kOk : kFail, reply));
    return true;
}

/**
 * @brief 取消挂起的 0x24 延迟应答状态并撤销异步凭据。
 * @param ctx: PhoneCompatService 实例指针。
 */
void cancelHeightDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.heightWaiting = false;
    if (service.ops.cancelHeight != nullptr) {
        service.ops.cancelHeight(service.ops.ctx);
    }
}

/**
 * @brief 轮询延迟的 0x08 SN/PN 设置应答并在完成时组帧。
 * @param ctx: PhoneCompatService 实例指针。
 * @param nowMs: 当前单调时钟（未用）。
 * @param[out] reply: 应答缓冲。
 * @retval true 已完成并组帧。
 * @retval false 仍在等待设置服务执行。
 */
bool pollSnPnDeferred(void *ctx, uint32_t nowMs, Reply &reply) noexcept
{
    static_cast<void>(nowMs);
    auto &service = serviceOf(ctx);
    if (service.ops.snPnResult == nullptr) {
        service.snPnWaiting = false;
        static_cast<void>(buildMsg(kSnPnId, proto::msg_type::kSetRes, kFail, reply));
        return true;
    }
    const auto done = service.ops.snPnResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.snPnWaiting = false;
    static_cast<void>(buildMsg(kSnPnId, proto::msg_type::kSetRes, *done ? kOk : kFail, reply));
    return true;
}

/**
 * @brief 取消挂起的 0x08 延迟应答状态并撤销异步凭据。
 * @param ctx: PhoneCompatService 实例指针。
 */
void cancelSnPnDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.snPnWaiting = false;
    if (service.ops.cancelSnPn != nullptr) {
        service.ops.cancelSnPn(service.ops.ctx);
    }
}

/**
 * @brief 0x08 Nav SN/PN 查询与异步设置（48 B 负载：[0..15]SN [16..31]PN）。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param nowMs: 当前单调时钟（未用）。
 * @param[out] reply: 应答缓冲或延迟应答钩子。
 * @retval 路由分发结果。
 */
DispatchResult handleSnPn(void *self, const proto::FrameView &frame, uint32_t nowMs,
                          Reply &reply) noexcept
{
    static_cast<void>(nowMs);
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    auto &service = serviceOf(self);
    const auto &ops = service.ops;
    if (frame.type == proto::msg_type::kQuery) {
        std::array<uint8_t, kSnPnReplyLen> payload{};
        if (ops.readSnPn != nullptr) {
            const auto snPn = ops.readSnPn(ops.ctx);
            std::copy(snPn.begin(), snPn.end(), payload.begin());
        }
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    if ((frame.payload.size() < kPhoneSnPnBytes) || service.snPnWaiting ||
        (ops.startSnPn == nullptr)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    PhoneSnPn snPn{};
    std::copy_n(frame.payload.begin(), snPn.size(), snPn.begin());
    if (!ops.startSnPn(ops.ctx, snPn)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    service.snPnWaiting = true;
    reply.deferred = DeferredHook{&service, &pollSnPnDeferred, &cancelSnPnDeferred};
    return DispatchResult::kDeferred;
}

/** @brief 轮询 0x09 组写结果。 @param ctx: 服务。 @param[out] reply: 应答。 @retval 是否完成。 */
bool pollGsmDeferred(void *ctx, uint32_t, Reply &reply) noexcept
{
    auto &service = serviceOf(ctx);
    const auto done = service.ops.gsmResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.gsmWaiting = false;
    static_cast<void>(
        buildMsg(kGsmInfoId, proto::msg_type::kSetRes, *done ? kOk : kNtripFail, reply));
    return true;
}

/** @brief 取消 0x09 等待。 @param ctx: 服务。 */
void cancelGsmDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.gsmWaiting = false;
    if (service.ops.cancelGsm != nullptr) {
        service.ops.cancelGsm(service.ops.ctx);
    }
}

// 短于 Nav 约 2.57 s 的重发间隔，让 Nav 收下首查应答；到时仍未采样则按 kSnapshot 回当前快照（ms）。
constexpr uint32_t kGsmProbeWaitMs = 2400U;

/** @brief 轮询 Nav 0x09 首次检测。 @param ctx: 服务。 @param nowMs: 单调毫秒。 @param[out] reply: 应答。 @retval 是否完成。 */
bool pollGsmProbe(void *ctx, uint32_t nowMs, Reply &reply) noexcept
{
    auto &service = serviceOf(ctx);
    const auto mode = nowMs - service.gsmProbeSinceMs < kGsmProbeWaitMs ? GsmReadMode::kWait
                                                                        : GsmReadMode::kSnapshot;
    auto payload = service.ops.readGsm(service.ops.ctx, mode);
    if (!payload.has_value()) {
        return false;
    }
    service.gsmProbeWaiting = false;
    std::ranges::fill(std::span{*payload}.subspan(kPhoneGsmPassOffset, kPhoneGsmCredentialBytes),
                      0U);
    static_cast<void>(buildMsg(kGsmInfoId, proto::msg_type::kQueryRes, *payload, reply));
    return true;
}

/** @brief 释放 Nav 查询等待，kNet 仍可完成检测。 @param ctx: 服务。 */
void cancelGsmProbe(void *ctx) noexcept
{
    serviceOf(ctx).gsmProbeWaiting = false;
}

/**
 * @brief 0x09 查询 4G 状态与异步提交 APN 组写。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param nowMs: 单调毫秒。
 * @param[out] reply: 应答或延迟回调。
 * @retval 路由分发结果。
 */
DispatchResult handleGsmInfo(void *self, const proto::FrameView &frame, uint32_t nowMs,
                             Reply &reply) noexcept
{
    auto &service = serviceOf(self);
    const auto &ops = service.ops;
    const bool nav = appKindFromSender(frame.sender) == AppKind::kNav;
    if (frame.type == proto::msg_type::kQuery) {
        const auto mode =
            nav && !service.gsmProbeWaiting ? GsmReadMode::kProbe : GsmReadMode::kSnapshot;
        auto payload =
            ops.readGsm != nullptr ? ops.readGsm(ops.ctx, mode) : std::optional{PhoneGsmInfo{}};
        if (!payload.has_value()) {
            service.gsmProbeWaiting = true;
            service.gsmProbeSinceMs = nowMs;
            reply.deferred = DeferredHook{&service, &pollGsmProbe, &cancelGsmProbe, true};
            return DispatchResult::kDeferred;
        }
        std::ranges::fill(
            std::span{*payload}.subspan(kPhoneGsmPassOffset, kPhoneGsmCredentialBytes), 0U);
        return build(frame, proto::msg_type::kQueryRes, *payload, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    if (frame.payload.size() <= kPhoneGsmEnableOffset || frame.payload.size() > kPhoneGsmBytes ||
        service.gsmWaiting || ops.setGsm == nullptr || ops.gsmResult == nullptr ||
        !ops.setGsm(ops.ctx, frame.payload, nav)) {
        return build(frame, proto::msg_type::kSetRes, kNtripFail, reply);
    }
    service.gsmWaiting = true;
    reply.deferred = DeferredHook{&service, &pollGsmDeferred, &cancelGsmDeferred};
    return DispatchResult::kDeferred;
}

/**
 * @brief 独立服务调用使用普通 Reply 传回 GSV。
 * @param ops: 手机兼容服务接口，readLatestGsv 已校验。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 * @note 仅链路任务或同步服务调用，非 ISR。
 * @note 独立栈帧避免专用长应答路径同时保留普通负载缓冲。
 */
[[gnu::noinline]] DispatchResult replySmallGsv(const PhoneCompatOps &ops,
                                               const proto::FrameView &frame, Reply &reply) noexcept
{
    std::array<uint8_t, proto::kShortPayload> buf{};
    const size_t len = ops.readLatestGsv(ops.ctx, buf);
    if ((len == 0U) || (len > buf.size())) {
        return build(frame, proto::msg_type::kQueryRes, kFail, reply);
    }
    return build(frame, proto::msg_type::kQueryRes, std::span{buf}.first(len), reply);
}

/** @brief 手机 0x45 外置报警器状态：QUERY 按请求载荷协商版本（空/[00]/[01] 回 64 B v1，[02]+ 回 96 B v2），SET 一律回 `02 02`。
 * @param self: PhoneCompatService。 @param frame: 请求帧。 @param[out] reply: 应答。
 * @retval 路由结果；其他 type 拒绝。 @note 仅 kLink，不阻塞。 */
DispatchResult handleSpeakerStatus(void *self, const proto::FrameView &frame, uint32_t,
                                   Reply &reply) noexcept
{
    const auto &ops = serviceOf(self).ops;
    if (frame.type == proto::msg_type::kSet) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    if (frame.type != proto::msg_type::kQuery) {
        return DispatchResult::kDenied;
    }
    const uint8_t reqVer = frame.payload.empty() ? 0U : frame.payload[0];
    if (reqVer >= 2U && ops.readSpeakerStatusV2 != nullptr) {
        const PhoneSpeakerStatusV2 payload = ops.readSpeakerStatusV2(ops.ctx);
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    // 未接入数据源（无蓝牙链路模块的装配）按“不支持”回 02 02。
    if (ops.readSpeakerStatus == nullptr) {
        return build(frame, proto::msg_type::kQueryRes, kFail, reply);
    }
    const PhoneSpeakerStatus payload = ops.readSpeakerStatus(ops.ctx);
    return build(frame, proto::msg_type::kQueryRes, payload, reply);
}

/**
 * @brief 0x0A Nav GSV 查询，已发布的整历元直接编码到专用缓冲。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleGsv(void *self, const proto::FrameView &frame, uint32_t, Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    if (frame.type != proto::msg_type::kQuery) {
        return DispatchResult::kDenied;
    }
    const auto &ops = serviceOf(self).ops;
    if (ops.readLatestGsv == nullptr) {
        return build(frame, proto::msg_type::kQueryRes, kFail, reply);
    }
    auto &gsv = navGsvReply();
    if (gsv.active) {
        const auto wire = gsv.buffer;
        const auto payload = wire.subspan(proto::kHeaderLen, DEV_PROTO_NAV_GSV_MAX_PAYLOAD);
        const size_t len = ops.readLatestGsv(ops.ctx, payload);
        // len 经上限检查，窄化到 uint16_t 无损。
        if (len <= payload.size() &&
            dev_proto_build_nav_gsv(wire.data(), wire.size(), static_cast<uint16_t>(len)) ==
                DEV_PROTO_OK) {
            gsv.length = proto::kHeaderLen + len + proto::kCrcLen;
            return DispatchResult::kReply;
        }
        return build(frame, proto::msg_type::kQueryRes, kFail, reply);
    }
    return replySmallGsv(ops, frame, reply);
}

/** @brief 取得并初始化 0x11 负载区（4 B 头部 [0]=1 [1..3]=0）。 @param wire: 当前应答帧缓冲。 @retval 可写负载。 @note 仅 kLink。 */
std::span<uint8_t> mountpointPayload(std::span<uint8_t> wire) noexcept
{
    const auto payload =
        wire.subspan(proto::kHeaderLen, wire.size() - proto::kHeaderLen - proto::kCrcLen);
    std::fill_n(payload.begin(), kMountpointHeaderBytes, 0U);
    payload[0U] = 1U;
    return payload;
}

/**
 * @brief 完成 0x11 帧，负载已写在同一个帧缓冲的目标偏移；容量不足时回退 4 B 空表 [1,0,0,0]。
 * @param wire: 当前帧缓冲。
 * @param payload: 当前帧可用负载区。
 * @param len: 已写入的负载长度；超过 payload 容量或小于 4 B 头部时回退 4 B 空表。
 * @param[out] reply: 短帧应答状态，使用长帧时由工作区记录长度。
 * @retval 路由分发结果。
 * @note 仅 kLink。
 */
DispatchResult buildMountpoints(std::span<uint8_t> wire, std::span<uint8_t> payload, size_t len,
                                Reply &reply) noexcept
{
    if (len < kMountpointHeaderBytes || len > payload.size()) {
        std::fill_n(payload.begin(), kMountpointHeaderBytes, 0U);
        payload[0U] = 1U;
        len = kMountpointHeaderBytes;
    }
    auto &nav = navGsvReply();
    size_t &written = nav.active ? nav.length : reply.len;
    const auto status = proto::buildFrame(wire, kNavMountpointsId, proto::sender::kDevice,
                                          proto::msg_type::kQueryRes, payload.first(len), written);
    return fw::isOk(status) ? DispatchResult::kReply : DispatchResult::kNoReply;
}

/** @brief 轮询 0x11 结果；未配置长应答或缓冲不足时回 4 B 空表并结束延迟应答。 @param ctx: 服务。 @param[out] reply: 应答。 @retval 是否完成。 */
bool pollMountpoints(void *ctx, uint32_t, Reply &reply) noexcept
{
    const auto &ops = serviceOf(ctx).ops;
    const auto &nav = navGsvReply();
    const auto wire = nav.active ? nav.buffer : std::span{reply.buf}.subspan(0U);
    const auto payload = mountpointPayload(wire);
    const size_t len = ops.pollNtripMounts != nullptr ? ops.pollNtripMounts(ops.ctx, payload)
                                                      : kMountpointHeaderBytes;
    if (len == 0U) {
        return false;
    }
    static_cast<void>(buildMountpoints(wire, payload, len, reply));
    return true;
}

/** @brief 释放断开的手机对源表的等待。 @param ctx: 服务。 */
void cancelMountpoints(void *ctx) noexcept
{
    const auto &ops = serviceOf(ctx).ops;
    if (ops.cancelNtripMounts != nullptr) {
        ops.cancelNtripMounts(ops.ctx);
    }
}

/**
 * @brief 0x11 Nav 挂载点列表（异步更新）。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleMountpoints(void *self, const proto::FrameView &frame, uint32_t,
                                 Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    if (frame.type != proto::msg_type::kQuery) {
        return DispatchResult::kDenied;
    }
    const auto &nav = navGsvReply();
    const auto wire = nav.active ? nav.buffer : std::span{reply.buf}.subspan(0U);
    const auto payload = mountpointPayload(wire);
    const auto &ops = serviceOf(self).ops;
    const size_t size = ops.readNtripMounts != nullptr ? ops.readNtripMounts(ops.ctx, payload)
                                                       : kMountpointHeaderBytes;
    if (size == 0U) {
        reply.deferred = DeferredHook{&serviceOf(self), &pollMountpoints, &cancelMountpoints, true};
        return DispatchResult::kDeferred;
    }
    return buildMountpoints(wire, payload, size, reply);
}

/** @brief 回填组写实际保存结果。 @param ctx: 服务。 @param[out] reply: 应答。 @retval 是否完成。 */
bool pollNtripDeferred(void *ctx, uint32_t, Reply &reply) noexcept
{
    auto &service = serviceOf(ctx);
    const auto done = service.ops.ntripResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.ntripWaiting = false;
    static_cast<void>(
        buildMsg(kNtripId, proto::msg_type::kSetRes, *done ? kOk : kNtripFail, reply));
    return true;
}

/** @brief 取消组写等待。 @param ctx: 服务。 */
void cancelNtripDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.ntripWaiting = false;
    if (service.ops.cancelNtrip != nullptr) {
        service.ops.cancelNtrip(service.ops.ctx);
    }
}

/**
 * @brief 0x12 NTRIP 配置与异步保存结果（旧 112 B + v1 124 B 扩展）。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param nowMs: 去抖时间戳（ms）。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleNtrip(void *self, const proto::FrameView &frame, uint32_t nowMs,
                           Reply &reply) noexcept
{
    const bool nav = appKindFromSender(frame.sender) == AppKind::kNav;
    // 与 0x32/0x33 对齐的错误码（0x12 v1 偏移 118）。
    constexpr uint8_t kNtripErrBadConfig = 6U;
    constexpr uint8_t kNtripErrBusy = 10U;
    auto &service = serviceOf(self);
    const auto &ops = service.ops;
    const auto recordError = [&ops](uint8_t code) noexcept {
        if (ops.recordNtripError != nullptr) {
            ops.recordNtripError(ops.ctx, code);
        }
    };
    if (frame.type == proto::msg_type::kQuery) {
        // 空载荷或 [00] 回旧 112 B；[01] 及以上回 v1（按支持的最高版本截断）。
        const uint8_t version =
            frame.payload.empty() ? 0U
                                  : std::min<uint8_t>(frame.payload.front(), kPhoneNtripMaxVersion);
        if (nav && version != 0U && ops.readNtripV1 != nullptr) {
            const PhoneNtripReply cfg = ops.readNtripV1(ops.ctx);
            return build(frame, proto::msg_type::kQueryRes, cfg, reply);
        }
        const PhoneNtripConfig cfg =
            (ops.readNtrip != nullptr) ? ops.readNtrip(ops.ctx) : PhoneNtripConfig{};
        return build(frame, proto::msg_type::kQueryRes, cfg, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    const auto raw = frame.payload;
    // Survey 只保留旧布局，拒绝扩展写入且不覆盖 Nav 的错误记录。
    if (!nav && raw.size() > kPhoneNtripBytes) {
        return build(frame, proto::msg_type::kSetRes, kNtripFail, reply);
    }
    const bool v1Set = raw.size() == kPhoneNtripV1Bytes &&
                       raw[kPhoneNtripBytes] == kPhoneNtripExtVersion && ops.setNtripV1 != nullptr;
    const bool legacySet =
        raw.size() >= kNtripMinSetLen && raw.size() <= kPhoneNtripBytes && ops.setNtrip != nullptr;
    if (!v1Set && !legacySet) {
        recordError(kNtripErrBadConfig);
        return build(frame, proto::msg_type::kSetRes, kNtripFail, reply);
    }
    if (service.ntripWaiting) {
        recordError(kNtripErrBusy);
        return build(frame, proto::msg_type::kSetRes, kNtripFail, reply);
    }
    bool ok = false;
    if (v1Set) {
        ok = ops.setNtripV1(ops.ctx, raw, nowMs);
    } else {
        PhoneNtripConfig cfg{};
        std::copy_n(raw.begin(), raw.size(), cfg.begin()); // raw.size() <= cfg.size() 已校验。
        ok = ops.setNtrip(ops.ctx, cfg, nowMs);
    }
    if (!ok || ops.ntripResult == nullptr) {
        return build(frame, proto::msg_type::kSetRes, ok ? kOk : kNtripFail, reply);
    }
    service.ntripWaiting = true;
    reply.deferred = DeferredHook{&service, &pollNtripDeferred, &cancelNtripDeferred, true};
    return DispatchResult::kDeferred;
}

/**
 * @brief 0x13 占位（query-res 132 B 全 0）。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleReserved13(void *, const proto::FrameView &frame, uint32_t,
                                Reply &reply) noexcept
{
    const std::array<uint8_t, kReserved13ReplyLen> payload{};
    return build(frame, proto::msg_type::kQueryRes, payload, reply);
}

/**
 * @brief 0x1D Nav OTA 占位（固定回 set-res 02 02）。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleOta(void *, const proto::FrameView &frame, uint32_t, Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    return build(frame, proto::msg_type::kSetRes, kFail, reply);
}

/**
 * @brief 0x1E Nav 恢复出厂与重启（先回 01 01，延迟 >=200 ms 执行）。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param nowMs: 当前单调时钟（ms）。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleReset(void *self, const proto::FrameView &frame, uint32_t nowMs,
                           Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    if (frame.payload.size() < kResetMinSetLen) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    const bool factoryReset = frame.payload[kResetOfsFactory] != 0U;
    const bool reboot = frame.payload[kResetOfsReboot] != 0U;
    if (!factoryReset && !reboot) {
        return build(frame, proto::msg_type::kSetRes, kOk, reply);
    }
    const auto &ops = serviceOf(self).ops;
    const bool scheduled =
        (ops.scheduleReset != nullptr) && ops.scheduleReset(ops.ctx, factoryReset, reboot, nowMs);
    return build(frame, proto::msg_type::kSetRes, scheduled ? kOk : kFail, reply);
}

/**
 * @brief 0x28 Wi-Fi 网页配置控制（沿用 E1-5.4 normal-version 报文格式）。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧；SET 负载 [0]=1 开启，[1..4] 为 5.4 的 wifiDomain（固定 IP，忽略）。
 * @param nowMs: 当前单调时钟（ms）。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 * @note 查询应答 8 B：[0] 状态（本次启动在蓝牙模式，恒为 0），[1..4] SoftAP IP；
 *       不支持 Wi-Fi 的构建 IP 全 0。开启时先应答 01 01，再由链路模块延迟重启进入 Wi-Fi 模式。
 */
DispatchResult handleWifiCtl(void *self, const proto::FrameView &frame, uint32_t nowMs,
                             Reply &reply) noexcept
{
    const auto &ops = serviceOf(self).ops;
    const bool supported = (ops.wifiConfigSupported != nullptr) && ops.wifiConfigSupported(ops.ctx);
    if (frame.type == proto::msg_type::kQuery) {
        std::array<uint8_t, kWifiReplyLen> payload{};
        payload[kWifiOfsState] = 0U;
        if (supported) {
            std::ranges::copy(kWifiApIp, std::span{payload}.subspan(kWifiOfsIp).begin());
        }
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    if (frame.payload.empty()) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    if (frame.payload[kWifiOfsState] == 0U) {
        // 已处于蓝牙模式，关闭请求无事可做。
        return build(frame, proto::msg_type::kSetRes, kOk, reply);
    }
    const bool scheduled = supported && (frame.payload[kWifiOfsState] == kWifiOpen) &&
                           (ops.scheduleWifiConfig != nullptr) &&
                           ops.scheduleWifiConfig(ops.ctx, nowMs);
    return build(frame, proto::msg_type::kSetRes, scheduled ? kOk : kFail, reply);
}

/**
 * @brief 0x24 回读或异步登记新的天线高。
 * @param self: PhoneCompatService 实例。
 * @param frame: 手机请求。
 * @param nowMs: 当前单调时钟（未用）。
 * @param[out] reply: 应答缓冲或延迟应答钩子。
 * @retval 路由应答结果。
 */
DispatchResult handleHeight(void *self, const proto::FrameView &frame, uint32_t nowMs,
                            Reply &reply) noexcept
{
    static_cast<void>(nowMs);
    auto &service = serviceOf(self);
    const auto &ops = service.ops;
    if (frame.type == proto::msg_type::kQuery) {
        std::array<uint8_t, kHeightReplyLen> payload{};
        if (ops.readHeight != nullptr) {
            const auto value = ops.readHeight(ops.ctx);
            std::copy(value.begin(), value.end(), payload.begin());
        }
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    AntennaHeight value{};
    if ((frame.payload.size() < value.size()) || service.heightWaiting ||
        (ops.startHeight == nullptr)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    std::copy_n(frame.payload.begin(), value.size(), value.begin());
    if (!validAntennaHeight(value) || !ops.startHeight(ops.ctx, value)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    service.heightWaiting = true;
    reply.deferred = DeferredHook{&service, &pollHeightDeferred, &cancelHeightDeferred};
    return DispatchResult::kDeferred;
}

/**
 * @brief 0x25 惯导数据与 0x27 手簿网络占位（set-res 2 B 全 0）。
 * @param frame: 手机请求。
 * @param[out] reply: 应答缓冲。
 * @retval 路由应答结果。
 */
DispatchResult handleSetZero(void *, const proto::FrameView &frame, uint32_t, Reply &reply) noexcept
{
    return build(frame, proto::msg_type::kSetRes, kZero2, reply);
}

/**
 * @brief 0x26 对准开关占位（query 4 B 全 0；set 回 01 01）。
 * @param frame: 手机请求。
 * @param[out] reply: 应答缓冲。
 * @retval 路由应答结果。
 */
DispatchResult handleAlign(void *, const proto::FrameView &frame, uint32_t, Reply &reply) noexcept
{
    if (frame.type == proto::msg_type::kQuery) {
        const std::array<uint8_t, kAlignReplyLen> payload{};
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    if (frame.type == proto::msg_type::kSet) {
        return build(frame, proto::msg_type::kSetRes, kOk, reply);
    }
    return DispatchResult::kDenied;
}

/**
 * @brief 0x29 BASEINFO 占位（set-res 01 01）。
 * @param frame: 手机请求。
 * @param[out] reply: 应答缓冲。
 * @retval 路由应答结果。
 */
DispatchResult handleBaseInfo(void *, const proto::FrameView &frame, uint32_t,
                              Reply &reply) noexcept
{
    return build(frame, proto::msg_type::kSetRes, kOk, reply);
}

/**
 * @brief 获取 0x32 Nav 异步连接测试/中止结果并生成应答。
 * @param ctx: PhoneCompatService 实例。
 * @param[out] reply: 应答缓冲。
 * @retval true 事务已完成并生成应答。
 */
bool pollJsonServerDeferred(void *ctx, uint32_t, Reply &reply) noexcept
{
    auto &service = serviceOf(ctx);
    if (service.ops.jsonServerResult == nullptr) {
        service.jsonServerWaiting = false;
        static_cast<void>(buildMsg(kJsonServerId, proto::msg_type::kSetRes, kFail, reply));
        return true;
    }
    const auto done = service.ops.jsonServerResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.jsonServerWaiting = false;
    static_cast<void>(
        buildMsg(kJsonServerId, proto::msg_type::kSetRes, *done ? kOk : kFail, reply));
    return true;
}

/** @brief 释放 0x32 Nav 异步操作等待。 @param ctx: PhoneCompatService 实例。 */
void cancelJsonServerDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.jsonServerWaiting = false;
    if (service.ops.cancelJsonServer != nullptr) {
        service.ops.cancelJsonServer(service.ops.ctx);
    }
}

constexpr uint8_t kJsonServerErrBadConfig = 6U;
constexpr uint8_t kJsonServerErrBusy = 10U;

/**
 * @brief 0x32 查询：按请求版本返回 v0 42 B 或 v1 扩展配置。
 * @param service: PhoneCompatService 实例。 @param frame: 请求帧。 @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult queryJsonServer(const PhoneCompatService &service, const proto::FrameView &frame,
                               Reply &reply) noexcept
{
    const auto &ops = service.ops;
    const uint8_t version = frame.payload.empty() ? 0U
                                                  : std::min<uint8_t>(frame.payload.front(),
                                                                      kPhoneJsonServerMaxVersion);
    if (ops.readJsonServerV1 != nullptr) {
        auto cfg = ops.readJsonServerV1(ops.ctx);
        if (version == 0U) {
            return build(frame, proto::msg_type::kQueryRes,
                         std::span{cfg}.first(kPhoneJsonServerBytes), reply);
        }
        cfg[kPhoneJsonServerBytes] = version;
        return build(frame, proto::msg_type::kQueryRes, cfg, reply);
    }
    const PhoneJsonServerConfig cfg =
        (ops.readJsonServer != nullptr) ? ops.readJsonServer(ops.ctx) : PhoneJsonServerConfig{};
    return build(frame, proto::msg_type::kQueryRes, cfg, reply);
}

/** @brief 记录 0x32 设置错误码。 @param ops: 服务回调。 @param code: 错误码。 */
void recordJsonServerError(const PhoneCompatOps &ops, uint8_t code) noexcept
{
    if (ops.recordJsonServerError != nullptr) {
        ops.recordJsonServerError(ops.ctx, code);
    }
}

/**
 * @brief 0x32 v1 设置：提交后可延迟到写入完成再应答。
 * @param service: PhoneCompatService 实例。 @param frame: 请求帧。 @param nowMs: 去抖时间戳（ms）。
 * @param[out] reply: 应答缓冲或延迟应答钩子。 @retval 路由分发结果。
 */
DispatchResult setJsonServerV1(PhoneCompatService &service, const proto::FrameView &frame,
                               uint32_t nowMs, Reply &reply) noexcept
{
    const auto &ops = service.ops;
    if (service.jsonServerWaiting) {
        recordJsonServerError(ops, kJsonServerErrBusy);
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    bool deferred = false;
    if (ops.setJsonServerV1 == nullptr ||
        !ops.setJsonServerV1(ops.ctx, frame.payload, nowMs, deferred)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    if (deferred && ops.jsonServerResult != nullptr) {
        service.jsonServerWaiting = true;
        reply.deferred =
            DeferredHook{&service, &pollJsonServerDeferred, &cancelJsonServerDeferred, true};
        return DispatchResult::kDeferred;
    }
    return build(frame, proto::msg_type::kSetRes, kOk, reply);
}

/**
 * @brief 0x32 v0 设置（不超过 42 B）：优先交给 v1 回调同步写入。
 * @param service: PhoneCompatService 实例。 @param frame: 请求帧。 @param nowMs: 去抖时间戳（ms）。
 * @param[out] reply: 应答缓冲。 @retval 路由分发结果。
 */
DispatchResult setJsonServerLegacy(const PhoneCompatService &service, const proto::FrameView &frame,
                                   uint32_t nowMs, Reply &reply) noexcept
{
    const auto &ops = service.ops;
    const auto raw = frame.payload;
    if (ops.setJsonServerV1 != nullptr) {
        bool deferred = false;
        const bool ok = ops.setJsonServerV1(ops.ctx, raw, nowMs, deferred);
        return build(frame, proto::msg_type::kSetRes, ok ? kOk : kFail, reply);
    }
    if (ops.setJsonServer == nullptr) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    PhoneJsonServerConfig cfg{};
    const size_t copyLen = std::min(raw.size(), cfg.size());
    std::copy_n(raw.begin(), copyLen, cfg.begin());
    const bool ok = ops.setJsonServer(ops.ctx, cfg, nowMs);
    return build(frame, proto::msg_type::kSetRes, ok ? kOk : kFail, reply);
}

/**
 * @brief 0x32 Nav HTTP(S)/JSON 服务器配置与状态查询（v0 42 B 兼容 + v1 52 B 扩展）。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param nowMs: 去抖时间戳（ms）。
 * @param[out] reply: 应答缓冲或延迟应答钩子。
 * @retval 路由分发结果。
 */
DispatchResult handleJsonServer(void *self, const proto::FrameView &frame, uint32_t nowMs,
                                Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    auto &service = serviceOf(self);
    if (frame.type == proto::msg_type::kQuery) {
        return queryJsonServer(service, frame, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    const auto raw = frame.payload;
    const bool legacySet =
        raw.size() >= kJsonServerMinSetLen && raw.size() <= kPhoneJsonServerBytes;
    const bool v1Set =
        (raw.size() == kPhoneJsonServerSetCompactBytes || raw.size() == kPhoneJsonServerV1Bytes) &&
        raw[kPhoneJsonServerBytes] == kPhoneJsonServerExtVersion;
    if (v1Set) {
        return setJsonServerV1(service, frame, nowMs, reply);
    }
    if (legacySet) {
        return setJsonServerLegacy(service, frame, nowMs, reply);
    }
    recordJsonServerError(service.ops, kJsonServerErrBadConfig);
    return build(frame, proto::msg_type::kSetRes, kFail, reply);
}

/**
 * @brief 获取 0x33 Nav 组写结果并生成应答。
 * @param ctx: PhoneCompatService 实例。
 * @param[out] reply: 应答缓冲。
 * @retval true 事务已完成并生成应答。
 */
bool pollThingsboardDeferred(void *ctx, uint32_t, Reply &reply) noexcept
{
    auto &service = serviceOf(ctx);
    const auto done = service.ops.thingsboardResult(service.ops.ctx);
    if (!done.has_value()) {
        return false;
    }
    service.thingsboardWaiting = false;
    static_cast<void>(buildMsg(kPhonePppId, proto::msg_type::kSetRes, *done ? kOk : kFail, reply));
    return true;
}

/** @brief 释放 0x33 Nav 组写等待。 @param ctx: PhoneCompatService 实例。 */
void cancelThingsboardDeferred(void *ctx) noexcept
{
    auto &service = serviceOf(ctx);
    service.thingsboardWaiting = false;
    if (service.ops.cancelThingsboard != nullptr) {
        service.ops.cancelThingsboard(service.ops.ctx);
    }
}

/**
 * @brief 0x33 Nav 分支：查询 MQTT 快照或等组写提交后回复。
 * @param service: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲或延迟应答钩子。
 * @retval 路由分发结果。
 */
DispatchResult handleThingsboard(PhoneCompatService &service, const proto::FrameView &frame,
                                 Reply &reply) noexcept
{
    constexpr uint8_t kErrBadConfig = 6U;
    const auto &ops = service.ops;
    if (frame.type == proto::msg_type::kQuery) {
        // 查询负载为请求的扩展版本：空/00 → 86 B，01 → 89 B，02 → 91 B，≥03 → 94 B。
        const uint8_t version =
            frame.payload.empty()
                ? 0U
                : std::min<uint8_t>(frame.payload.front(), kPhoneThingsboardMaxVersion);
        static constexpr std::array<size_t, kPhoneThingsboardMaxVersion + 1U> kSizes{
            kPhoneThingsboardBytes, kPhoneThingsboardV1Bytes, kPhoneThingsboardV2Bytes,
            kPhoneThingsboardV3Bytes};
        auto cfg =
            ops.readThingsboard != nullptr ? ops.readThingsboard(ops.ctx) : PhoneThingsboardReply{};
        cfg[kPhoneThingsboardBytes] = version;
        return build(frame, proto::msg_type::kQueryRes, std::span{cfg}.first(kSizes[version]),
                     reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    const auto raw = frame.payload;
    // 回写查询结果时长度与 ext_ver 必须匹配；v1/v2 只取前 88 B，v3 带 TLS 与间隔。
    const uint8_t ext = raw.size() > kPhoneThingsboardBytes ? raw[kPhoneThingsboardBytes] : 0U;
    const bool v1Set =
        (raw.size() == kPhoneThingsboardSetBytes || raw.size() == kPhoneThingsboardV1Bytes) &&
        ext == kPhoneThingsboardExtVersion;
    const bool v2Set = raw.size() == kPhoneThingsboardV2Bytes && ext == 2U;
    size_t accepted = 0U;
    if (raw.size() == kPhoneThingsboardBytes) {
        accepted = raw.size();
    } else if (v1Set || v2Set) {
        accepted = kPhoneThingsboardSetBytes;
    } else if (raw.size() == kPhoneThingsboardV3Bytes && ext == kPhoneThingsboardMaxVersion) {
        accepted = kPhoneThingsboardV3Bytes;
    }
    if (accepted == 0U) {
        if (ops.recordThingsboardError != nullptr) {
            ops.recordThingsboardError(ops.ctx, kErrBadConfig);
        }
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    if (service.thingsboardWaiting || ops.setThingsboard == nullptr ||
        ops.thingsboardResult == nullptr || !ops.setThingsboard(ops.ctx, raw.first(accepted))) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    service.thingsboardWaiting = true;
    // 等待提交时释放预留额度，使同一会话的重复 SET 能立即进入路由并得到拒绝应答。
    reply.deferred =
        DeferredHook{&service, &pollThingsboardDeferred, &cancelThingsboardDeferred, true};
    return DispatchResult::kDeferred;
}

/**
 * @brief 0x33 Survey 分支：PPP 查询与延迟设置（不支持时直接回 02 02，不下发命令）。
 * @param service: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲或延迟应答钩子。
 * @retval 路由分发结果。
 */
DispatchResult handleSurveyPpp(PhoneCompatService &service, const proto::FrameView &frame,
                               Reply &reply) noexcept
{
    const auto &ops = service.ops;
    const bool supported = (ops.pppSupported == nullptr) || ops.pppSupported(ops.ctx);
    if (frame.type == proto::msg_type::kQuery) {
        const bool enabled = supported && (ops.readPpp != nullptr) && ops.readPpp(ops.ctx);
        const std::array<uint8_t, kPppReplyLen> payload{uint8_t{enabled}};
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    if (!supported || frame.payload.empty() || (frame.payload.front() > 1U) || service.pppWaiting ||
        (ops.startPpp == nullptr) || !ops.startPpp(ops.ctx, frame.payload.front() != 0U)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    service.pppWaiting = true;
    reply.deferred = DeferredHook{&service, &pollPppDeferred, &cancelPppDeferred};
    return DispatchResult::kDeferred;
}

/**
 * @brief 0x33 入口：Nav 走 Thingsboard，Survey 走 PPP。
 * @param self: PhoneCompatService 实例。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲或延迟应答钩子。
 * @retval 路由分发结果。
 */
DispatchResult handlePppOrThingsboard(void *self, const proto::FrameView &frame, uint32_t,
                                      Reply &reply) noexcept
{
    auto &service = serviceOf(self);
    if (appKindFromSender(frame.sender) == AppKind::kNav) {
        return handleThingsboard(service, frame, reply);
    }
    return handleSurveyPpp(service, frame, reply);
}

/** @brief 分派 Nav 证书命令。 @param self: PhoneCompatService 实例。 @param frame: 请求帧。
 * @param nowMs: 单调时钟。 @param[out] reply: 应答或延迟应答钩子。 @retval 路由结果。 */
DispatchResult handleCa(void *self, const proto::FrameView &frame, uint32_t nowMs,
                        Reply &reply) noexcept
{
    const auto &ops = serviceOf(self).ops;
    if (appKindFromSender(frame.sender) != AppKind::kNav || ops.ca == nullptr) {
        return DispatchResult::kDenied;
    }
    return ops.ca(ops.ctx, frame, nowMs, reply);
}

/** @brief 同步组装 0x60/61/62 Nav 应答，长帧复用 0x0A 工作区。
 * @param frame: 请求。 @param reply: 普通应答。 @retval 路由结果。 @note 仅 kLink。 */
DispatchResult replyFence(const proto::FrameView &frame, Reply &reply) noexcept
{
    auto &nav = navGsvReply();
    const auto wire = nav.active ? nav.buffer : std::span{reply.buf}.subspan(0U);
    const auto payload =
        wire.subspan(proto::kHeaderLen, wire.size() - proto::kHeaderLen - proto::kCrcLen);
    const size_t len = nav.fence(nav.fenceContext, frame, payload, reply.deferred);
    if (reply.deferred.poll != nullptr) {
        return DispatchResult::kDeferred;
    }
    if (len == 0U || len > payload.size()) {
        return build(frame, proto::responseType(frame.type), kFail, reply);
    }
    size_t &length = nav.active ? nav.length : reply.len;
    const auto status =
        proto::buildFrame(wire, frame.msgId, proto::sender::kDevice,
                          proto::responseType(frame.type), payload.first(len), length);
    return fw::isOk(status) ? DispatchResult::kReply : DispatchResult::kNoReply;
}

/**
 * @brief 0x60 Nav 电子围栏列表占位（query 1 B：[0]=0）。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleFenceList(void *, const proto::FrameView &frame, uint32_t,
                               Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    if (frame.type != proto::msg_type::kQuery) {
        return DispatchResult::kDenied;
    }
    if (navGsvReply().fence != nullptr) {
        return replyFence(frame, reply);
    }
    const std::array<uint8_t, kFenceListReplyLen> payload{0U};
    return build(frame, proto::msg_type::kQueryRes, payload, reply);
}

/**
 * @brief 0x61/0x62 Nav 电子围栏详情与编辑占位（query/set 均回 02 02）。
 * @param frame: 请求帧。
 * @param[out] reply: 应答缓冲。
 * @retval 路由分发结果。
 */
DispatchResult handleFenceUnsupported(void *, const proto::FrameView &frame, uint32_t,
                                      Reply &reply) noexcept
{
    if (appKindFromSender(frame.sender) != AppKind::kNav) {
        return DispatchResult::kNoReply;
    }
    if (navGsvReply().fence != nullptr &&
        (frame.type == proto::msg_type::kQuery || frame.type == proto::msg_type::kSet)) {
        return replyFence(frame, reply);
    }
    if (frame.type == proto::msg_type::kQuery) {
        return build(frame, proto::msg_type::kQueryRes, kFail, reply);
    }
    if (frame.type == proto::msg_type::kSet) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    return DispatchResult::kDenied;
}

/** @brief 按接收机星座能力掩码填充 0x06 Survey 查询应答载荷（无能力掩码时保持旧行为返回存储/默认值）。 @param ops: 手机回调表。 @param capsMask: 支持的星座能力位图。 @param[out] payload: 12 字节应答载荷。 */
void fillSatTrackQueryPayload(const PhoneCompatOps &ops, uint8_t capsMask,
                              std::array<uint8_t, kSatTrackLen> &payload) noexcept
{
    const SatTrackConfig cfg =
        (ops.readSatConfig != nullptr) ? ops.readSatConfig(ops.ctx) : SatTrackConfig::defaults();
    payload[kSatOfsCutoff] = cfg.cutoffDeg;
    if (capsMask == 0U) {
        payload[kSatOfsGps] = cfg.gps;
        payload[kSatOfsGlo] = cfg.glo;
        payload[kSatOfsBds] = cfg.bds;
        payload[kSatOfsGal] = cfg.gal;
        payload[kSatOfsSbas] = cfg.sbas;
        return;
    }
    const bool gpsRequired = (capsMask & kSatCapGpsRequired) != 0U;
    payload[kSatOfsGps] = gpsRequired ? 1U : (((capsMask & kSatCapGps) != 0U) ? cfg.gps : 0U);
    payload[kSatOfsGlo] = ((capsMask & kSatCapGlo) != 0U) ? cfg.glo : 0U;
    payload[kSatOfsBds] = ((capsMask & kSatCapBds) != 0U) ? cfg.bds : 0U;
    payload[kSatOfsGal] = ((capsMask & kSatCapGal) != 0U) ? cfg.gal : 0U;
    payload[kSatOfsSbas] = ((capsMask & kSatCapSbas) != 0U) ? cfg.sbas : 0U;
}

/**
 * @brief 校验 0x06 卫星配置请求是否满足当前接收机能力掩码（含 F9P 强制 GPS 与 SBAS 门控）。
 * @param cfg: 手机请求配置。
 * @param capsMask: 接收机星座能力位图。
 * @retval true 允许下发；false 违反强制 GPS 或尝试启用不支持星座。
 */
bool satConfigAllowedByCaps(const SatTrackConfig &cfg, uint8_t capsMask) noexcept
{
    if (capsMask == 0U) {
        return false;
    }
    const bool gpsRequired = (capsMask & kSatCapGpsRequired) != 0U;
    if (gpsRequired) {
        if (cfg.gps == 0U) {
            return false;
        }
    } else if ((cfg.gps != 0U) && ((capsMask & kSatCapGps) == 0U)) {
        return false;
    }
    if (((cfg.glo != 0U) && ((capsMask & kSatCapGlo) == 0U)) ||
        ((cfg.bds != 0U) && ((capsMask & kSatCapBds) == 0U)) ||
        ((cfg.gal != 0U) && ((capsMask & kSatCapGal) == 0U)) ||
        ((cfg.sbas != 0U) && ((capsMask & kSatCapSbas) == 0U))) {
        return false;
    }
    return true;
}

} // namespace

DispatchResult PhoneCompatService::handleSurveySatTrack(void *self, const proto::FrameView &frame,
                                                        uint32_t, Reply &reply) noexcept
{
    auto &service = serviceOf(self);
    const auto &ops = service.ops;
    const uint8_t capsMask = (ops.satCapsMask != nullptr) ? ops.satCapsMask(ops.ctx) : kSatCapAll;
    if (frame.type == proto::msg_type::kQuery) {
        std::array<uint8_t, kSatTrackLen> payload{};
        fillSatTrackQueryPayload(ops, capsMask, payload);
        return build(frame, proto::msg_type::kQueryRes, payload, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return DispatchResult::kDenied;
    }
    if ((capsMask == 0U) || (frame.payload.size() < kSatMinSetLen)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    const SatTrackConfig cfg{
        .cutoffDeg = frame.payload[kSatOfsCutoff],
        .gps = frame.payload[kSatOfsGps],
        .glo = frame.payload[kSatOfsGlo],
        .bds = frame.payload[kSatOfsBds],
        .gal = frame.payload[kSatOfsGal],
        .sbas = frame.payload[kSatOfsSbas],
    };
    if (!validSatTrackConfig(cfg) || !satConfigAllowedByCaps(cfg, capsMask) || service.satWaiting ||
        (ops.startSatConfig == nullptr) || !ops.startSatConfig(ops.ctx, cfg)) {
        return build(frame, proto::msg_type::kSetRes, kFail, reply);
    }
    service.satWaiting = true;
    reply.deferred = DeferredHook{&service, &pollSatDeferred, &cancelSatDeferred};
    return DispatchResult::kDeferred;
}

RouteTable PhoneCompatService::table() noexcept
{
    static constexpr std::array<Route, kRouteCount> kRoutes{{
        {kSnPnId, kRolePhone, &handleSnPn},
        {kGsmInfoId, kRolePhone, &handleGsmInfo},
        {kNavGsvId, kRolePhone, &handleGsv},
        {kNavMountpointsId, kRolePhone, &handleMountpoints},
        {kNtripId, kRolePhone, &handleNtrip},
        {kReserved13Id, kRolePhone, &handleReserved13},
        {kOtaId, kRolePhone, &handleOta},
        {kResetId, kRolePhone, &handleReset},
        {kHeightId, kRolePhone, &handleHeight},
        {kInsId, kRolePhone, &handleSetZero},
        {kAlignId, kRolePhone, &handleAlign},
        {kHandNetId, kRolePhone, &handleSetZero},
        {kWifiCtlId, kRolePhone, &handleWifiCtl},
        {kBaseInfoId, kRolePhone, &handleBaseInfo},
        {kJsonServerId, kRolePhone, &handleJsonServer},
        {kPhonePppId, kRolePhone, &handlePppOrThingsboard},
        {kPhoneSpeakerStatusId, kRolePhone, &handleSpeakerStatus},
        {kCaId, kRolePhone, &handleCa},
        {kFenceListId, kRolePhone, &handleFenceList},
        {kFenceDetailId, kRolePhone, &handleFenceUnsupported},
        {kFenceEditId, kRolePhone, &handleFenceUnsupported},
    }};
    return {this, kRoutes};
}

} // namespace services
} // namespace core
