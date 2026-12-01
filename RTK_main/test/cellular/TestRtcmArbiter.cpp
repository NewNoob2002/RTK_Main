// RTCM 来源仲裁测试（ADR-0021 §2.7，N2）：auto 窗口/去抖、强制模式、基准站与计数。

#include <cstdint>

#include "cellular/RtcmArbiter.hpp"
#include "unity.h"

namespace {

void testAutoSwitchesToNtripAfterDebounce()
{
    cellular::RtcmArbiter arbiter;
    arbiter.setNtripEnabled(true);
    arbiter.noteNtripData(0U);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kPhone, arbiter.update(1U));
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kPhone, arbiter.update(2999U));
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, arbiter.update(3000U));
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, arbiter.active());

    const auto snap = arbiter.snapshot(3001U);
    TEST_ASSERT_EQUAL(cellular::RtcmSourceMode::kAuto, snap.mode);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, snap.active);
    TEST_ASSERT_TRUE(snap.ntripFresh);
}

void testNtripWindowExpiryAndPhoneDebounce()
{
    cellular::RtcmArbiter arbiter;
    arbiter.setNtripEnabled(true);
    arbiter.noteNtripData(0U);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, arbiter.update(3000U));
    // 数据在 0 ms：4999 ms 仍新鲜，5000 ms 起候选手机，再等 3 s 去抖。
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, arbiter.update(4999U));
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, arbiter.update(5000U));
    const auto snap = arbiter.snapshot(6000U);
    TEST_ASSERT_EQUAL_UINT32(2000U, snap.pendingRemainingMs);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kPhone, arbiter.update(8000U));
}

void testForcedModesAreImmediate()
{
    cellular::RtcmArbiter arbiter;
    arbiter.setMode(cellular::RtcmSourceMode::kNtrip, 0U);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kNtrip, arbiter.update(0U));
    arbiter.setMode(cellular::RtcmSourceMode::kPhone, 1U);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kPhone, arbiter.update(1U));
    arbiter.setNtripEnabled(true);
    arbiter.noteNtripData(2U);
    TEST_ASSERT_EQUAL(cellular::RtcmSource::kPhone, arbiter.update(10000U));
}

void testSourceAndModeSropsCount()
{
    cellular::RtcmArbiter arbiter;
    arbiter.setNtripEnabled(true);
    arbiter.noteNtripData(0U);
    static_cast<void>(arbiter.update(3000U));
    TEST_ASSERT_EQUAL(cellular::RtcmSubmitResult::kAccept,
                      arbiter.submit(cellular::RtcmSource::kNtrip, 100U, false, 3001U));
    TEST_ASSERT_EQUAL(cellular::RtcmSubmitResult::kSource,
                      arbiter.submit(cellular::RtcmSource::kPhone, 50U, false, 3002U));
    TEST_ASSERT_EQUAL(cellular::RtcmSubmitResult::kMode,
                      arbiter.submit(cellular::RtcmSource::kNtrip, 70U, true, 3003U));
    const auto &counters = arbiter.counters();
    TEST_ASSERT_EQUAL_UINT32(1U, counters.ntripBlocks);
    TEST_ASSERT_EQUAL_UINT32(100U, counters.ntripBytes);
    TEST_ASSERT_EQUAL_UINT32(1U, counters.phoneDrops);
    TEST_ASSERT_EQUAL_UINT32(1U, counters.modeDrops);

    arbiter.resetCounters();
    TEST_ASSERT_EQUAL_UINT32(0U, arbiter.counters().ntripBytes);
    TEST_ASSERT_EQUAL_UINT32(0U, arbiter.counters().modeDrops);
}

void testPhoneAcceptedByDefault()
{
    cellular::RtcmArbiter arbiter;
    TEST_ASSERT_EQUAL(cellular::RtcmSubmitResult::kAccept,
                      arbiter.submit(cellular::RtcmSource::kPhone, 12U, false, 0U));
    TEST_ASSERT_EQUAL(cellular::RtcmSubmitResult::kSource,
                      arbiter.submit(cellular::RtcmSource::kNtrip, 12U, false, 0U));
    TEST_ASSERT_EQUAL_UINT32(12U, arbiter.counters().phoneBytes);
    TEST_ASSERT_EQUAL_UINT32(1U, arbiter.counters().ntripDrops);
}

/** @brief 验证接受时刻与拒收、切换、新鲜窗口以及时钟回绕相互独立。 */
void testAcceptedTimestampsAndFreshness()
{
    using namespace cellular;
    RtcmArbiter arbiter;
    const auto initial = arbiter.snapshot(0U);
    TEST_ASSERT_FALSE(initial.lastPhoneAccepted.valid);
    TEST_ASSERT_FALSE(initial.lastNtripAccepted.valid);
    TEST_ASSERT_FALSE(initial.recentCorrection(0U).has_value());

    TEST_ASSERT_EQUAL(RtcmSubmitResult::kAccept,
                      arbiter.submit(RtcmSource::kPhone, 10U, false, 0U));
    arbiter.noteNtripData(1U);
    TEST_ASSERT_EQUAL(RtcmSubmitResult::kSource,
                      arbiter.submit(RtcmSource::kNtrip, 10U, false, 1U));
    auto snap = arbiter.snapshot(2U);
    TEST_ASSERT_TRUE(snap.lastPhoneAccepted.valid);
    TEST_ASSERT_EQUAL_UINT32(0U, snap.lastPhoneAccepted.atMs);
    TEST_ASSERT_TRUE(snap.ntripFresh);
    TEST_ASSERT_FALSE(snap.lastNtripAccepted.valid);

    arbiter.setMode(RtcmSourceMode::kNtrip, 3U);
    snap = arbiter.snapshot(3U);
    TEST_ASSERT_EQUAL(RtcmSource::kPhone, snap.recentCorrection(3U).value().source);
    TEST_ASSERT_EQUAL(RtcmSubmitResult::kAccept,
                      arbiter.submit(RtcmSource::kNtrip, 10U, false, 4U));
    TEST_ASSERT_EQUAL(RtcmSubmitResult::kMode, arbiter.submit(RtcmSource::kNtrip, 10U, true, 5U));
    arbiter.resetCounters();
    snap = arbiter.snapshot(6U);
    TEST_ASSERT_TRUE(snap.lastNtripAccepted.valid);
    TEST_ASSERT_EQUAL_UINT32(4U, snap.lastNtripAccepted.atMs);
    TEST_ASSERT_EQUAL(RtcmSource::kNtrip, snap.recentCorrection(6U).value().source);
    TEST_ASSERT_EQUAL_UINT32(2U, snap.recentCorrection(6U).value().ageMs);
    TEST_ASSERT_EQUAL_UINT32(4999U, snap.recentCorrection(5003U).value().ageMs);
    TEST_ASSERT_FALSE(snap.recentCorrection(5004U).has_value());
    TEST_ASSERT_FALSE(arbiter.snapshot(5004U).recentCorrection(5004U).has_value());
    TEST_ASSERT_TRUE(arbiter.snapshot(5U).lastNtripAccepted.valid);
    TEST_ASSERT_FALSE(arbiter.snapshot(5U).recentCorrection(5U).has_value());

    TEST_ASSERT_EQUAL(RtcmSubmitResult::kAccept,
                      arbiter.submit(RtcmSource::kNtrip, 10U, false, UINT32_MAX - 1U));
    snap = arbiter.snapshot(1U);
    TEST_ASSERT_EQUAL_UINT32(3U, snap.recentCorrection(1U).value().ageMs);
    TEST_ASSERT_EQUAL_UINT32(0U, snap.recentCorrection(UINT32_MAX - 2U).value().ageMs);
    // 超出 1 s 偏差容忍的"负龄期"是回绕后的陈旧记录，必须判过期。
    TEST_ASSERT_EQUAL_UINT32(0U, snap.recentCorrection(UINT32_MAX - 1001U).value().ageMs);
    TEST_ASSERT_FALSE(snap.recentCorrection(UINT32_MAX - 1002U).has_value());
    TEST_ASSERT_FALSE(snap.recentCorrection((UINT32_MAX - 1U) + UINT32_MAX / 2U + 2U).has_value());
}

void testNames()
{
    TEST_ASSERT_EQUAL_STRING("phone", cellular::rtcmSourceName(cellular::RtcmSource::kPhone));
    TEST_ASSERT_EQUAL_STRING("ntrip", cellular::rtcmSourceName(cellular::RtcmSource::kNtrip));
    TEST_ASSERT_EQUAL_STRING("auto", cellular::rtcmSourceModeName(cellular::RtcmSourceMode::kAuto));
}

} // namespace

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testAutoSwitchesToNtripAfterDebounce);
    RUN_TEST(testNtripWindowExpiryAndPhoneDebounce);
    RUN_TEST(testForcedModesAreImmediate);
    RUN_TEST(testSourceAndModeSropsCount);
    RUN_TEST(testPhoneAcceptedByDefault);
    RUN_TEST(testAcceptedTimestampsAndFreshness);
    RUN_TEST(testNames);
    return UNITY_END();
}
