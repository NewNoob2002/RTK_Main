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
    RUN_TEST(testNames);
    return UNITY_END();
}
