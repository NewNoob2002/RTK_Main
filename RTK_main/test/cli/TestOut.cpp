// cli 统一输出出口（components/cli/src/Out.cpp，ADR-0009 §2.8）的 host 单元测试：
// 行尾展开、跨调用的 "\r\n" 状态、整行一次写出、超长回落 stdout、日志钩子重入拒绝。
// 单线程执行；输出端是记录到静态缓冲的假 sink。

#include <array>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "cli/Out.hpp"
#include "unity.h"

namespace {

std::string s_sunk;     // sink 收到的全部字节
std::string s_tapped;   // tap 收到的全部原始字节
int s_sink_calls = 0;   // sink 调用次数
int s_reentry_rc = 0;   // 重入测试中嵌套 outLogVprintf 的返回值
bool s_reenter = false; // 置位时 sink 内部再打一次“日志”

void fakeTap(void *ctx, const char *text, size_t len) noexcept
{
    auto *dst = static_cast<std::string *>(ctx);
    if (dst != nullptr) {
        dst->append(text, len);
    }
}

int logCall(const char *fmt, ...) noexcept
{
    va_list args;
    va_start(args, fmt);
    const int rc = cli::outLogVprintf(fmt, args);
    va_end(args);
    return rc;
}

void fakeSink(const char *text, size_t len) noexcept
{
    ++s_sink_calls;
    s_sunk.append(text, len);
    if (s_reenter) {
        s_reenter = false;
        s_reentry_rc = logCall("nested %d\n", 1);
    }
}

} // namespace

void setUp(void)
{
    s_sunk.clear();
    s_tapped.clear();
    s_sink_calls = 0;
    s_reentry_rc = 0;
    s_reenter = false;
    cli::setOutTap(nullptr, nullptr);
    cli::setOutTapMutedTask(nullptr);
    cli::setOutSink(fakeSink, true);
}

void tearDown(void)
{
    cli::setOutTap(nullptr, nullptr);
    cli::setOutTapMutedTask(nullptr);
    cli::setOutSink(nullptr, false);
}

static void testCrlfExpandedOncePerLine(void)
{
    cli::outPrintf("  %-4s %d\n", "ab", 7);
    TEST_ASSERT_EQUAL_STRING("  ab   7\r\n", s_sunk.c_str());
    TEST_ASSERT_EQUAL_INT(1, s_sink_calls);
}

static void testExistingCrlfNotDoubled(void)
{
    static constexpr char kLine[] = "[1.000] evt\r\n";
    cli::outWrite(kLine, sizeof(kLine) - 1U);
    TEST_ASSERT_EQUAL_STRING("[1.000] evt\r\n", s_sunk.c_str());
}

static void testCrLfSplitAcrossCalls(void)
{
    cli::outWrite("a\r", 2U);
    cli::outWrite("\nb\n", 3U);
    TEST_ASSERT_EQUAL_STRING("a\r\nb\r\n", s_sunk.c_str());
}

static void testNoCrlfModePassthrough(void)
{
    cli::setOutSink(fakeSink, false);
    cli::outPrintf("x\ny\n");
    TEST_ASSERT_EQUAL_STRING("x\ny\n", s_sunk.c_str());
}

static void testLongNewlineRunChunkedWithoutLoss(void)
{
    // 全是 '\n' 时展开后长度翻倍，超过展开缓冲需要分段；内容不能丢。
    std::string text(cli::kOutLineMax - 1U, '\n');
    cli::outWrite(text.data(), text.size());
    TEST_ASSERT_EQUAL_size_t(text.size() * 2U, s_sunk.size());
    TEST_ASSERT_GREATER_THAN_INT(1, s_sink_calls);
    for (size_t i = 0; i < s_sunk.size(); i += 2U) {
        TEST_ASSERT_EQUAL_CHAR('\r', s_sunk[i]);
        TEST_ASSERT_EQUAL_CHAR('\n', s_sunk[i + 1U]);
    }
}

static void testOverlongFormatFallsBackToStdout(void)
{
    // 超过 kOutLineMax 的一条输出改走 stdout（不截断），sink 不应收到半截内容。
    const std::string big(cli::kOutLineMax + 10U, 'z');
    cli::outPrintf("%s\n", big.c_str());
    TEST_ASSERT_EQUAL_INT(0, s_sink_calls);
}

static void testLogReentryRejected(void)
{
    s_reenter = true;
    const int rc = logCall("outer\n");
    TEST_ASSERT_EQUAL_INT(6, rc);
    TEST_ASSERT_EQUAL_INT(-1, s_reentry_rc); // 同任务重入不碰缓冲
    TEST_ASSERT_EQUAL_STRING("outer\r\n", s_sunk.c_str());
}

static void testTapCoversSinkStdoutAndOverflow(void)
{
    cli::setOutTap(fakeTap, &s_tapped);
    cli::outPrintf("hi %d\n", 1);
    TEST_ASSERT_EQUAL_STRING("hi 1\n", s_tapped.c_str());

    // stdout 回落路径（sink == nullptr）也必须触发 Tap。
    s_tapped.clear();
    cli::setOutSink(nullptr, false);
    cli::outWrite("raw\n", 4U);
    TEST_ASSERT_EQUAL_STRING("raw\n", s_tapped.c_str());

    // 超长格式化回落路径也必须触发 Tap。
    s_tapped.clear();
    cli::setOutSink(fakeSink, true);
    const std::string big(cli::kOutLineMax + 10U, 'q');
    cli::outPrintf("%s\n", big.c_str());
    TEST_ASSERT_EQUAL_size_t(big.size() + 1U, s_tapped.size());
    TEST_ASSERT_EQUAL_CHAR('q', s_tapped.front());
}

static void testTapMuteIsPerThreadAndCrossThreadLogNotRejected(void)
{
    cli::setOutTap(fakeTap, &s_tapped);
    int dummy = 0;
    cli::setOutTapMutedTask(&dummy);
    cli::outPrintf("muted\n");
    TEST_ASSERT_TRUE(s_tapped.empty());

    // 另一线程调用 outLogVprintf 不应被屏蔽，且不误判为同任务重入。
    std::atomic<int> otherRc{-99};
    std::thread worker([&otherRc]() { otherRc.store(logCall("from-worker\n")); });
    worker.join();
    TEST_ASSERT_EQUAL_INT(12, otherRc.load());
    TEST_ASSERT_EQUAL_STRING("from-worker\n", s_tapped.c_str());

    cli::setOutTapMutedTask(nullptr);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(testCrlfExpandedOncePerLine);
    RUN_TEST(testExistingCrlfNotDoubled);
    RUN_TEST(testCrLfSplitAcrossCalls);
    RUN_TEST(testNoCrlfModePassthrough);
    RUN_TEST(testLongNewlineRunChunkedWithoutLoss);
    RUN_TEST(testOverlongFormatFallsBackToStdout);
    RUN_TEST(testLogReentryRejected);
    RUN_TEST(testTapCoversSinkStdoutAndOverflow);
    RUN_TEST(testTapMuteIsPerThreadAndCrossThreadLogNotRejected);
    return UNITY_END();
}
