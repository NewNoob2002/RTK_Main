// NMEA 2000 纯组件主机测试：唯一号派生、能力门控、8 类 PGN 编解码校验与协议栈回环。
// 主机单线程测试，无硬件依赖。
#include "unity.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <time.h>

#include "N2kMessages.h"
#include "n2k/Encode.hpp"
#include "n2k/Identity.hpp"
#include "n2k/Stack.hpp"
#include "n2k/Types.hpp"

namespace {

constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;

/**
 * @brief 构造完整的测试定位快照
 * @retval 携带有效位置、时间、航向航速、DOP 与差分信息的 Fix
 * @note 主机测试夹具。
 */
gnss::Fix makeSampleFix() noexcept
{
    gnss::Fix fix{};
    fix.valid = true;
    fix.quality = gnss::FixQuality::kRtkFixed;
    fix.utc = {.year = 2026U, .month = 12U, .day = 25U, .hour = 12U, .minute = 34U, .ms = 56789U};
    fix.latE9 = 31234567890LL;  // 31.234567890 deg
    fix.lonE9 = 121456789012LL; // 121.456789012 deg
    fix.altMm = 12345;          // 12.345 m
    fix.geoidMm = 11200;        // 11.200 m
    fix.satsUsed = 18U;
    fix.hdopX100 = 85U;  // 0.85
    fix.pdopX100 = 145U; // 1.45
    fix.vdopX100 = 115U; // 1.15
    fix.diffAgeDs = 12U; // 1.2 s
    fix.diffStation = 1024U;
    fix.speedMmps = 2500U;   // 2.5 m/s
    fix.courseCdeg = 12345U; // 123.45 deg
    return fix;
}

/**
 * @brief 构造包含已用与未用卫星的卫星表夹具
 * @retval 含 22 颗卫星（10 颗已用 + 12 颗未用）的 SatTable，用于检验 18 颗上限与优先保留已用
 * @note 主机测试夹具。
 */
gnss::SatTable makeSampleSats() noexcept
{
    gnss::SatTable table{};
    table.count = 22U;
    for (uint8_t i = 0U; i < 22U; ++i) {
        auto &sat = table.sats[i];
        sat.system = gnss::Constellation::kGps;
        // i < 22，加 1 后必在 uint8_t 范围内。
        sat.prn = static_cast<uint8_t>(i + 1U);
        // i < 22，俯仰角 20..62 度，转 int8_t 安全。
        sat.elevDeg = static_cast<int8_t>(20 + (i * 2));
        // i < 22，方位角 0..315 度，转 uint16_t 安全。
        sat.azimDeg = static_cast<uint16_t>(i * 15U);
        // SNR 30..51，转 uint8_t 安全。
        sat.snrDbhz = static_cast<uint8_t>(30U + i);
        sat.used = (i >= 12U); // 后 10 颗标记为参与解算，检验优先装入。
    }
    return table;
}

/** 主机环回 CAN 总线桩：发送帧自动记录并可选择性回环至接收队列。 */
struct FakeCanBus {
    static constexpr size_t kCap = 128U;
    std::array<n2k::CanFrame, kCap> txLog{};
    size_t txCount = 0U;
    std::array<n2k::CanFrame, kCap> rxQueue{};
    size_t rxHead = 0U;
    size_t rxTail = 0U;
    bool openOk = true;
    bool loopback = false;
    bool opened = false;

    /** @brief 打开回调。 @param ctx: FakeCanBus 指针。 @retval openOk。 */
    static bool onOpen(void *ctx) noexcept
    {
        auto *bus = static_cast<FakeCanBus *>(ctx);
        bus->opened = bus->openOk;
        return bus->openOk;
    }

    /** @brief 发送回调，记录全部发出的 CAN 帧并在回环模式下回灌接收队列。 */
    static bool onSend(void *ctx, uint32_t id, uint8_t len, const uint8_t *buf) noexcept
    {
        auto *bus = static_cast<FakeCanBus *>(ctx);
        if (bus->txCount >= kCap || len > 8U) {
            return false;
        }
        n2k::CanFrame frame{};
        frame.id = id;
        frame.len = len;
        if (len > 0U && buf != nullptr) {
            std::memcpy(frame.data.data(), buf, len);
        }
        bus->txLog[bus->txCount++] = frame;
        if (bus->loopback && bus->rxTail < kCap) {
            bus->rxQueue[bus->rxTail++] = frame;
        }
        return true;
    }

    /** @brief 接收回调，从接收队列头部弹出一帧。 */
    static bool onRecv(void *ctx, n2k::CanFrame &out) noexcept
    {
        auto *bus = static_cast<FakeCanBus *>(ctx);
        if (bus->rxHead >= bus->rxTail) {
            return false;
        }
        out = bus->rxQueue[bus->rxHead++];
        return true;
    }

    /** @brief 取得操作表。 @retval CanOps。 */
    [[nodiscard]] n2k::CanOps ops() noexcept
    {
        return n2k::CanOps{&onOpen, &onSend, &onRecv, this};
    }

    /** @brief 从 29 位 CAN ID 提取 PGN（PDU1 清零 PS，PDU2 保留 PS）。 */
    [[nodiscard]] static uint32_t pgnFromCanId(uint32_t canId) noexcept
    {
        const uint32_t dp = (canId >> 24U) & 0x3U;
        const uint32_t pf = (canId >> 16U) & 0xFFU;
        const uint32_t ps = (canId >> 8U) & 0xFFU;
        return pf < 240U ? ((dp << 16U) | (pf << 8U)) : ((dp << 16U) | (pf << 8U) | ps);
    }

    /** @brief 统计发送日志中匹配指定 PGN 的帧数。 */
    [[nodiscard]] size_t countPgn(uint32_t targetPgn) const noexcept
    {
        size_t hits = 0U;
        for (size_t i = 0U; i < txCount; ++i) {
            if (pgnFromCanId(txLog[i].id) == targetPgn) {
                ++hits;
            }
        }
        return hits;
    }
};

/** @brief 测试唯一号派生：确定性、区分 SN 与 MAC、永不为 0 或 21 位全 1。 */
void testIdentityDerivation() noexcept
{
    const std::array<uint8_t, 6U> macA{0x24U, 0x6FU, 0x28U, 0xAAU, 0xBBU, 0x01U};
    const std::array<uint8_t, 6U> macB{0x24U, 0x6FU, 0x28U, 0xAAU, 0xBBU, 0x02U};

    const uint32_t u1 = n2k::deriveUniqueNumber("20260001", macA);
    const uint32_t u2 = n2k::deriveUniqueNumber("20260001", macB);
    const uint32_t u3 = n2k::deriveUniqueNumber("20260002", macA);
    const uint32_t uMacA = n2k::deriveUniqueNumber("", macA);
    const uint32_t uMacB = n2k::deriveUniqueNumber("", macB);

    TEST_ASSERT_EQUAL_UINT32(u1, u2); // 非空 SN 优先
    TEST_ASSERT_NOT_EQUAL(u1, u3);
    TEST_ASSERT_NOT_EQUAL(uMacA, uMacB);
    for (const uint32_t u : {u1, u3, uMacA, uMacB}) {
        TEST_ASSERT_TRUE(u >= 1U && u < n2k::kMaxUniqueNumber);
    }
}

/** @brief 测试能力门控与 PGN 配置校验：S20 单天线 UM982 必须禁止 127250。 */
void testCapabilitiesAndConfig() noexcept
{
    const uint8_t s20Mask =
        n2k::availablePgnMask(gnss::cap::kHeading | gnss::cap::kRtcmIn, false, false);
    TEST_ASSERT_NOT_EQUAL(0U, s20Mask & n2k::pgnBit(n2k::Pgn::kLatLonRapid));
    TEST_ASSERT_NOT_EQUAL(0U, s20Mask & n2k::pgnBit(n2k::Pgn::kGnssSatsInView));
    TEST_ASSERT_EQUAL_UINT8(0U, s20Mask & n2k::pgnBit(n2k::Pgn::kHeading));
    TEST_ASSERT_EQUAL_UINT8(0U, s20Mask & n2k::pgnBit(n2k::Pgn::kAttitude));

    const uint8_t dualAntMask = n2k::availablePgnMask(gnss::cap::kHeading, true, false);
    TEST_ASSERT_NOT_EQUAL(0U, dualAntMask & n2k::pgnBit(n2k::Pgn::kHeading));
    TEST_ASSERT_EQUAL_UINT8(0U, dualAntMask & n2k::pgnBit(n2k::Pgn::kAttitude));

    const uint8_t insMask = n2k::availablePgnMask(gnss::cap::kIns, false, false);
    TEST_ASSERT_NOT_EQUAL(0U, insMask & n2k::pgnBit(n2k::Pgn::kAttitude));

    n2k::PgnConfig cfg{};
    TEST_ASSERT_TRUE(cfg.setPeriod(n2k::Pgn::kLatLonRapid, 0U));
    TEST_ASSERT_TRUE(cfg.setPeriod(n2k::Pgn::kLatLonRapid, 50U));
    TEST_ASSERT_TRUE(cfg.setPeriod(n2k::Pgn::kLatLonRapid, 60000U));
    TEST_ASSERT_FALSE(cfg.setPeriod(n2k::Pgn::kLatLonRapid, 49U));
    TEST_ASSERT_FALSE(cfg.setPeriod(n2k::Pgn::kLatLonRapid, 60001U));
    TEST_ASSERT_EQUAL_UINT16(60000U, cfg.periodOf(n2k::Pgn::kLatLonRapid));
}

/** @brief 测试日期换算（含闰年与非法日期拦截）。 */
void testDaysSince1970() noexcept
{
    TEST_ASSERT_EQUAL_UINT16(0U, n2k::detail::daysSince1970(1970U, 1U, 1U).value());
    TEST_ASSERT_EQUAL_UINT16(10957U, n2k::detail::daysSince1970(2000U, 1U, 1U).value());
    TEST_ASSERT_EQUAL_UINT16(19782U, n2k::detail::daysSince1970(2024U, 2U, 29U).value());
    TEST_ASSERT_FALSE(n2k::detail::daysSince1970(2025U, 2U, 29U).has_value());
    TEST_ASSERT_FALSE(n2k::detail::daysSince1970(1969U, 12U, 31U).has_value());
    TEST_ASSERT_FALSE(n2k::detail::daysSince1970(2026U, 0U, 1U).has_value());
}

/** @brief 测试全部 8 类 PGN 编码并反向解码核对字段精度。 */
void testEncodeAndDecodeAllPgns() noexcept
{
    const gnss::Fix fix = makeSampleFix();
    const gnss::SatTable sats = makeSampleSats();
    n2k::InputSnapshot in{};
    in.fix = &fix;
    in.sats = &sats;
    in.heading = {.valid = true, .headingCdeg = 27050U, .updateMs = 100U};
    in.attitude = {
        .valid = true, .yawCdeg = 1234, .pitchCdeg = -450, .rollCdeg = 325, .updateMs = 100U};
    in.availableMask = 0xFFU;

    tN2kMsg msg{};

    // 129025 位置快速更新
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kLatLonRapid, 1U, in, msg));
    double lat = 0.0;
    double lon = 0.0;
    TEST_ASSERT_TRUE(ParseN2kPositionRapid(msg, lat, lon));
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 31.23456789, lat);
    TEST_ASSERT_DOUBLE_WITHIN(1e-6, 121.45678901, lon);

    // 129026 航向航速
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kCogSogRapid, 2U, in, msg));
    unsigned char sid = 0U;
    tN2kHeadingReference ref = N2khr_Unavailable;
    double cog = 0.0;
    double sog = 0.0;
    TEST_ASSERT_TRUE(ParseN2kCOGSOGRapid(msg, sid, ref, cog, sog));
    TEST_ASSERT_EQUAL_UINT8(2U, sid);
    TEST_ASSERT_EQUAL(N2khr_true, ref);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 123.45, cog * kRadToDeg);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 2.5, sog);

    // 129029 完整定位
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kGnss, 3U, in, msg));
    uint16_t days = 0U;
    double secs = 0.0;
    double alt = 0.0;
    tN2kGNSStype gnssType = N2kGNSSt_GPS;
    tN2kGNSSmethod method = N2kGNSSm_noGNSS;
    unsigned char nSats = 0U;
    double hdop = 0.0;
    double pdop = 0.0;
    double geoid = 0.0;
    unsigned char nRef = 0U;
    tN2kGNSStype refType = N2kGNSSt_GPS;
    uint16_t refId = 0U;
    double diffAge = 0.0;
    TEST_ASSERT_TRUE(ParseN2kGNSS(msg, sid, days, secs, lat, lon, alt, gnssType, method, nSats,
                                  hdop, pdop, geoid, nRef, refType, refId, diffAge));
    TEST_ASSERT_EQUAL(N2kGNSSm_RTKFixed, method);
    TEST_ASSERT_EQUAL_UINT8(18U, nSats);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 12.345, alt);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 0.85, hdop);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 1.45, pdop);
    TEST_ASSERT_EQUAL_UINT8(1U, nRef);
    TEST_ASSERT_EQUAL_UINT16(1024U, refId);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 1.2, diffAge);

    // 126992 系统时间
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kSystemTime, 4U, in, msg));
    tN2kTimeSource timeSrc = N2ktimes_LocalCrystalClock;
    TEST_ASSERT_TRUE(ParseN2kSystemTime(msg, sid, days, secs, timeSrc));
    TEST_ASSERT_EQUAL_UINT16(n2k::detail::daysSince1970(2026U, 12U, 25U).value(), days);
    TEST_ASSERT_DOUBLE_WITHIN(0.01, 12.0 * 3600.0 + 34.0 * 60.0 + 56.789, secs);
    TEST_ASSERT_EQUAL(N2ktimes_GPS, timeSrc);

    // 129539 DOP
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kGnssDop, 5U, in, msg));
    tN2kGNSSDOPmode desired = N2kGNSSdm_Unavailable;
    tN2kGNSSDOPmode actual = N2kGNSSdm_Unavailable;
    double vdop = 0.0;
    double tdop = 0.0;
    TEST_ASSERT_TRUE(ParseN2kGNSSDOPData(msg, sid, desired, actual, hdop, vdop, tdop));
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 0.85, hdop);
    TEST_ASSERT_DOUBLE_WITHIN(0.02, 1.15, vdop);

    // 129540 可见卫星（上限 18 颗且优先装入 10 颗已用卫星）
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kGnssSatsInView, 6U, in, msg));
    tN2kRangeResidualMode rrm = N2kDD072_RangeResidualsWereUsedToCalculateData;
    uint8_t svCount = 0U;
    TEST_ASSERT_TRUE(ParseN2kPGN129540(msg, sid, rrm, svCount));
    TEST_ASSERT_EQUAL_UINT8(18U, svCount);
    tSatelliteInfo firstSat{};
    TEST_ASSERT_TRUE(ParseN2kPGN129540(msg, 0U, firstSat));
    TEST_ASSERT_EQUAL_UINT8(13U, firstSat.PRN); // 第 13 号是首颗 used=true 的卫星
    TEST_ASSERT_EQUAL(N2kDD124_UsedWithDifferentialCorrections, firstSat.UsageStatus);

    // 127250 船首向
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kHeading, 7U, in, msg));
    double heading = 0.0;
    double dev = 0.0;
    double var = 0.0;
    TEST_ASSERT_TRUE(ParseN2kHeading(msg, sid, heading, dev, var, ref));
    TEST_ASSERT_EQUAL(N2khr_true, ref);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 270.50, heading * kRadToDeg);

    // 127257 姿态
    TEST_ASSERT_TRUE(n2k::detail::encodePgn(n2k::Pgn::kAttitude, 8U, in, msg));
    double yaw = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
    TEST_ASSERT_TRUE(ParseN2kAttitude(msg, sid, yaw, pitch, roll));
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 12.34, yaw * kRadToDeg);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, -4.50, pitch * kRadToDeg);
    TEST_ASSERT_DOUBLE_WITHIN(0.05, 3.25, roll * kRadToDeg);
}

// 静态托管协议栈实例：第三方库 Open() 分配的常驻缓冲保持静态可达，与 MCU 常驻生命周期一致。
n2k::Stack g_stack{};

/** @brief 测试协议栈打开、地址声明、周期错峰发送与能力门控生效。 */
void testStackOpenAndPoll() noexcept
{
    FakeCanBus bus{};
    bus.loopback = true;

    n2k::DeviceIdentity id{};
    id.uniqueNumber = 12345U;
    id.sourceAddress = 22U;
    id.modelId = "S20";
    id.swCode = "3.1.5";
    id.modelVersion = "V1.2";
    id.serialCode = "20260001";

    n2k::PgnConfig cfg{};
    TEST_ASSERT_TRUE(g_stack.init(id, bus.ops(), cfg, 1000U));
    TEST_ASSERT_TRUE(g_stack.isOpen());
    TEST_ASSERT_TRUE(bus.opened);
    // 禁止重复 init
    TEST_ASSERT_FALSE(g_stack.init(id, bus.ops(), cfg, 1000U));

    const gnss::Fix fix = makeSampleFix();
    const gnss::SatTable sats = makeSampleSats();
    n2k::InputSnapshot in{};
    in.fix = &fix;
    in.sats = &sats;
    in.heading = {.valid = true, .headingCdeg = 9000U, .updateMs = 1000U};
    // S20 单天线：不允许 127250/127257
    in.availableMask = n2k::availablePgnMask(gnss::cap::kHeading, false, false);

    // 上游 tNMEA2000::Open() 在 CANOpen 后先等待 200 ms 稳定，再发 PGN 60928 并按 ISO 11783-5
    // 观察 250 ms 地址声明窗口（期间不回环自身地址声明，避免误判同地址冲突）。
    bus.loopback = false;
    const struct timespec openWait{.tv_sec = 0, .tv_nsec = 220000000L};
    static_cast<void>(nanosleep(&openWait, nullptr));
    g_stack.parseOnly();
    TEST_ASSERT_GREATER_THAN_UINT32(0U, bus.countPgn(60928U));

    const struct timespec claimWait{.tv_sec = 0, .tv_nsec = 270000000L};
    static_cast<void>(nanosleep(&claimWait, nullptr));
    bus.loopback = true;
    g_stack.parseOnly();

    // 推进 350 ms 覆盖全部初始错峰偏移（10..260 ms）
    for (uint32_t t = 1000U; t <= 1350U; t += 20U) {
        g_stack.poll(t, in);
    }

    const n2k::Stats st = g_stack.stats();
    TEST_ASSERT_TRUE(st.open);
    TEST_ASSERT_EQUAL_UINT8(22U, st.sourceAddress);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.txFrames);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.rxFrames);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kLatLonRapid)]);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kCogSogRapid)]);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kGnss)]);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kSystemTime)]);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kGnssDop)]);
    TEST_ASSERT_GREATER_THAN_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kGnssSatsInView)]);
    TEST_ASSERT_EQUAL_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kHeading)]);
    TEST_ASSERT_EQUAL_UINT32(0U, st.pgnSent[static_cast<size_t>(n2k::Pgn::kAttitude)]);

    // 地址声明 PGN 60928 必已发出，且 129025/129029 在 CAN 发送日志中可见
    TEST_ASSERT_GREATER_THAN_UINT32(0U, bus.countPgn(60928U));
    TEST_ASSERT_GREATER_THAN_UINT32(0U, bus.countPgn(129025U));
    TEST_ASSERT_GREATER_THAN_UINT32(0U, bus.countPgn(129029U));
}

} // namespace

/** @brief Unity 用例前置钩子。 */
void setUp(void) {}
/** @brief Unity 用例后置钩子。 */
void tearDown(void) {}

/**
 * @brief 主机测试入口
 * @retval Unity 测试汇总退出码（0 通过）
 */
int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(testIdentityDerivation);
    RUN_TEST(testCapabilitiesAndConfig);
    RUN_TEST(testDaysSince1970);
    RUN_TEST(testEncodeAndDecodeAllPgns);
    RUN_TEST(testStackOpenAndPoll);
    return UNITY_END();
}
