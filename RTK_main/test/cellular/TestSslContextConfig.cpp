// EC600U SSL 上下文配置生成器与常见模组怪癖回归测试（SslContextConfig + Ec600uQuirksSuite）。

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cellular/AtEngine.hpp"
#include "cellular/LinkFsm.hpp"
#include "cellular/SslContextConfig.hpp"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

namespace {

using cellular::AtCommand;
using cellular::AtEngine;
using cellular::AtResponse;
using cellular::AtResult;
using cellular::SslParam;

constexpr auto kVerifySteps = cellular::sslConfigSteps(true);
constexpr auto kNoVerifySteps = cellular::sslConfigSteps(false);
static_assert(kVerifySteps.size() == 7U);
static_assert(kVerifySteps.back() == SslParam::kSessionCache);
static_assert(kNoVerifySteps.size() == 4U);
static_assert(kNoVerifySteps.back() == SslParam::kSessionCache);

void testSslContextConfigFormattingAndSafety()
{
    std::array<char, 64U> buf{};

    // NTRIP (ctx 1)、MQTT (ctx 2)、HTTP (ctx 3) 的 7 步全量命令精确匹配且末尾禁用 session_cache。
    TEST_ASSERT_EQUAL_STRING("AT+QSSLCFG=\"sslversion\",1,3",
                             cellular::formatSslConfigCmd(buf, 1U, SslParam::kVersion).data());
    TEST_ASSERT_EQUAL_STRING(
        "AT+QSSLCFG=\"seclevel\",1,1",
        cellular::formatSslConfigCmd(buf, 1U, SslParam::kSecLevel, true).data());
    TEST_ASSERT_EQUAL_STRING(
        "AT+QSSLCFG=\"seclevel\",3,0",
        cellular::formatSslConfigCmd(buf, 3U, SslParam::kSecLevel, false).data());
    TEST_ASSERT_EQUAL_STRING(
        "AT+QSSLCFG=\"cacert\",2,\"UFS:mqtt_ca.pem\"",
        cellular::formatSslConfigCmd(buf, 2U, SslParam::kCaCert, true, "UFS:mqtt_ca.pem").data());
    TEST_ASSERT_EQUAL_STRING(
        "AT+QSSLCFG=\"ignorelocaltime\",2,0",
        cellular::formatSslConfigCmd(buf, 2U, SslParam::kIgnoreLocalTime).data());
    TEST_ASSERT_EQUAL_STRING(
        "AT+QSSLCFG=\"ignorecertitem\",2,0",
        cellular::formatSslConfigCmd(buf, 2U, SslParam::kIgnoreCertItem).data());
    TEST_ASSERT_EQUAL_STRING("AT+QSSLCFG=\"sni\",3,1",
                             cellular::formatSslConfigCmd(buf, 3U, SslParam::kSni).data());
    TEST_ASSERT_EQUAL_STRING("AT+QSSLCFG=\"session_cache\",2,0",
                             cellular::formatSslConfigCmd(buf, 2U, SslParam::kSessionCache).data());

    // 非法上下文、空/含引号/含换行路径、缓冲不足均安全拒绝返回空视图。
    TEST_ASSERT_TRUE(cellular::formatSslConfigCmd(buf, 6U, SslParam::kVersion).empty());
    TEST_ASSERT_TRUE(cellular::formatSslConfigCmd(buf, 1U, SslParam::kCaCert, true, "").empty());
    TEST_ASSERT_TRUE(
        cellular::formatSslConfigCmd(buf, 1U, SslParam::kCaCert, true, "UFS:a\"b").empty());
    TEST_ASSERT_TRUE(
        cellular::formatSslConfigCmd(buf, 1U, SslParam::kCaCert, true, "UFS:a\r\n").empty());
    std::array<char, 8U> tiny{};
    TEST_ASSERT_TRUE(cellular::formatSslConfigCmd(tiny, 1U, SslParam::kVersion).empty());
    TEST_ASSERT_EQUAL_CHAR('\0', tiny[0]);
}

struct AtSpy final {
    AtEngine engine;
    std::vector<std::string> urcs;
    std::vector<std::string> lines;
    std::vector<AtResponse> done;
    std::string raw;
};

bool writeOk(void *, std::span<const uint8_t>) noexcept
{
    return true;
}

void onUrc(void *ctx, std::string_view line) noexcept
{
    static_cast<AtSpy *>(ctx)->urcs.emplace_back(line);
}

void onLine(void *ctx, std::string_view line) noexcept
{
    static_cast<AtSpy *>(ctx)->lines.emplace_back(line);
}

void onDone(void *ctx, const AtResponse &rsp) noexcept
{
    static_cast<AtSpy *>(ctx)->done.push_back(rsp);
}

void onRaw(void *ctx, std::span<const uint8_t> chunk) noexcept
{
    static_cast<AtSpy *>(ctx)->raw.append(reinterpret_cast<const char *>(chunk.data()),
                                          chunk.size());
}

void feed(AtSpy &spy, std::string_view text, uint32_t now)
{
    spy.engine.feed({reinterpret_cast<const uint8_t *>(text.data()), text.size()}, now);
}

// EC600U 怪癖 1：定长原始正文内嵌 "\r\nOK\r\n" 与 "+QMTRECV:" 不得提前结束命令或误触 URC。
void testEc600uRawBodyEmbeddedOkAndUrc()
{
    AtSpy spy{};
    cellular::AtPort port{};
    port.ctx = &spy;
    port.write = &writeOk;
    port.onUrc = &onUrc;
    port.urcPrefixes = std::span<const std::string_view>{cellular::kUrcPrefixes};
    spy.engine.bind(port);

    const std::string body = "HEAD\r\nOK\r\n+QMTRECV: 0,1,\"t\",\"p\"\r\nTAIL";
    AtCommand cmd{};
    cmd.text = "AT+QIRD=0,512";
    cmd.timeoutMs = 2000U;
    cmd.onLine = &onLine;
    cmd.onDone = &onDone;
    cmd.onRaw = &onRaw;
    cmd.ctx = &spy;
    cmd.rawPrefix = "+QIRD: ";
    cmd.rawMax = 512U;
    TEST_ASSERT_TRUE(spy.engine.submit(cmd, 100U));

    const std::string header = "+QIRD: " + std::to_string(body.size()) + "\r\n";
    feed(spy, header, 110U);
    feed(spy, body, 120U);
    TEST_ASSERT_TRUE(spy.done.empty());
    TEST_ASSERT_TRUE(spy.urcs.empty());
    TEST_ASSERT_EQUAL_STRING(body.c_str(), spy.raw.c_str());

    feed(spy, "\r\nOK\r\n", 130U);
    TEST_ASSERT_EQUAL_size_t(1U, spy.done.size());
    TEST_ASSERT_EQUAL_INT(static_cast<int>(AtResult::kOk), static_cast<int>(spy.done[0].result));
    TEST_ASSERT_TRUE(spy.urcs.empty());
}

// EC600U 怪癖 2：空闲期与在途命令期间穿插陈旧 URC（+QIURC/+QMTSTAT）须分流至 URC 回调且不破坏命令应答。
void testEc600uStaleUrcIsolation()
{
    AtSpy spy{};
    cellular::AtPort port{};
    port.ctx = &spy;
    port.write = &writeOk;
    port.onUrc = &onUrc;
    port.urcPrefixes = std::span<const std::string_view>{cellular::kUrcPrefixes};
    spy.engine.bind(port);

    feed(spy, "+QIURC: \"closed\",0\r\n", 10U);
    TEST_ASSERT_EQUAL_size_t(1U, spy.urcs.size());

    AtCommand cmd{};
    cmd.text = "AT+CPIN?";
    cmd.timeoutMs = 1000U;
    cmd.matchPrefix = "+CPIN:";
    cmd.onLine = &onLine;
    cmd.onDone = &onDone;
    cmd.ctx = &spy;
    TEST_ASSERT_TRUE(spy.engine.submit(cmd, 20U));

    feed(spy, "+QMTSTAT: 0,1\r\n+CPIN: READY\r\nOK\r\n", 30U);
    TEST_ASSERT_EQUAL_size_t(2U, spy.urcs.size());
    TEST_ASSERT_EQUAL_STRING("+QMTSTAT: 0,1", spy.urcs[1].c_str());
    TEST_ASSERT_EQUAL_size_t(1U, spy.lines.size());
    TEST_ASSERT_EQUAL_STRING("+CPIN: READY", spy.lines[0].c_str());
    TEST_ASSERT_EQUAL_size_t(1U, spy.done.size());
    TEST_ASSERT_EQUAL_INT(static_cast<int>(AtResult::kOk), static_cast<int>(spy.done[0].result));
}

} // namespace

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(testSslContextConfigFormattingAndSafety);
    RUN_TEST(testEc600uRawBodyEmbeddedOkAndUrc);
    RUN_TEST(testEc600uStaleUrcIsolation);
    return UNITY_END();
}
