// 手机兼容路由（Nav/Survey 双模式）与通用延迟应答回归。仅主机单线程运行。
#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

#include "NavGsvReply.hpp"
#include "PhoneCompatService.hpp"
#include "core/LinkService.hpp"
#include "core/services/DeviceService.hpp"
#include "unity.h"

namespace {

constexpr uint16_t kSatTrack = 0x06U;
constexpr uint16_t kSnPn = 0x08U;
constexpr uint16_t kGsmInfo = 0x09U;
constexpr uint16_t kGsv = 0x0AU;
constexpr uint16_t kMountpoints = 0x11U;
constexpr uint16_t kNtrip = 0x12U;
constexpr uint16_t kReserved13 = 0x13U;
constexpr uint16_t kOta = 0x1DU;
constexpr uint16_t kReset = 0x1EU;
constexpr uint16_t kHeight = 0x24U;
constexpr uint16_t kIns = 0x25U;
constexpr uint16_t kAlign = 0x26U;
constexpr uint16_t kHandNet = 0x27U;
constexpr uint16_t kWifiCtl = 0x28U;
constexpr uint16_t kBaseInfo = 0x29U;
constexpr uint16_t kJsonServer = 0x32U;
constexpr uint16_t kPppOrTb = 0x33U;
constexpr uint16_t kFenceList = 0x60U;
constexpr uint16_t kFenceDetail = 0x61U;
constexpr uint16_t kFenceEdit = 0x62U;

constexpr uint8_t kNav = proto::sender::kApp;
constexpr uint8_t kSurvey = proto::sender::kPanel;
constexpr auto kQuery = proto::msg_type::kQuery;
constexpr auto kSet = proto::msg_type::kSet;
constexpr auto kQueryRes = proto::msg_type::kQueryRes;
constexpr auto kSetRes = proto::msg_type::kSetRes;

constexpr core::AntennaHeight kOneAndHalf{0, 0, 0, 0, 0, 0, 0xF8, 0x3F};
constexpr std::array<uint8_t, 2U> kOk{1U, 1U};
constexpr std::array<uint8_t, 2U> kFail{2U, 2U};
constexpr std::array<uint8_t, 2U> kZero2{};
constexpr size_t kSnPnReplyLen = 48U;
constexpr size_t kGsmReplyLen = 96U;
constexpr size_t kReserved13Len = 132U;
constexpr size_t kHeightReplyLen = 16U;
constexpr size_t kAlignReplyLen = 4U;
constexpr size_t kPppReplyLen = 4U;
constexpr size_t kMountpointLen = 4U;
constexpr size_t kResetLen = 4U;

struct Store {
    core::AntennaHeight height{};
    std::optional<bool> heightDone{};
    unsigned heightRequests = 0U;
    unsigned heightCancels = 0U;
    bool pppSupported = true;
    bool ppp = false;
    std::optional<bool> pppDone{};
    unsigned pppRequests = 0U;
    unsigned pppCancels = 0U;
    uint8_t satCapsMask = core::kSatCapAll;
    core::SatTrackConfig sat{};
    std::optional<bool> satDone{};
    unsigned satRequests = 0U;
    unsigned satCancels = 0U;
    core::PhoneSnPn snPn{};
    std::optional<bool> snPnDone{};
    unsigned snPnRequests = 0U;
    unsigned snPnCancels = 0U;
    std::string_view gsv{};
    core::PhoneNtripConfig ntrip{};
    core::PhoneJsonServerConfig jsonSrv{};
    unsigned resetCalls = 0U;
    bool lastFactory = false;
    bool lastReboot = false;
    uint32_t lastResetNow = 0U;
    bool wifiSupported = true;
    bool wifiAccept = true;
    mutable unsigned speakerReads = 0U; // const 读回调计数（仅测试替身）
    unsigned wifiCalls = 0U;
    uint32_t lastWifiNow = 0U;
};

/** @brief 构造手机回调替身。 @param store: 测试状态。 @retval 回调表。 */
core::services::PhoneCompatOps makeOps(Store &store)
{
    return {
        .ctx = &store,
        .readHeight =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->height; },
        .startHeight =
            [](void *ctx, const core::AntennaHeight &height) noexcept {
                auto &state = *static_cast<Store *>(ctx);
                ++state.heightRequests;
                state.height = height;
                state.heightDone.reset();
                return true;
            },
        .heightResult =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->heightDone; },
        .cancelHeight = [](void *ctx) noexcept { ++static_cast<Store *>(ctx)->heightCancels; },
        .pppSupported =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->pppSupported; },
        .readPpp = [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->ppp; },
        .startPpp =
            [](void *ctx, bool enabled) noexcept {
                auto &state = *static_cast<Store *>(ctx);
                ++state.pppRequests;
                state.ppp = enabled;
                state.pppDone.reset();
                return true;
            },
        .pppResult =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->pppDone; },
        .cancelPpp = [](void *ctx) noexcept { ++static_cast<Store *>(ctx)->pppCancels; },
        .satCapsMask =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->satCapsMask; },
        .readSatConfig =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->sat; },
        .startSatConfig =
            [](void *ctx, const core::SatTrackConfig &cfg) noexcept {
                auto &state = *static_cast<Store *>(ctx);
                ++state.satRequests;
                state.sat = cfg;
                state.satDone.reset();
                return true;
            },
        .satConfigResult =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->satDone; },
        .cancelSatConfig = [](void *ctx) noexcept { ++static_cast<Store *>(ctx)->satCancels; },
        .readSnPn = [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->snPn; },
        .startSnPn =
            [](void *ctx, const core::PhoneSnPn &snPn) noexcept {
                auto &state = *static_cast<Store *>(ctx);
                ++state.snPnRequests;
                state.snPn = snPn;
                state.snPnDone.reset();
                return true;
            },
        .snPnResult =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->snPnDone; },
        .cancelSnPn = [](void *ctx) noexcept { ++static_cast<Store *>(ctx)->snPnCancels; },
        .readLatestGsv = [](const void *ctx, std::span<uint8_t> dst) noexcept -> size_t {
            const auto text = static_cast<const Store *>(ctx)->gsv;
            if (text.empty() || (text.size() > dst.size())) {
                return 0U;
            }
            std::memcpy(dst.data(), text.data(), text.size());
            return text.size();
        },
        .readNtrip =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->ntrip; },
        .setNtrip =
            [](void *ctx, const core::PhoneNtripConfig &cfg, uint32_t) noexcept {
                static_cast<Store *>(ctx)->ntrip = cfg;
                return true;
            },
        .readJsonServer =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->jsonSrv; },
        .setJsonServer =
            [](void *ctx, const core::PhoneJsonServerConfig &cfg, uint32_t) noexcept {
                static_cast<Store *>(ctx)->jsonSrv = cfg;
                return true;
            },
        .scheduleReset =
            [](void *ctx, bool factory, bool reboot, uint32_t nowMs) noexcept {
                auto &state = *static_cast<Store *>(ctx);
                ++state.resetCalls;
                state.lastFactory = factory;
                state.lastReboot = reboot;
                state.lastResetNow = nowMs;
                return true;
            },
        .wifiConfigSupported =
            [](const void *ctx) noexcept { return static_cast<const Store *>(ctx)->wifiSupported; },
        .scheduleWifiConfig =
            [](void *ctx, uint32_t nowMs) noexcept {
                auto &state = *static_cast<Store *>(ctx);
                ++state.wifiCalls;
                state.lastWifiNow = nowMs;
                return state.wifiAccept;
            },
        .readSpeakerStatus =
            [](const void *ctx) noexcept {
                ++static_cast<const Store *>(ctx)->speakerReads;
                core::PhoneSpeakerStatus out{};
                out[0] = 1U;
                out[1] = 3U;
                out[63] = 0xA5U;
                return out;
            },
        .readSpeakerStatusV2 =
            [](const void *ctx) noexcept {
                ++static_cast<const Store *>(ctx)->speakerReads;
                core::PhoneSpeakerStatusV2 out{};
                out[0] = 2U;
                out[1] = 3U;
                out[59] = 1U;
                out[64] = 'P';
                out[80] = 'V';
                out[95] = 0x5AU;
                return out;
            },
    };
}

/** @brief 解码并比较整帧字段。 @param bytes: 应答帧。 @param msg: 消息号。 @param type: 类型。 @param payload: 负载。 */
void checkReply(std::span<const uint8_t> bytes, uint16_t msg, uint8_t type,
                std::span<const uint8_t> payload)
{
    proto::FrameParser parser{};
    proto::FrameView frame{};
    proto::ParseResult result = proto::ParseResult::kNone;
    for (const auto byte : bytes) {
        result = parser.feed(byte, frame);
    }
    TEST_ASSERT_TRUE(result == proto::ParseResult::kFrame);
    TEST_ASSERT_EQUAL_UINT16(msg, frame.msgId);
    TEST_ASSERT_EQUAL_UINT8(type, frame.type);
    TEST_ASSERT_EQUAL_UINT8(proto::sender::kDevice, frame.sender);
    TEST_ASSERT_EQUAL_UINT(payload.size(), frame.payload.size());
    TEST_ASSERT_TRUE(std::ranges::equal(payload, frame.payload));
}

struct RouterFixture {
    Store store{};
    core::services::DeviceService device{};
    core::services::PhoneCompatService phone{};
    core::CommandRouter router{};
    core::Reply reply{};

    RouterFixture()
    {
        phone.ops = makeOps(store);
        device.setSatTrackSurveyHook(&core::services::PhoneCompatService::handleSurveySatTrack,
                                     &phone);
        const std::array tables{device.table(), phone.table()};
        TEST_ASSERT_TRUE(fw::isOk(router.init(tables)));
    }

    void expectReply(uint8_t sender, uint16_t msg, uint8_t req, std::span<const uint8_t> in,
                     uint8_t resType, std::span<const uint8_t> out, uint32_t nowMs = 0U)
    {
        const proto::FrameView frame{.msgId = msg, .sender = sender, .type = req, .payload = in};
        TEST_ASSERT_TRUE(router.handle(core::Role::kPhone, frame, nowMs, reply) ==
                         core::DispatchResult::kReply);
        checkReply(reply.bytes(), msg, resType, out);
    }

    void expectDenied(uint8_t sender, uint16_t msg, uint8_t req, std::span<const uint8_t> in = {})
    {
        const proto::FrameView frame{.msgId = msg, .sender = sender, .type = req, .payload = in};
        TEST_ASSERT_TRUE(router.handle(core::Role::kPhone, frame, 0U, reply) ==
                         core::DispatchResult::kDenied);
    }

    void expectNoReply(uint8_t sender, uint16_t msg, uint8_t req, std::span<const uint8_t> in = {})
    {
        const proto::FrameView frame{.msgId = msg, .sender = sender, .type = req, .payload = in};
        TEST_ASSERT_TRUE(router.handle(core::Role::kPhone, frame, 0U, reply) ==
                         core::DispatchResult::kNoReply);
    }
};

/** @brief 拉表尚未完成时须保留延迟应答。 */
void testMountpointsWaitForResult()
{
    RouterFixture f;
    auto ops = makeOps(f.store);
    ops.readNtripMounts = [](void *, std::span<uint8_t>) noexcept -> size_t { return 0U; };
    f.phone.ops = ops;
    const proto::FrameView query{.msgId = kMountpoints, .sender = kNav, .type = kQuery};
    TEST_ASSERT_EQUAL(core::DispatchResult::kDeferred,
                      f.router.handle(core::Role::kPhone, query, 0U, f.reply));
}

/** @brief 覆盖两类 App 对通用消息（0x09/0x12/0x13/0x24/0x25/0x26/0x27/0x29）与保留 ID 的应答。 */
void testSharedMessagesBothApps()
{
    RouterFixture f;
    for (const uint8_t sender : {kNav, kSurvey}) {
        // 无回调时 0x09 回零，短 SET 被拒绝。
        f.expectReply(sender, kGsmInfo, kQuery, {}, kQueryRes, std::array<uint8_t, kGsmReplyLen>{});
        f.expectReply(sender, kGsmInfo, kSet, {}, kSetRes, std::array<uint8_t, 2U>{1U, 0U});

        // 0x12 NTRIP 配置（112 B 回显）
        core::PhoneNtripConfig ntrip{};
        ntrip[1U] = 1U;
        ntrip[8U] = 'a';
        ntrip[108U] = 2U;
        f.expectReply(sender, kNtrip, kSet, std::span{ntrip}.first(10U), kSetRes,
                      std::array<uint8_t, 2U>{1U, 0U});
        f.expectReply(sender, kNtrip, kSet, ntrip, kSetRes, kOk);
        f.expectReply(sender, kNtrip, kQuery, {}, kQueryRes, ntrip);

        // 0x13 132 B 全 0
        f.expectReply(sender, kReserved13, kQuery, {}, kQueryRes,
                      std::array<uint8_t, kReserved13Len>{});

        // 0x24 天线高（Query 同步返回，合法 Set 走异步 kDeferred）
        std::array<uint8_t, kHeightReplyLen> heightOut{};
        f.store.height = {};
        f.expectReply(sender, kHeight, kQuery, {}, kQueryRes, heightOut);
        f.store.height = kOneAndHalf;
        std::copy(kOneAndHalf.begin(), kOneAndHalf.end(), heightOut.begin());
        f.expectReply(sender, kHeight, kQuery, {}, kQueryRes, heightOut);

        // 0x25 / 0x26 / 0x27 / 0x29
        f.expectReply(sender, kIns, kQuery, {}, kSetRes, kZero2);
        f.expectReply(sender, kAlign, kQuery, {}, kQueryRes, std::array<uint8_t, kAlignReplyLen>{});
        f.expectReply(sender, kAlign, kSet, std::array<uint8_t, 1U>{1U}, kSetRes, kOk);
        f.expectReply(sender, kHandNet, kSet, {}, kSetRes, kZero2);
        f.expectReply(sender, kBaseInfo, kSet, {}, kSetRes, kOk);

        // 0x30/0x36 仍不回复；0x34 已由 CA1 登记为 Nav 证书命令，未接入 ca 回调（本夹具）或
        // 非 Nav 发送方时由 handler 拒绝（kDenied），不再是“未登记”的 kNoReply。
        for (const uint16_t msg : std::array<uint16_t, 2U>{0x30U, 0x36U}) {
            f.expectNoReply(sender, msg, kQuery);
        }
        f.expectDenied(sender, 0x34U, kQuery);
    }

    // 0x24 非法天线高（越界/负值/Inf/NaN/短包）
    for (const auto &bad :
         std::array<core::AntennaHeight, 4U>{{{0, 0, 0, 0, 0, 0, 0x26, 0x40},     // 11 m
                                              {0, 0, 0, 0, 0, 0, 0xF0, 0xBF},     // -1 m
                                              {0, 0, 0, 0, 0, 0, 0xF0, 0x7F},     // +Inf
                                              {0, 0, 0, 0, 0, 0, 0xF8, 0x7F}}}) { // NaN
        f.expectReply(kSurvey, kHeight, kSet, bad, kSetRes, kFail);
    }
    f.expectReply(kSurvey, kHeight, kSet, {}, kSetRes, kFail);
    TEST_ASSERT_TRUE(f.router.handle(core::Role::kAlarm, {.msgId = kHeight}, 0U, f.reply) ==
                     core::DispatchResult::kDenied);
}

/** @brief 覆盖 Nav 专属消息（0x08/0x0A/0x11/0x1D/0x1E/0x32/0x60/0x61/0x62）在两类 App 下的行为。 */
void testNavOnlyMessagesBothApps()
{
    RouterFixture f;

    // 0x08 SN/PN（短包同步回 02 02，合法 Set 走异步 kDeferred，Query 回 48 B）
    core::PhoneSnPn snPn{};
    std::memcpy(snPn.data(), "SN123456", 8U);
    std::memcpy(snPn.data() + core::kPhoneSnBytes, "1000190000002000", 16U);
    f.store.snPn = snPn;
    std::array<uint8_t, kSnPnReplyLen> snPnOut{};
    std::copy(snPn.begin(), snPn.end(), snPnOut.begin());
    f.expectReply(kNav, kSnPn, kSet, std::span{snPn}.first(10U), kSetRes, kFail);
    f.expectReply(kNav, kSnPn, kQuery, {}, kQueryRes, snPnOut);
    f.expectNoReply(kSurvey, kSnPn, kQuery);
    f.expectNoReply(kSurvey, kSnPn, kSet, snPn);

    // 0x0A GSV
    f.expectReply(kNav, kGsv, kQuery, {}, kQueryRes, kFail);
    f.store.gsv = "$GPGSV,1,1,01,01,45,120,42*4D\r\n";
    f.expectReply(kNav, kGsv, kQuery, {}, kQueryRes,
                  std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(f.store.gsv.data()),
                                           f.store.gsv.size()});
    f.expectNoReply(kSurvey, kGsv, kQuery);

    // 0x11 挂载点列表
    f.expectReply(kNav, kMountpoints, kQuery, {}, kQueryRes,
                  std::array<uint8_t, kMountpointLen>{1U, 0U, 0U, 0U});
    f.expectNoReply(kSurvey, kMountpoints, kQuery);

    // 0x1D OTA
    f.expectReply(kNav, kOta, kSet, {}, kSetRes, kFail);
    f.expectNoReply(kSurvey, kOta, kSet);

    // 0x1E 恢复/重启
    f.expectReply(kNav, kReset, kSet, std::array<uint8_t, 2U>{1U, 0U}, kSetRes, kFail);
    f.expectReply(kNav, kReset, kSet, std::array<uint8_t, kResetLen>{1U, 0U, 0U, 0U}, kSetRes, kOk,
                  500U);
    TEST_ASSERT_EQUAL_UINT(1U, f.store.resetCalls);
    TEST_ASSERT_TRUE(f.store.lastFactory);
    TEST_ASSERT_FALSE(f.store.lastReboot);
    TEST_ASSERT_EQUAL_UINT32(500U, f.store.lastResetNow);
    f.expectReply(kNav, kReset, kSet, std::array<uint8_t, kResetLen>{0U, 0U, 0U, 1U}, kSetRes, kOk,
                  600U);
    TEST_ASSERT_EQUAL_UINT(2U, f.store.resetCalls);
    TEST_ASSERT_FALSE(f.store.lastFactory);
    TEST_ASSERT_TRUE(f.store.lastReboot);
    f.expectNoReply(kSurvey, kReset, kSet, std::array<uint8_t, kResetLen>{0U, 0U, 0U, 1U});

    // 0x32 JSON 服务器
    core::PhoneJsonServerConfig jsonSrv{};
    jsonSrv[0U] = 'h';
    jsonSrv[36U] = 1U;
    f.expectReply(kNav, kJsonServer, kSet, std::span{jsonSrv}.first(10U), kSetRes, kFail);
    f.expectReply(kNav, kJsonServer, kSet, jsonSrv, kSetRes, kOk);
    f.expectReply(kNav, kJsonServer, kQuery, {}, kQueryRes, jsonSrv);
    f.expectNoReply(kSurvey, kJsonServer, kQuery);

    // 0x60/0x61/0x62 电子围栏
    f.expectReply(kNav, kFenceList, kQuery, {}, kQueryRes, std::array<uint8_t, 1U>{0U});
    f.expectReply(kNav, kFenceDetail, kQuery, {}, kQueryRes, kFail);
    f.expectReply(kNav, kFenceDetail, kSet, {}, kSetRes, kFail);
    f.expectReply(kNav, kFenceEdit, kQuery, {}, kQueryRes, kFail);
    f.expectReply(kNav, kFenceEdit, kSet, {}, kSetRes, kFail);
    f.expectNoReply(kSurvey, kFenceList, kQuery);
    f.expectNoReply(kSurvey, kFenceDetail, kQuery);
    f.expectNoReply(kSurvey, kFenceEdit, kSet);
}

/** @brief 覆盖 0x06 与 0x33 在 Nav 与 Survey 下的双语义及 PPP 不支持分支（不发命令）。 */
void testDualAppMessagesAndPppGate()
{
    RouterFixture f;

    // 0x06：Nav 保持占位（query 12 B 全 0，set 回 01 01）；Survey 返回真实截止角/星座
    f.expectReply(kNav, kSatTrack, kQuery, {}, kQueryRes,
                  std::array<uint8_t, core::kSatTrackLen>{});
    f.expectReply(kNav, kSatTrack, kSet, {}, kSetRes, kOk);

    f.store.sat = {.cutoffDeg = 10U, .gps = 1U, .glo = 0U, .bds = 1U, .gal = 1U, .sbas = 1U};
    std::array<uint8_t, core::kSatTrackLen> expectedSat{};
    expectedSat[1U] = 10U;
    expectedSat[4U] = 1U;
    expectedSat[5U] = 0U;
    expectedSat[6U] = 1U;
    expectedSat[7U] = 1U;
    expectedSat[8U] = 1U;
    f.expectReply(kSurvey, kSatTrack, kQuery, {}, kQueryRes, expectedSat);

    // 0x06 Survey 按 gnssCaps 能力掩码应答：部分能力按位遮蔽；无能力（capsMask==0）时 query 保持旧行为返回存储/默认值，set 仍拒收。
    f.store.satCapsMask = core::kSatCapGps | core::kSatCapBds;
    auto maskedSat = expectedSat;
    maskedSat[7U] = 0U; // GAL 未在能力掩码内
    maskedSat[8U] = 0U; // SBAS 未在能力掩码内
    f.expectReply(kSurvey, kSatTrack, kQuery, {}, kQueryRes, maskedSat);
    f.store.satCapsMask = 0U;
    f.expectReply(kSurvey, kSatTrack, kQuery, {}, kQueryRes, expectedSat);
    f.expectReply(kSurvey, kSatTrack, kSet, expectedSat, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f.store.satRequests);
    f.store.satCapsMask = core::kSatCapAll;

    // 0x06 Survey 非法截止角与短包直接回 02 02 且不下发命令
    auto badSat = expectedSat;
    badSat[1U] = 91U;
    f.expectReply(kSurvey, kSatTrack, kSet, badSat, kSetRes, kFail);
    f.expectReply(kSurvey, kSatTrack, kSet, std::span{expectedSat}.first(5U), kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f.store.satRequests);

    // Nav 走 MQTT 分支，完整配置与延迟应答在 main_host_check 验证。
    const std::array<uint8_t, core::kPhoneThingsboardBytes> tb{};
    f.expectReply(kNav, kPppOrTb, kSet, tb, kSetRes, kFail);
    f.expectReply(kNav, kPppOrTb, kQuery, {}, kQueryRes, tb);

    // 0x33 Survey PPP 不支持（CM680）：query 恒回 0，set 直接回 02 02 且不发任何命令
    f.store.ppp = true;
    f.store.pppSupported = false;
    f.expectReply(kSurvey, kPppOrTb, kQuery, {}, kQueryRes, std::array<uint8_t, kPppReplyLen>{});
    f.expectReply(kSurvey, kPppOrTb, kSet, std::array<uint8_t, 1U>{1U}, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f.store.pppRequests);

    // 0x33 Survey PPP 支持（UM98x）：query 回 1，非法参数回 02 02
    f.store.pppSupported = true;
    f.expectReply(kSurvey, kPppOrTb, kQuery, {}, kQueryRes,
                  std::array<uint8_t, kPppReplyLen>{1U, 0U, 0U, 0U});
    f.expectReply(kSurvey, kPppOrTb, kSet, {}, kSetRes, kFail);
    f.expectReply(kSurvey, kPppOrTb, kSet, std::array<uint8_t, 1U>{2U}, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f.store.pppRequests);
}

/** 记录延迟应答及其预留状态的主机传输替身。 */
class ReplyTransport final : public core::Transport {
public:
    /** @brief 兼容接口。 @retval 当前替身只接受额度提交。 */
    fw::Status write(core::SessionHandle, std::span<const uint8_t>, uint32_t) noexcept override
    {
        return fw::Status::kNotSupported;
    }
    /** @brief 接受断开。 @retval kOk。 */
    fw::Status disconnect(core::SessionHandle) noexcept override
    {
        return fw::Status::kOk;
    }
    /** @brief 声明额度支持。 @retval true。 */
    bool supportsCredit() const noexcept override
    {
        return true;
    }
    /** @brief 标记额度。 @retval 是否成功预留。 */
    fw::Status reserveReply(core::SessionHandle, core::ReplyCredit &credit) noexcept override
    {
        if (reservedCount >= 2U) {
            return fw::Status::kBusy;
        }
        ++reservedCount;
        credit.serial = ++nextSerial;
        credit.capacity = proto::kShortFrame;
        return fw::Status::kOk;
    }
    /** @brief 提交并记录报文。 @param credit: 预留额度。 @param bytes: 应答。 @retval kOk。 */
    fw::Status commitReply(const core::ReplyCredit &credit,
                           std::span<const uint8_t> bytes) noexcept override
    {
        TEST_ASSERT_TRUE(reservedCount > 0U);
        TEST_ASSERT_TRUE(credit.capacity >= bytes.size());
        --reservedCount;
        ++commits;
        len = bytes.size();
        std::copy(bytes.begin(), bytes.end(), frame.begin());
        return fw::Status::kOk;
    }
    /** @brief 释放预留额度。 */
    void cancelReply(const core::ReplyCredit &) noexcept override
    {
        TEST_ASSERT_TRUE(reservedCount > 0U);
        --reservedCount;
        ++cancelCount;
    }

    std::array<uint8_t, proto::kMaxFrame> frame{};
    size_t len = 0U;
    unsigned reservedCount = 0U;
    unsigned cancelCount = 0U;
    unsigned commits = 0U;
    uint32_t nextSerial = 0U;
};

/** @brief 0x11 同步和延迟均使用长额度，连发后普通短应答不受工作区影响。 */
void testMountpointsReuseLongReply()
{
    struct Source {
        std::array<uint8_t, 516U> payload{1U, 32U, 0U, 0U};
        bool deferred = false;
        bool ready = false;
        unsigned cancels = 0U;
    } source;
    for (size_t i = 4U; i < source.payload.size(); ++i) {
        source.payload[i] = static_cast<uint8_t>('A' + i % 26U);
    }
    core::services::PhoneCompatService phone{
        .ops = {
            .ctx = &source,
            .readNtripMounts = [](void *ctx, std::span<uint8_t> out) noexcept -> size_t {
                const auto &state = *static_cast<const Source *>(ctx);
                if (state.deferred) {
                    return 0U;
                }
                TEST_ASSERT_TRUE(out.size() >= state.payload.size());
                std::copy(state.payload.begin(), state.payload.end(), out.begin());
                return state.payload.size();
            },
            .pollNtripMounts = [](void *ctx, std::span<uint8_t> out) noexcept -> size_t {
                const auto &state = *static_cast<const Source *>(ctx);
                if (!state.ready) {
                    return 0U;
                }
                TEST_ASSERT_TRUE(out.size() >= state.payload.size());
                std::copy(state.payload.begin(), state.payload.end(), out.begin());
                return state.payload.size();
            },
            .cancelNtripMounts = [](void *ctx) noexcept { ++static_cast<Source *>(ctx)->cancels; },
        }};
    core::CommandRouter router{};
    const std::array tables{phone.table()};
    TEST_ASSERT_TRUE(fw::isOk(router.init(tables)));
    core::LinkManager manager{};
    manager.init(core::Policy::kConcurrent, {});
    core::DeviceInfo info{};
    core::AlarmSource alarmSource{};
    core::services::AlarmService alarm(alarmSource, manager, info);
    static ReplyTransport transport{};
    std::array<uint8_t, proto::kMaxFrame> scratch{};
    core::navGsvReply() = {scratch,
                           [](core::SessionHandle handle, core::ReplyCredit &credit) noexcept {
                               const auto status = transport.reserveReply(handle, credit);
                               credit.capacity = proto::kMaxFrame;
                               return status;
                           }};
    core::LinkService link(transport, manager, router, alarm);
    constexpr core::SessionHandle kHandle = 1U;
    link.onOpen(kHandle, {{1U, 2U, 3U, 4U, 5U, 6U}}, 0U);
    const auto send = [&](uint16_t id, uint32_t now) {
        std::array<uint8_t, proto::kShortFrame> wire{};
        size_t len = 0U;
        TEST_ASSERT_TRUE(fw::isOk(proto::buildFrame(wire, id, kNav, kQuery, {}, len)));
        TEST_ASSERT_EQUAL_UINT(len, link.onData(kHandle, std::span{wire}.first(len), now));
    };

    send(kMountpoints, 1U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);
    checkReply(std::span{transport.frame}.first(transport.len), kMountpoints, kQueryRes,
               source.payload);
    source.deferred = true;
    send(kMountpoints, 2U);
    send(kMountpoints, 3U);
    link.pollDeferred(4U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    source.ready = true;
    link.pollDeferred(5U);
    TEST_ASSERT_EQUAL_UINT(3U, transport.commits);
    checkReply(std::span{transport.frame}.first(transport.len), kMountpoints, kQueryRes,
               source.payload);

    send(kReserved13, 6U);
    TEST_ASSERT_EQUAL_UINT(4U, transport.commits);
    checkReply(std::span{transport.frame}.first(transport.len), kReserved13, kQueryRes,
               std::array<uint8_t, kReserved13Len>{});
    send(kMountpoints, 7U);
    link.onClose(kHandle);
    TEST_ASSERT_EQUAL_UINT(1U, source.cancels);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    core::navGsvReply() = {};
}

/** @brief 未装配 nav.reserve 且应答超过短缓冲容量时，0x11 回 4 B 空表并结束延迟应答。 */
void testMountpointsFallbackWithoutNavReserve()
{
    struct Source {
        bool deferred = true;
        bool ready = false;
    } source;
    core::services::PhoneCompatService phone{
        .ops = {
            .ctx = &source,
            .readNtripMounts = [](void *ctx, std::span<uint8_t> out) noexcept -> size_t {
                const auto &state = *static_cast<const Source *>(ctx);
                if (state.deferred) {
                    return 0U;
                }
                TEST_ASSERT_TRUE(out.size() < 516U);
                return 516U; // 模拟超出短帧容量。
            },
            .pollNtripMounts = [](void *ctx, std::span<uint8_t> out) noexcept -> size_t {
                const auto &state = *static_cast<const Source *>(ctx);
                if (!state.ready) {
                    return 0U;
                }
                TEST_ASSERT_TRUE(out.size() < 516U);
                return 516U; // 容量不足时由服务回退 4 B 空表，不得挂起。
            },
        }};
    core::CommandRouter router{};
    const std::array tables{phone.table()};
    TEST_ASSERT_TRUE(fw::isOk(router.init(tables)));
    core::LinkManager manager{};
    manager.init(core::Policy::kConcurrent, {});
    core::DeviceInfo info{};
    core::AlarmSource alarmSource{};
    core::services::AlarmService alarm(alarmSource, manager, info);
    ReplyTransport transport{};
    core::navGsvReply() = {};
    core::LinkService link(transport, manager, router, alarm);
    constexpr core::SessionHandle kHandle = 1U;
    link.onOpen(kHandle, {{1U, 2U, 3U, 4U, 5U, 6U}}, 0U);
    const auto send = [&](uint16_t id, uint32_t now) {
        std::array<uint8_t, proto::kShortFrame> wire{};
        size_t len = 0U;
        TEST_ASSERT_TRUE(fw::isOk(proto::buildFrame(wire, id, kNav, kQuery, {}, len)));
        TEST_ASSERT_EQUAL_UINT(len, link.onData(kHandle, std::span{wire}.first(len), now));
    };
    constexpr std::array<uint8_t, 4U> kEmptyTable{1U, 0U, 0U, 0U};

    // 延迟路径：就绪后超容回 4 B 空表并清除延迟条目。
    send(kMountpoints, 1U);
    link.pollDeferred(2U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.commits);
    source.ready = true;
    link.pollDeferred(3U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kMountpoints, kQueryRes,
               kEmptyTable);
    link.pollDeferred(4U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);

    // 同步路径：直接超容也回 4 B 空表。
    source.deferred = false;
    send(kMountpoints, 5U);
    TEST_ASSERT_EQUAL_UINT(2U, transport.commits);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kMountpoints, kQueryRes,
               kEmptyTable);
}

/** @brief 验证通用延迟应答（0x33 PPP 与 0x06 卫星配置）正常回包及断开释放 credit。 */
void testDeferredRepliesAndDisconnectCancel()
{
    Store store{};
    core::services::DeviceService device{};
    core::services::PhoneCompatService phone{.ops = makeOps(store)};
    device.setSatTrackSurveyHook(&core::services::PhoneCompatService::handleSurveySatTrack, &phone);
    const std::array tables{device.table(), phone.table()};
    core::CommandRouter router{};
    TEST_ASSERT_TRUE(fw::isOk(router.init(tables)));
    core::LinkManager manager{};
    manager.init(core::Policy::kConcurrent, {});
    core::AlarmSource source{};
    core::services::AlarmService alarm(source, manager, device.info());
    ReplyTransport transport{};
    core::LinkService link(transport, manager, router, alarm);
    constexpr core::SessionHandle kHandle = 1U;
    constexpr core::BtAddr kAddr{{1, 2, 3, 4, 5, 6}};
    link.onOpen(kHandle, kAddr, 0U);

    std::array<uint8_t, proto::kMaxFrame> wire{};
    const auto send = [&](uint16_t msgId, std::span<const uint8_t> payload, uint32_t now) {
        size_t len = 0U;
        TEST_ASSERT_TRUE(fw::isOk(proto::buildFrame(wire, msgId, kSurvey, kSet, payload, len)));
        TEST_ASSERT_EQUAL_UINT(len, link.onData(kHandle, std::span{wire}.first(len), now));
    };

    // 1. Survey 0x33 PPP 延迟应答：OK / FAIL / 断开取消 credit
    send(kPppOrTb, std::array<uint8_t, 1U>{1U}, 1U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.reservedCount);
    link.pollDeferred(2U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.len);
    TEST_ASSERT_EQUAL_UINT(1U, store.pppRequests);
    store.pppDone = true;
    link.pollDeferred(3U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kPppOrTb, kSetRes, kOk);

    send(kPppOrTb, std::array<uint8_t, 1U>{0U}, 4U);
    store.pppDone = false;
    link.tick(5U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kPppOrTb, kSetRes, kFail);

    // 2. Survey 0x06 截止角/星座延迟应答：OK 与断开取消 credit
    std::array<uint8_t, core::kSatTrackLen> satPayload{};
    satPayload[1U] = 12U;
    satPayload[4U] = 1U;
    satPayload[6U] = 1U;
    send(kSatTrack, satPayload, 6U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.reservedCount);
    TEST_ASSERT_EQUAL_UINT(1U, store.satRequests);
    store.satDone = true;
    link.pollDeferred(7U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kSatTrack, kSetRes, kOk);

    // 3. 0x24 天线高与 0x08 Nav SN/PN 经 settings::Service 异步延迟应答
    send(kHeight, kOneAndHalf, 7U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.reservedCount);
    TEST_ASSERT_EQUAL_UINT(1U, store.heightRequests);
    store.heightDone = true;
    link.pollDeferred(7U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kHeight, kSetRes, kOk);

    core::PhoneSnPn snPn{};
    std::memcpy(snPn.data(), "SN123456", 8U);
    std::memcpy(snPn.data() + core::kPhoneSnBytes, "1000190000002000", 16U);
    {
        size_t len = 0U;
        TEST_ASSERT_TRUE(fw::isOk(proto::buildFrame(wire, kSnPn, kNav, kSet, snPn, len)));
        TEST_ASSERT_EQUAL_UINT(len, link.onData(kHandle, std::span{wire}.first(len), 7U));
    }
    TEST_ASSERT_EQUAL_UINT(1U, transport.reservedCount);
    TEST_ASSERT_EQUAL_UINT(1U, store.snPnRequests);
    store.snPnDone = true;
    link.pollDeferred(7U);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    checkReply(std::span{transport.frame}.first(transport.len), kSnPn, kSetRes, kOk);

    // 4. 断开会话时释放所有挂起 credit、调用 cancel 钩子并清理服务等待标志，重连后可继续发起新请求
    send(kPppOrTb, std::array<uint8_t, 1U>{1U}, 8U);
    send(kSatTrack, satPayload, 9U);
    TEST_ASSERT_EQUAL_UINT(2U, transport.reservedCount);
    const unsigned cancelsBefore = transport.cancelCount;
    link.onClose(kHandle);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    TEST_ASSERT_EQUAL_UINT(cancelsBefore + 2U, transport.cancelCount);
    TEST_ASSERT_EQUAL_UINT(1U, store.pppCancels);
    TEST_ASSERT_EQUAL_UINT(1U, store.satCancels);
    TEST_ASSERT_FALSE(phone.pppWaiting);
    TEST_ASSERT_FALSE(phone.satWaiting);

    // 重连后仍可正常发起延迟应答
    link.onOpen(kHandle, kAddr, 10U);
    send(kSatTrack, satPayload, 11U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.reservedCount);
    store.satDone = false;
    link.pollDeferred(12U);
    checkReply(std::span{transport.frame}.first(transport.len), kSatTrack, kSetRes, kFail);
}

} // namespace

extern "C" void setUp() {}
extern "C" void tearDown() {}

/** @brief 覆盖 0x28 Wi-Fi 网页配置：查询状态+IP、开启登记延迟重启、关闭/非法/不支持/重复。 */
void testWifiControl()
{
    RouterFixture f{};
    constexpr std::array<uint8_t, 8U> kOffWithIp{0U, 192U, 168U, 10U, 12U, 0U, 0U, 0U};
    for (const uint8_t sender : {kNav, kSurvey}) {
        f.expectReply(sender, kWifiCtl, kQuery, {}, kQueryRes, kOffWithIp);
    }
    // 关闭：已在蓝牙模式，直接 OK，不登记重启。
    f.expectReply(kNav, kWifiCtl, kSet, std::array<uint8_t, 5U>{0U, 0U, 0U, 0U, 0U}, kSetRes, kOk);
    f.expectReply(kNav, kWifiCtl, kSet, {}, kSetRes, kFail);
    f.expectReply(kNav, kWifiCtl, kSet, std::array<uint8_t, 1U>{2U}, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f.store.wifiCalls);
    // 开启：负载 [1..4] wifiDomain 忽略。
    f.expectReply(kNav, kWifiCtl, kSet, std::array<uint8_t, 5U>{1U, 192U, 168U, 4U, 1U}, kSetRes,
                  kOk, 700U);
    TEST_ASSERT_EQUAL_UINT(1U, f.store.wifiCalls);
    TEST_ASSERT_EQUAL_UINT32(700U, f.store.lastWifiNow);
    // 已有待执行的复位/切换时链路模块拒绝。
    f.store.wifiAccept = false;
    f.expectReply(kSurvey, kWifiCtl, kSet, std::array<uint8_t, 1U>{1U}, kSetRes, kFail);
    // 无 Wi-Fi 的构建：查询 IP 全 0，开启失败且不调用登记。
    f.store.wifiSupported = false;
    f.store.wifiAccept = true;
    f.expectReply(kNav, kWifiCtl, kQuery, {}, kQueryRes, std::array<uint8_t, 8U>{});
    f.expectReply(kNav, kWifiCtl, kSet, std::array<uint8_t, 1U>{1U}, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(2U, f.store.wifiCalls);
    TEST_ASSERT_TRUE(f.router.handle(core::Role::kAlarm, {.msgId = kWifiCtl}, 0U, f.reply) ==
                     core::DispatchResult::kDenied);
}

/** @brief 覆盖 SPK1/SPK3 0x45：版本协商（空/[00]/[01] 回 64 B v1，[02]/[03] 回 96 B v2）；SET 一律 02 02；ALARM 拒绝；无数据源回 02 02。 */
void testSpeakerStatusQuery()
{
    RouterFixture f{};
    std::array<uint8_t, 64U> expectedV1{};
    expectedV1[0] = 1U;
    expectedV1[1] = 3U;
    expectedV1[63] = 0xA5U;
    std::array<uint8_t, 96U> expectedV2{};
    expectedV2[0] = 2U;
    expectedV2[1] = 3U;
    expectedV2[59] = 1U;
    expectedV2[64] = 'P';
    expectedV2[80] = 'V';
    expectedV2[95] = 0x5AU;
    for (const uint8_t sender : {kNav, kSurvey}) {
        f.expectReply(sender, 0x45U, kQuery, {}, kQueryRes, expectedV1);
    }
    // [00]/[01] 仍回 64 B v1。
    f.expectReply(kNav, 0x45U, kQuery, std::array<uint8_t, 1U>{0U}, kQueryRes, expectedV1);
    f.expectReply(kNav, 0x45U, kQuery, std::array<uint8_t, 1U>{1U}, kQueryRes, expectedV1);
    // [02]/[03] 回 96 B v2。
    f.expectReply(kNav, 0x45U, kQuery, std::array<uint8_t, 1U>{2U}, kQueryRes, expectedV2);
    f.expectReply(kSurvey, 0x45U, kQuery, std::array<uint8_t, 1U>{3U}, kQueryRes, expectedV2);
    TEST_ASSERT_EQUAL_UINT(6U, f.store.speakerReads);
    // 只查询：SET 不读取、不修改任何状态，回 02 02。
    f.expectReply(kNav, 0x45U, kSet, std::array<uint8_t, 2U>{1U, 80U}, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(6U, f.store.speakerReads);
    TEST_ASSERT_TRUE(f.router.handle(core::Role::kAlarm, {.msgId = 0x45U}, 0U, f.reply) ==
                     core::DispatchResult::kDenied);
    f.phone.ops.readSpeakerStatus = nullptr;
    f.phone.ops.readSpeakerStatusV2 = nullptr;
    f.expectReply(kNav, 0x45U, kQuery, {}, kQueryRes, kFail);
    f.expectReply(kNav, 0x45U, kQuery, std::array<uint8_t, 1U>{2U}, kQueryRes, kFail);
}

/** @brief 覆盖 RU1-02/03：F9P 手机 0x06 强制开启 GPS 与按固件掩码 SBAS（HPG 1.12 拒绝/遮蔽、1.13+ 允许）。 */
void testF9pSatMaskCapsAndSbasGate()
{
    RouterFixture f{};
    const uint8_t f9p112Caps =
        core::kSatCapGpsRequired | core::kSatCapBds | core::kSatCapGlo | core::kSatCapGal;
    const uint8_t f9p132Caps = static_cast<uint8_t>(f9p112Caps | core::kSatCapSbas);
    f.store.sat = {.cutoffDeg = 15U, .gps = 0U, .glo = 0U, .bds = 1U, .gal = 1U, .sbas = 1U};

    // HPG 1.12：query 强制报 gps=1、遮蔽不支持的 sbas=0；保留原存储不被改写
    f.store.satCapsMask = f9p112Caps;
    std::array<uint8_t, 12U> expected112{};
    expected112[1U] = 15U;
    expected112[4U] = 1U;
    expected112[5U] = 0U;
    expected112[6U] = 1U;
    expected112[7U] = 1U;
    expected112[8U] = 0U;
    f.expectReply(kSurvey, kSatTrack, kQuery, {}, kQueryRes, expected112);

    // HPG 1.12：set gps=0 或 sbas=1 均被拒（02 02）且不下发到底层
    auto gpsOff = expected112;
    gpsOff[4U] = 0U;
    f.expectReply(kSurvey, kSatTrack, kSet, gpsOff, kSetRes, kFail);
    auto sbasOn = expected112;
    sbasOn[8U] = 1U;
    f.expectReply(kSurvey, kSatTrack, kSet, sbasOn, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f.store.satRequests);

    // HPG 1.12：set gps=1, sbas=0 允许发起延迟写
    auto valid112 = expected112;
    valid112[1U] = 20U;
    TEST_ASSERT_EQUAL(
        static_cast<int>(core::DispatchResult::kDeferred),
        static_cast<int>(f.router.handle(
            core::Role::kPhone,
            {.msgId = kSatTrack, .sender = kSurvey, .type = kSet, .payload = valid112}, 10U,
            f.reply)));
    TEST_ASSERT_EQUAL_UINT(1U, f.store.satRequests);
    TEST_ASSERT_EQUAL_UINT8(20U, f.store.sat.cutoffDeg);
    TEST_ASSERT_EQUAL_UINT8(1U, f.store.sat.gps);

    // HPG 1.32：含 kSatCapSbas，query 保留 sbas=1，set 仍拒 gps=0 但接受 sbas=1
    RouterFixture f132{};
    f132.store.satCapsMask = f9p132Caps;
    f132.store.sat = {.cutoffDeg = 15U, .gps = 1U, .glo = 1U, .bds = 1U, .gal = 1U, .sbas = 1U};
    std::array<uint8_t, 12U> expected132{};
    expected132[1U] = 15U;
    expected132[4U] = 1U;
    expected132[5U] = 1U;
    expected132[6U] = 1U;
    expected132[7U] = 1U;
    expected132[8U] = 1U;
    f132.expectReply(kSurvey, kSatTrack, kQuery, {}, kQueryRes, expected132);
    auto gpsOff132 = expected132;
    gpsOff132[4U] = 0U;
    f132.expectReply(kSurvey, kSatTrack, kSet, gpsOff132, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(0U, f132.store.satRequests);
    TEST_ASSERT_EQUAL(
        static_cast<int>(core::DispatchResult::kDeferred),
        static_cast<int>(f132.router.handle(
            core::Role::kPhone,
            {.msgId = kSatTrack, .sender = kSurvey, .type = kSet, .payload = expected132}, 20U,
            f132.reply)));
    TEST_ASSERT_EQUAL_UINT(1U, f132.store.satRequests);
    TEST_ASSERT_EQUAL_UINT8(1U, f132.store.sat.sbas);
}

/** @brief 覆盖 N8：Nav 0x09 首次检测在 2400 ms 内采样完成即带值应答、超时回快照，Survey 不触发探测。 */
void testGsmProbeWaitWindow()
{
    struct Probe {
        bool sampled = false;
        unsigned probeCalls = 0U;
        unsigned waitCalls = 0U;
        unsigned snapshotCalls = 0U;
        core::PhoneGsmInfo snapshot{};
        core::PhoneGsmInfo ready{};
    } probe;
    probe.ready[1U] = 23U;
    probe.ready[2U] = 1U;
    probe.ready[core::kPhoneGsmPassOffset] = 's'; // 应答必须清零密码段。
    probe.snapshot[core::kPhoneGsmPassOffset] = 'p';

    core::services::PhoneCompatService phone{
        .ops = {
            .ctx = &probe,
            .readGsm = [](const void *ctx,
                          core::GsmReadMode mode) noexcept -> std::optional<core::PhoneGsmInfo> {
                auto &state = *const_cast<Probe *>(static_cast<const Probe *>(ctx));
                if (mode == core::GsmReadMode::kProbe) {
                    ++state.probeCalls;
                    return state.sampled ? std::optional{state.ready} : std::nullopt;
                }
                if (mode == core::GsmReadMode::kWait) {
                    ++state.waitCalls;
                    return state.sampled ? std::optional{state.ready} : std::nullopt;
                }
                ++state.snapshotCalls;
                return state.sampled ? state.ready : state.snapshot;
            },
        }};
    core::CommandRouter router{};
    const std::array tables{phone.table()};
    TEST_ASSERT_TRUE(fw::isOk(router.init(tables)));
    core::LinkManager manager{};
    manager.init(core::Policy::kConcurrent, {});
    core::DeviceInfo info{};
    core::AlarmSource alarmSource{};
    core::services::AlarmService alarm(alarmSource, manager, info);
    ReplyTransport transport{};
    core::LinkService link(transport, manager, router, alarm);
    constexpr core::SessionHandle kHandle = 1U;
    link.onOpen(kHandle, {{1U, 2U, 3U, 4U, 5U, 6U}}, 0U);

    const auto sendQuery = [&](uint8_t sender, uint32_t now) {
        std::array<uint8_t, proto::kShortFrame> wire{};
        size_t len = 0U;
        TEST_ASSERT_TRUE(fw::isOk(proto::buildFrame(wire, kGsmInfo, sender, kQuery, {}, len)));
        TEST_ASSERT_EQUAL_UINT(len, link.onData(kHandle, std::span{wire}.first(len), now));
    };

    core::PhoneGsmInfo wantReady = probe.ready;
    wantReady[core::kPhoneGsmPassOffset] = 0U;
    core::PhoneGsmInfo wantSnapshot = probe.snapshot;
    wantSnapshot[core::kPhoneGsmPassOffset] = 0U;

    // 1. Survey 0x09 直接走快照，不进入 kProbe 或延迟等待。
    sendQuery(kSurvey, 100U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);
    TEST_ASSERT_EQUAL_UINT(0U, probe.probeCalls);
    TEST_ASSERT_EQUAL_UINT(1U, probe.snapshotCalls);
    checkReply(std::span{transport.frame}.first(transport.len), kGsmInfo, kQueryRes, wantSnapshot);

    // 2. Nav 0x09 首次未采样：释放等待期 credit；2399 ms 前采样完成即带值应答。
    sendQuery(kNav, 1000U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);
    TEST_ASSERT_EQUAL_UINT(0U, transport.reservedCount);
    TEST_ASSERT_EQUAL_UINT(1U, probe.probeCalls);
    TEST_ASSERT_TRUE(phone.gsmProbeWaiting);
    link.pollDeferred(3399U);
    TEST_ASSERT_EQUAL_UINT(1U, transport.commits);
    TEST_ASSERT_EQUAL_UINT(1U, probe.waitCalls);
    probe.sampled = true;
    link.pollDeferred(3399U);
    TEST_ASSERT_EQUAL_UINT(2U, transport.commits);
    TEST_ASSERT_FALSE(phone.gsmProbeWaiting);
    checkReply(std::span{transport.frame}.first(transport.len), kGsmInfo, kQueryRes, wantReady);

    // 3. 跨时钟回绕且超时未采样：2399 ms 仍等待，满 2400 ms 回快照并清除等待标志。
    probe.sampled = false;
    const uint32_t wrapStart = UINT32_MAX - 100U;
    sendQuery(kNav, wrapStart);
    TEST_ASSERT_TRUE(phone.gsmProbeWaiting);
    // 等待期间收到重发查询立即回快照，不影响首次等待条目。
    sendQuery(kNav, wrapStart + 1000U);
    TEST_ASSERT_EQUAL_UINT(3U, transport.commits);
    checkReply(std::span{transport.frame}.first(transport.len), kGsmInfo, kQueryRes, wantSnapshot);
    link.pollDeferred(wrapStart + 2399U);
    TEST_ASSERT_EQUAL_UINT(3U, transport.commits);
    link.pollDeferred(wrapStart + 2400U);
    TEST_ASSERT_EQUAL_UINT(4U, transport.commits);
    TEST_ASSERT_FALSE(phone.gsmProbeWaiting);
    checkReply(std::span{transport.frame}.first(transport.len), kGsmInfo, kQueryRes, wantSnapshot);
}

/** @brief 验证 Nav 0x33 v0–v3 查询截断、ext_ver 回填与 SET 长度版本校验。 */
void testThingsboardVersions()
{
    struct TbState {
        core::PhoneThingsboardReply reply{};
        size_t lastSetLen = 0U;
        unsigned setCalls = 0U;
    } tb{};
    for (size_t i = 0U; i < tb.reply.size(); ++i) {
        tb.reply[i] = static_cast<uint8_t>(i + 1U); // 逐字节非零，验证截断与版本改写。
    }
    RouterFixture f{};
    f.phone.ops.ctx = &tb;
    f.phone.ops.readThingsboard = [](const void *ctx) noexcept {
        return static_cast<const TbState *>(ctx)->reply;
    };
    f.phone.ops.setThingsboard = [](void *ctx, std::span<const uint8_t> raw) noexcept {
        auto &state = *static_cast<TbState *>(ctx);
        ++state.setCalls;
        state.lastSetLen = raw.size();
        return true;
    };
    f.phone.ops.thingsboardResult = [](const void *) noexcept -> std::optional<bool> {
        return std::nullopt;
    };

    // 查询：空/0 → 86 B，1 → 89 B，2 → 91 B，3/更高 → 94 B，ext_ver 填实际版本。
    f.expectReply(kNav, kPppOrTb, kQuery, {}, kQueryRes,
                  std::span{tb.reply}.first(core::kPhoneThingsboardBytes));
    f.expectReply(kNav, kPppOrTb, kQuery, std::array<uint8_t, 1U>{0U}, kQueryRes,
                  std::span{tb.reply}.first(core::kPhoneThingsboardBytes));
    struct QueryCase {
        uint8_t reqVer;
        uint8_t wantVer;
        size_t wantLen;
    };
    for (const auto item : std::array<QueryCase, 4U>{{{1U, 1U, core::kPhoneThingsboardV1Bytes},
                                                      {2U, 2U, core::kPhoneThingsboardV2Bytes},
                                                      {3U, 3U, core::kPhoneThingsboardV3Bytes},
                                                      {9U, 3U, core::kPhoneThingsboardV3Bytes}}}) {
        auto expected = tb.reply;
        expected[core::kPhoneThingsboardBytes] = item.wantVer;
        f.expectReply(kNav, kPppOrTb, kQuery, std::array<uint8_t, 1U>{item.reqVer}, kQueryRes,
                      std::span{expected}.first(item.wantLen));
    }

    // SET：仅接受长度与 ext_ver 匹配的 86/88/89/91/94 B，且 v1/v2 裁成 88 B、v3 保留 94 B。
    const auto expectAccepted = [&](std::span<const uint8_t> payload, size_t wantLen) {
        const proto::FrameView frame{
            .msgId = kPppOrTb, .sender = kNav, .type = kSet, .payload = payload};
        TEST_ASSERT_TRUE(f.router.handle(core::Role::kPhone, frame, 0U, f.reply) ==
                         core::DispatchResult::kDeferred);
        TEST_ASSERT_EQUAL_UINT(wantLen, tb.lastSetLen);
        f.phone.thingsboardWaiting = false;
    };
    auto buf = tb.reply;
    expectAccepted(std::span{buf}.first(core::kPhoneThingsboardBytes),
                   core::kPhoneThingsboardBytes);
    buf[core::kPhoneThingsboardBytes] = 1U;
    expectAccepted(std::span{buf}.first(core::kPhoneThingsboardSetBytes),
                   core::kPhoneThingsboardSetBytes);
    expectAccepted(std::span{buf}.first(core::kPhoneThingsboardV1Bytes),
                   core::kPhoneThingsboardSetBytes);
    buf[core::kPhoneThingsboardBytes] = 2U;
    expectAccepted(std::span{buf}.first(core::kPhoneThingsboardV2Bytes),
                   core::kPhoneThingsboardSetBytes);
    buf[core::kPhoneThingsboardBytes] = 3U;
    expectAccepted(std::span{buf}.first(core::kPhoneThingsboardV3Bytes),
                   core::kPhoneThingsboardV3Bytes);
    TEST_ASSERT_EQUAL_UINT(5U, tb.setCalls);

    // 长度与版本不匹配或未知长度均拒绝，不触发回调并上报错误码 6。
    uint8_t lastTbErr = 0U;
    f.phone.ops.recordThingsboardError = [](void *ctx, uint8_t code) noexcept {
        // 用独立静态指针或扩展上下文记录；此处直接在 TbState 中追加字段不便修改原结构，改在下方单独测。
        static_cast<void>(ctx);
        static_cast<void>(code);
    };
    buf[core::kPhoneThingsboardBytes] = 2U;
    f.expectReply(kNav, kPppOrTb, kSet, std::span{buf}.first(core::kPhoneThingsboardV3Bytes),
                  kSetRes, kFail);
    buf[core::kPhoneThingsboardBytes] = 3U;
    f.expectReply(kNav, kPppOrTb, kSet, std::span{buf}.first(core::kPhoneThingsboardV2Bytes),
                  kSetRes, kFail);
    f.expectReply(kNav, kPppOrTb, kSet, std::span{buf}.first(core::kPhoneThingsboardV1Bytes),
                  kSetRes, kFail);
    f.expectReply(kNav, kPppOrTb, kSet, std::span{buf}.first(93U), kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT(5U, tb.setCalls);
    static_cast<void>(lastTbErr);
}

/** @brief 验证 Nav 0x32 v0/v1 查询、精简/完整 SET、延迟动作以及 0x32/0x33 帧级错误回调。 */
/** @brief 0x12 v1：查询按版本回 112/124 B，SET 按长度与 ext_ver 分发，错误码 6/10 上报。 */
void testNtripV1Dispatch()
{
    // 0x12 失败应答沿用旧约定 01 00。
    constexpr std::array<uint8_t, 2U> kNtripFail{1U, 0U};
    struct State {
        core::PhoneNtripConfig legacy{};
        core::PhoneNtripReply reply{};
        size_t lastV1Len = 0U;
        unsigned v1Calls = 0U;
        unsigned legacyCalls = 0U;
        uint8_t lastErr = 0U;
        std::optional<bool> done{};
    } st{};
    for (size_t i = 0U; i < st.reply.size(); ++i) {
        st.reply[i] = static_cast<uint8_t>(i + 3U); // i < 124，结果不超过 255。
    }
    st.reply[core::kPhoneNtripBytes] = core::kPhoneNtripExtVersion;
    std::copy_n(st.reply.begin(), st.legacy.size(), st.legacy.begin());

    RouterFixture f{};
    f.phone.ops.ctx = &st;
    f.phone.ops.readNtrip = [](const void *ctx) noexcept {
        return static_cast<const State *>(ctx)->legacy;
    };
    f.phone.ops.readNtripV1 = [](const void *ctx) noexcept {
        return static_cast<const State *>(ctx)->reply;
    };
    f.phone.ops.setNtrip = [](void *ctx, const core::PhoneNtripConfig &, uint32_t) noexcept {
        ++static_cast<State *>(ctx)->legacyCalls;
        return true;
    };
    f.phone.ops.setNtripV1 = [](void *ctx, std::span<const uint8_t> raw, uint32_t) noexcept {
        auto &s = *static_cast<State *>(ctx);
        ++s.v1Calls;
        s.lastV1Len = raw.size();
        return true;
    };
    f.phone.ops.recordNtripError = [](void *ctx, uint8_t code) noexcept {
        static_cast<State *>(ctx)->lastErr = code;
    };

    f.expectReply(kNav, kNtrip, kQuery, {}, kQueryRes, st.legacy);
    f.expectReply(kNav, kNtrip, kQuery, std::array<uint8_t, 1U>{0U}, kQueryRes, st.legacy);
    f.expectReply(kNav, kNtrip, kQuery, std::array<uint8_t, 1U>{1U}, kQueryRes, st.reply);
    f.expectReply(kNav, kNtrip, kQuery, std::array<uint8_t, 1U>{7U}, kQueryRes, st.reply);

    f.expectReply(kSurvey, kNtrip, kQuery, std::array<uint8_t, 1U>{1U}, kQueryRes, st.legacy);
    f.expectReply(kSurvey, kNtrip, kSet, st.reply, kSetRes, kNtripFail);
    TEST_ASSERT_EQUAL_UINT(0U, st.v1Calls);
    TEST_ASSERT_EQUAL_UINT(0U, st.legacyCalls);
    TEST_ASSERT_EQUAL_UINT8(0U, st.lastErr);

    auto buf = st.reply;
    f.expectReply(kNav, kNtrip, kSet, buf, kSetRes, kOk);
    TEST_ASSERT_EQUAL_UINT(1U, st.v1Calls);
    TEST_ASSERT_EQUAL_UINT(core::kPhoneNtripV1Bytes, st.lastV1Len);
    f.expectReply(kNav, kNtrip, kSet, std::span{buf}.first(core::kPhoneNtripBytes), kSetRes, kOk);
    f.expectReply(kNav, kNtrip, kSet, std::span{buf}.first(109U), kSetRes, kOk);
    TEST_ASSERT_EQUAL_UINT(2U, st.legacyCalls);

    // ext_ver 不符或长度介于 113..123：拒绝并记录错误码 6。
    buf[core::kPhoneNtripBytes] = 2U;
    f.expectReply(kNav, kNtrip, kSet, buf, kSetRes, kNtripFail);
    TEST_ASSERT_EQUAL_UINT8(6U, st.lastErr);
    st.lastErr = 0U;
    f.expectReply(kNav, kNtrip, kSet, std::span{st.reply}.first(118U), kSetRes, kNtripFail);
    TEST_ASSERT_EQUAL_UINT8(6U, st.lastErr);
    TEST_ASSERT_EQUAL_UINT(1U, st.v1Calls);

    // 异步保存进行中：再次 SET 返回失败并记录错误码 10。
    f.phone.ops.ntripResult = [](const void *ctx) noexcept {
        return static_cast<const State *>(ctx)->done;
    };
    f.phone.ops.cancelNtrip = [](void *) noexcept {};
    const proto::FrameView frame{
        .msgId = kNtrip, .sender = kNav, .type = kSet, .payload = st.reply};
    TEST_ASSERT_TRUE(f.router.handle(core::Role::kPhone, frame, 10U, f.reply) ==
                     core::DispatchResult::kDeferred);
    const auto hook = f.reply.deferred;
    TEST_ASSERT_TRUE(hook.releaseCreditWhileWaiting);
    f.expectReply(kNav, kNtrip, kSet, st.reply, kSetRes, kNtripFail);
    TEST_ASSERT_EQUAL_UINT8(10U, st.lastErr);
    hook.cancel(hook.ctx);
    TEST_ASSERT_FALSE(f.phone.ntripWaiting);
}

void testJsonServerV1AndErrorCallbacks()
{
    struct State {
        core::PhoneJsonServerReply reply{};
        size_t lastSetLen = 0U;
        unsigned setCalls = 0U;
        unsigned cancels = 0U;
        bool wantDeferred = false;
        std::optional<bool> asyncDone{};
        uint8_t lastJsonErr = 0U;
        uint8_t lastTbErr = 0U;
    } st{};
    for (size_t i = 0U; i < st.reply.size(); ++i) {
        st.reply[i] = static_cast<uint8_t>(i + 1U);
    }
    st.reply[core::kPhoneJsonServerBytes] = core::kPhoneJsonServerExtVersion;

    RouterFixture f{};
    f.phone.ops.ctx = &st;
    f.phone.ops.readJsonServerV1 = [](const void *ctx) noexcept {
        return static_cast<const State *>(ctx)->reply;
    };
    f.phone.ops.setJsonServerV1 = [](void *ctx, std::span<const uint8_t> raw, uint32_t,
                                     bool &deferred) noexcept {
        auto &s = *static_cast<State *>(ctx);
        ++s.setCalls;
        s.lastSetLen = raw.size();
        deferred = s.wantDeferred;
        return true;
    };
    f.phone.ops.jsonServerResult = [](const void *ctx) noexcept {
        return static_cast<const State *>(ctx)->asyncDone;
    };
    f.phone.ops.cancelJsonServer = [](void *ctx) noexcept { ++static_cast<State *>(ctx)->cancels; };
    f.phone.ops.recordJsonServerError = [](void *ctx, uint8_t code) noexcept {
        static_cast<State *>(ctx)->lastJsonErr = code;
    };
    f.phone.ops.recordThingsboardError = [](void *ctx, uint8_t code) noexcept {
        static_cast<State *>(ctx)->lastTbErr = code;
    };

    // 0x32 查询：空/0 → 42 B，1/9 → 52 B（ext_ver = 1）。
    f.expectReply(kNav, kJsonServer, kQuery, {}, kQueryRes,
                  std::span{st.reply}.first(core::kPhoneJsonServerBytes));
    f.expectReply(kNav, kJsonServer, kQuery, std::array<uint8_t, 1U>{0U}, kQueryRes,
                  std::span{st.reply}.first(core::kPhoneJsonServerBytes));
    auto wantV1 = st.reply;
    wantV1[core::kPhoneJsonServerBytes] = 1U;
    f.expectReply(kNav, kJsonServer, kQuery, std::array<uint8_t, 1U>{1U}, kQueryRes, wantV1);
    f.expectReply(kNav, kJsonServer, kQuery, std::array<uint8_t, 1U>{9U}, kQueryRes, wantV1);

    // 0x32 SET：38..42 B 旧版、46 B v1 精简、52 B v1 同步保存均受理。
    auto buf = wantV1;
    f.expectReply(kNav, kJsonServer, kSet, std::span{buf}.first(38U), kSetRes, kOk);
    TEST_ASSERT_EQUAL_UINT(38U, st.lastSetLen);
    f.expectReply(kNav, kJsonServer, kSet, std::span{buf}.first(core::kPhoneJsonServerBytes),
                  kSetRes, kOk);
    TEST_ASSERT_EQUAL_UINT(core::kPhoneJsonServerBytes, st.lastSetLen);
    f.expectReply(kNav, kJsonServer, kSet,
                  std::span{buf}.first(core::kPhoneJsonServerSetCompactBytes), kSetRes, kOk);
    TEST_ASSERT_EQUAL_UINT(core::kPhoneJsonServerSetCompactBytes, st.lastSetLen);
    f.expectReply(kNav, kJsonServer, kSet, buf, kSetRes, kOk);
    TEST_ASSERT_EQUAL_UINT(core::kPhoneJsonServerV1Bytes, st.lastSetLen);
    TEST_ASSERT_EQUAL_UINT(4U, st.setCalls);

    // 0x32 SET 延迟动作（action=1/2）与并发忙保护及取消。
    st.wantDeferred = true;
    const proto::FrameView deferredFrame{
        .msgId = kJsonServer, .sender = kNav, .type = kSet, .payload = buf};
    TEST_ASSERT_TRUE(f.router.handle(core::Role::kPhone, deferredFrame, 10U, f.reply) ==
                     core::DispatchResult::kDeferred);
    const auto deferredHook = f.reply.deferred;
    TEST_ASSERT_TRUE(f.phone.jsonServerWaiting);
    f.expectReply(kNav, kJsonServer, kSet, buf, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT8(10U, st.lastJsonErr);
    deferredHook.cancel(deferredHook.ctx);
    TEST_ASSERT_FALSE(f.phone.jsonServerWaiting);
    TEST_ASSERT_EQUAL_UINT(1U, st.cancels);

    // 0x32 SET 非法长度或 ext_ver 不匹配触发错误码 6。
    st.lastJsonErr = 0U;
    buf[core::kPhoneJsonServerBytes] = 2U;
    f.expectReply(kNav, kJsonServer, kSet, buf, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT8(6U, st.lastJsonErr);
    st.lastJsonErr = 0U;
    f.expectReply(kNav, kJsonServer, kSet, std::span{buf}.first(43U), kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT8(6U, st.lastJsonErr);

    // 0x33 SET 非法长度触发 recordThingsboardError(6)。
    std::array<uint8_t, 50U> badTb{};
    f.expectReply(kNav, kPppOrTb, kSet, badTb, kSetRes, kFail);
    TEST_ASSERT_EQUAL_UINT8(6U, st.lastTbErr);
}

/** @brief 执行手机兼容路由与延迟应答主机测试。 @retval Unity 结果。 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testSharedMessagesBothApps);
    RUN_TEST(testNavOnlyMessagesBothApps);
    RUN_TEST(testMountpointsWaitForResult);
    RUN_TEST(testMountpointsReuseLongReply);
    RUN_TEST(testMountpointsFallbackWithoutNavReserve);
    RUN_TEST(testDualAppMessagesAndPppGate);
    RUN_TEST(testDeferredRepliesAndDisconnectCancel);
    RUN_TEST(testWifiControl);
    RUN_TEST(testSpeakerStatusQuery);
    RUN_TEST(testF9pSatMaskCapsAndSbasGate);
    RUN_TEST(testGsmProbeWaitWindow);
    RUN_TEST(testThingsboardVersions);
    RUN_TEST(testJsonServerV1AndErrorCallbacks);
    RUN_TEST(testNtripV1Dispatch);
    return UNITY_END();
}
