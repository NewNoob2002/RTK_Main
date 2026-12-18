// NTRIP 请求/响应/sourcetable/GGA 主机测试（ADR-0021 §2.6，N2）。

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "cellular/NtripClient.hpp"
#include "cellular/NtripTypes.hpp"
#include "unity.h"

namespace {

std::span<const uint8_t> bytesOf(std::string_view text) noexcept
{
    // std::string 的连续存储可安全按只读字节视图读取。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}

std::string requestText(const cellular::NtripRequest &req) noexcept
{
    std::array<char, cellular::kNtripRequestBytes> buf{};
    const size_t len = cellular::makeNtripRequest(req, buf);
    if (len == 0U) {
        return {};
    }
    return std::string(buf.data(), len);
}

/** @brief 最大长度请求使用完整 Basic，Rev2 仅在显式选择时发送。 */
void testLongCredentials()
{
    const std::string user(63, 'u'), pass(63, 'p'), host(63, 'h'), mount(31, 'm');
    cellular::NtripRequest req{host, mount, user, pass, 65535U};
    constexpr std::string_view expected =
        "dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1dXV1OnBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcA==";
    std::array<char, 172U> auth{};
    TEST_ASSERT_EQUAL_size_t(expected.size(), cellular::encodeBasicCredentials(user, pass, auth));
    TEST_ASSERT_EQUAL_MEMORY(expected.data(), auth.data(), expected.size());
    for (bool rev2 : {false, true}) {
        req.rev2 = rev2;
        const auto request = requestText(req);
        TEST_ASSERT_TRUE(request.find(expected) != std::string::npos);
        TEST_ASSERT_EQUAL(rev2, request.find("Ntrip-Version: Ntrip/2.0\r\n") != std::string::npos);
    }
    const std::string tooLong(64, 'x');
    req.user = tooLong;
    TEST_ASSERT_TRUE(requestText(req).empty());
    req.user = user;
    req.pass = tooLong;
    TEST_ASSERT_TRUE(requestText(req).empty());
}

/** @brief 手机回写对空白占位字段逐个保留原值。 */
void testPhoneLongCredentials()
{
    cellular::NtripConfig cfg{};
    std::fill_n(cfg.user.begin(), 63, 'u');
    std::fill_n(cfg.pass.begin(), 63, 'p');
    const auto original = cfg;
    std::array<uint8_t, cellular::kNtripPhoneBytes> packet{};
    cellular::encodeNtripPhoneConfig(cfg, 0U, packet);
    const std::array<uint8_t, 32U> zero{};
    TEST_ASSERT_EQUAL_MEMORY(zero.data(), packet.data() + 60, zero.size());
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk,
                      cellular::decodeNtripPhoneConfig(packet, cfg));
    TEST_ASSERT_TRUE(cfg == original);
    packet[76] = 'x';
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk,
                      cellular::decodeNtripPhoneConfig(packet, cfg));
    TEST_ASSERT_TRUE(cfg.user == original.user);
    TEST_ASSERT_EQUAL_STRING("x", cfg.pass.data());
}

constexpr std::string_view kChunkHeader =
    "HTTP/1.1 200 OK\r\ntRaNsFeR-EnCoDiNg: identity, ChUnKeD\r\n\r\n";

/** @brief 同包多块、逐字节、终止块和复用后的普通响应。 */
void testChunkedBody()
{
    const auto collect = [](void *ctx, std::span<const uint8_t> data) noexcept {
        auto &out = *static_cast<std::string *>(ctx);
        out.append(data.begin(), data.end());
    };
    const auto wire =
        std::string(kChunkHeader) + "2 ;ext=1\r\nRT\r\nA \r\nCM12345678\r\n0\t\r\n\r\nignored";
    {
        cellular::NtripClient client;
        client.opened(0U);
        std::string result;
        client.receive(bytesOf(kChunkHeader), 1U, collect, &result);
        client.receive(bytesOf("4\r\nRTCM\r\n"), 2U, collect, &result);
        TEST_ASSERT_EQUAL_STRING("RTCM", result.c_str());
        TEST_ASSERT_EQUAL(cellular::NtripState::kStreaming, client.state());
        TEST_ASSERT_EQUAL_UINT32(1U, client.streamBlocks());
    }
    for (bool split : {false, true}) {
        cellular::NtripClient client;
        client.opened(0U);
        std::string result;
        if (split) {
            for (auto byte : bytesOf(wire)) {
                client.receive({&byte, 1U}, 1U, collect, &result);
            }
        } else {
            client.receive(bytesOf(wire), 1U, collect, &result);
        }
        TEST_ASSERT_EQUAL_STRING("RTCM12345678", result.c_str());
        TEST_ASSERT_EQUAL_UINT32(12U, client.streamBytes());
        TEST_ASSERT_EQUAL(cellular::NtripState::kIdle, client.state());
        TEST_ASSERT_EQUAL(cellular::NtripError::kNone, client.error());
        TEST_ASSERT_TRUE(client.retry());
        client.opened(2U);
        result.clear();
        client.receive(bytesOf("HTTP/1.1 200 OK\r\nTransfer-Encoding: unchunked\r\n\r\nraw"), 3U,
                       collect, &result);
        TEST_ASSERT_EQUAL_STRING("raw", result.c_str());
    }
}

/** @brief 非法块长、溢出和损坏的 CRLF 被拒绝。 */
void testChunkErrors()
{
    for (auto bad : {"G\r\n", "100000000\r\n", "\r\n", "1\rX", "1\r\naX", "0\r\n\rX"}) {
        cellular::NtripClient client;
        client.opened(0U);
        client.receive(bytesOf(kChunkHeader), 1U, nullptr, nullptr);
        client.receive(bytesOf(bad), 2U, nullptr, nullptr);
        TEST_ASSERT_EQUAL(cellular::NtripError::kResponse, client.error());
    }
}

/** @brief 分块边界与源表行边界无关。 */
void testChunkTable()
{
    cellular::NtripClient client;
    client.connect(true, false, 0U);
    client.opened(0U);
    client.receive(bytesOf(kChunkHeader), 1U, nullptr, nullptr);
    for (auto byte : bytesOf("5\r\nSTR;M\r\n15\r\nP;x\r\nENDSOURCETABLE\r\n\r\n0\r\n\r\n")) {
        client.receive({&byte, 1U}, 2U, nullptr, nullptr);
    }
    TEST_ASSERT_TRUE(client.tableDone());
    TEST_ASSERT_EQUAL_size_t(1U, client.mounts().size());
    TEST_ASSERT_EQUAL_STRING("MP", client.mounts().front().data());
    TEST_ASSERT_EQUAL_UINT32(0U, client.streamBytes());
}

void testRequestFormatAndBasicAuth()
{
    const std::string text = requestText({
        .host = "caster.example",
        .mount = "MOUNT",
        .user = "alice",
        .pass = "secret",
        .port = 2101U,
        .table = false,
    });
    TEST_ASSERT_FALSE(text.empty());
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "GET /MOUNT HTTP/1.1\r\n"));
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "User-Agent: NTRIP RTKMain/3.1.0\r\n"));
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "Host: caster.example:2101\r\n"));
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "Authorization: Basic "));
    // base64("alice:secret") = YWxpY2U6c2VjcmV0
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "YWxpY2U6c2VjcmV0\r\n"));
    TEST_ASSERT_EQUAL_STRING("\r\n\r\n", text.c_str() + text.size() - 4U);
}

void testRequestEmptyUserOmitsAuthorizationAndTableRequest()
{
    const std::string text = requestText({
        .host = "10.0.0.2",
        .mount = "",
        .user = "",
        .pass = "",
        .port = 2101U,
        .table = true,
    });
    TEST_ASSERT_FALSE(text.empty());
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "GET / HTTP/1.1\r\n"));
    TEST_ASSERT_NULL(std::strstr(text.c_str(), "Authorization:"));
    TEST_ASSERT_NOT_NULL(std::strstr(text.c_str(), "Host: 10.0.0.2:2101\r\n"));
}

void testRequestRejectsInvalidFields()
{
    std::array<char, cellular::kNtripRequestBytes> buf{};
    TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(cellular::makeNtripRequest(
                                     {.host = "", .mount = "M", .port = 2101U}, buf)));
    TEST_ASSERT_EQUAL_UINT32(0U,
                             static_cast<uint32_t>(cellular::makeNtripRequest(
                                 {.host = "h", .mount = "", .port = 2101U, .table = false}, buf)));
    TEST_ASSERT_EQUAL_UINT32(0U,
                             static_cast<uint32_t>(cellular::makeNtripRequest(
                                 {.host = "h", .mount = "M", .user = "a b", .port = 2101U}, buf)));
    TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(cellular::makeNtripRequest(
                                     {.host = "h", .mount = "M", .port = 0U}, buf)));
}

void testIcyStreamHeadersSplitAcrossChunks()
{
    cellular::NtripClient client;
    client.connect(false, false, 0U);
    client.opened(0U);
    auto rest = client.receive(bytesOf("ICY 200 OK\r\nServer: NTRIP"), 10U);
    TEST_ASSERT_TRUE(rest.empty());
    TEST_ASSERT_EQUAL(cellular::NtripState::kRequesting, client.state());
    rest = client.receive(bytesOf("\r\n\r\nRTCM"), 20U);
    TEST_ASSERT_EQUAL(cellular::NtripState::kStreaming, client.state());
    TEST_ASSERT_EQUAL_UINT32(4U, static_cast<uint32_t>(rest.size()));
    TEST_ASSERT_EQUAL_UINT8('R', rest[0U]);
    TEST_ASSERT_EQUAL_UINT32(4U, client.streamBytes());
    TEST_ASSERT_EQUAL_UINT32(1U, client.streamBlocks());
    TEST_ASSERT_EQUAL_UINT32(20U, client.lastDataMs());
}

void testHttp200HeadersSplitAcrossChunks()
{
    cellular::NtripClient client;
    client.connect(false, false, 0U);
    client.opened(0U);
    TEST_ASSERT_TRUE(client.receive(bytesOf("HTTP/1.1 200 OK\r\nContent-Type: gnss"), 5U).empty());
    const auto rest = client.receive(bytesOf(std::string_view{"\r\n\r\n\xD3\x00\x13", 7U}), 6U);
    TEST_ASSERT_EQUAL(cellular::NtripState::kStreaming, client.state());
    TEST_ASSERT_EQUAL_UINT32(3U, static_cast<uint32_t>(rest.size()));
    TEST_ASSERT_EQUAL_UINT32(3U, client.streamBytes());
}

void testResponseErrors()
{
    {
        cellular::NtripClient client;
        client.connect(false, false, 0U);
        client.opened(0U);
        static_cast<void>(client.receive(bytesOf("HTTP/1.1 401 Unauthorized\r\n\r\n"), 1U));
        TEST_ASSERT_EQUAL(cellular::NtripState::kError, client.state());
        TEST_ASSERT_EQUAL(cellular::NtripError::kAuth, client.error());
        TEST_ASSERT_EQUAL_UINT8(1U, client.authFailures());
    }
    {
        cellular::NtripClient client;
        client.connect(false, false, 0U);
        client.opened(0U);
        static_cast<void>(client.receive(bytesOf("ICY 404 Not Found\r\n\r\n"), 1U));
        TEST_ASSERT_EQUAL(cellular::NtripError::kNotFound, client.error());
    }
    {
        cellular::NtripClient client;
        client.connect(false, false, 0U);
        client.opened(0U);
        static_cast<void>(client.receive(bytesOf("ICY 500 Oops\r\n\r\n"), 1U));
        TEST_ASSERT_EQUAL(cellular::NtripError::kResponse, client.error());
    }
    {
        cellular::NtripClient client;
        client.connect(false, false, 0U);
        client.opened(0U);
        static_cast<void>(client.receive(bytesOf("garbage\r\n"), 1U));
        TEST_ASSERT_EQUAL(cellular::NtripError::kResponse, client.error());
    }
}

void testAuthFailureStopsRetryUntilConfigChange()
{
    cellular::NtripClient client;
    for (uint8_t i = 0U; i < cellular::kNtripAuthFailLimit; ++i) {
        client.connect(false, false, i);
        client.opened(i);
        const auto response =
            i == 0U ? "HTTP/1.1 401 Unauthorized\r\n\r\n" : "HTTP/1.1 403 Forbidden\r\n\r\n";
        static_cast<void>(client.receive(bytesOf(response), i));
        TEST_ASSERT_EQUAL(cellular::NtripError::kAuth, client.error());
        TEST_ASSERT_EQUAL_UINT16(i == 0U ? 401U : 403U, client.responseCode());
    }
    TEST_ASSERT_EQUAL_UINT8(cellular::kNtripAuthFailLimit, client.authFailures());
    TEST_ASSERT_FALSE(client.retry());
    client.connect(false, false, 10U);
    TEST_ASSERT_EQUAL(cellular::NtripState::kError, client.state());
    TEST_ASSERT_EQUAL(cellular::NtripError::kAuth, client.error());
    client.connect(false, true, 20U);
    TEST_ASSERT_EQUAL(cellular::NtripState::kConnecting, client.state());
    TEST_ASSERT_EQUAL_UINT8(0U, client.authFailures());
}

void testSourcetableSplitAndEndMarker()
{
    cellular::NtripClient client;
    client.connect(true, false, 0U);
    client.opened(0U);
    TEST_ASSERT_TRUE(client.receive(bytesOf("SOURCETABLE 200 OK\r\nSTR;MOUN"), 10U).empty());
    TEST_ASSERT_TRUE(
        client.receive(bytesOf("T1;RTCM 3;1004;0;GPS;NET;USA;0.0;0.0;0;0;none\r\n"), 20U).empty());
    TEST_ASSERT_TRUE(
        client.receive(bytesOf("STR;MOUNT2;RTCM 3\r\nENDSOURCETABLE\r\n"), 30U).empty());
    TEST_ASSERT_TRUE(client.tableDone());
    TEST_ASSERT_EQUAL_UINT8(2U, client.mountCache().count);
    TEST_ASSERT_EQUAL_STRING("MOUNT1", client.mountCache().names[0U].data());
    TEST_ASSERT_EQUAL_STRING("MOUNT2", client.mountCache().names[1U].data());
    TEST_ASSERT_EQUAL(cellular::NtripState::kIdle, client.state());
}

/** @brief 校验 0/1/15/16/32/33/40 条、过长跳过、顺序及 0x11 的每个字节。 */
void testSourcetableLimitsAndOverlongName()
{
    constexpr std::array<size_t, 7U> sizes{0U, 1U, 15U, 16U, 32U, 33U, 40U};
    constexpr std::string_view fullName = "ABCDEFGHIJKLMNOP";
    cellular::NtripClient client;
    for (const size_t size : sizes) {
        client.connect(true, false, 0U);
        client.opened(0U);
        TEST_ASSERT_TRUE(client.receive(bytesOf("SOURCETABLE 200 OK\r\n"), 1U).empty());
        std::vector<std::string> expected;
        uint32_t skipped = 0U;
        for (size_t i = 0U; i < size; ++i) {
            std::string name = i == 0U ? std::string{fullName} : "M" + std::to_string(i);
            if (i == 1U) {
                name = fullName.substr(0U, 15U);
            } else if (size == 40U && (i == 2U || i == 39U)) {
                name = "ABCDEFGHIJKLMNOPQ";
                ++skipped;
            } else if (size == 40U && i == 3U) {
                name = std::string(80U, 'X'); // 挂载点末尾已超出行前缀。
                ++skipped;
            }
            if (name.size() <= 16U && expected.size() < 32U) {
                expected.push_back(name);
            }
            const auto line = "STR;" + name + ";metadata that exceeds the parser line buffer\r\n";
            TEST_ASSERT_TRUE(client.receive(bytesOf(line), 2U).empty());
        }
        TEST_ASSERT_TRUE(client.receive(bytesOf("ENDSOURCETABLE\r\n"), 3U).empty());
        TEST_ASSERT_TRUE(client.tableDone());
        TEST_ASSERT_EQUAL_UINT32(size, client.tableMountCount());
        TEST_ASSERT_EQUAL_UINT32(skipped, client.tableSkippedLong());
        TEST_ASSERT_EQUAL_UINT32(expected.size(), client.mounts().size());

        std::array<uint8_t, 516U> out{};
        out.fill(0xFFU);
        const auto len = cellular::encodeNtripMounts(client.mounts(), out);
        TEST_ASSERT_EQUAL_UINT32(4U + 16U * expected.size(), len);
        const std::array<uint8_t, 4U> prefix{1U, static_cast<uint8_t>(expected.size()), 0U, 0U};
        TEST_ASSERT_EQUAL_UINT8_ARRAY(prefix.data(), out.data(), prefix.size());
        for (size_t i = 0U; i < expected.size(); ++i) {
            expected[i].resize(16U, '\0');
            TEST_ASSERT_EQUAL_MEMORY(expected[i].data(), out.data() + 4U + i * 16U, 16U);
        }
    }
    const auto &name = client.mounts().front();
    const auto request = requestText(
        {.host = "caster.example", .mount = std::string_view{name.data(), name.size()}});
    TEST_ASSERT_TRUE(request.starts_with("GET /ABCDEFGHIJKLMNOP HTTP/1.1\r\n"));

    // 含空白或不可见字符的条目不入缓存、不计入过长跳过，单独计入非法跳过。
    client.connect(true, false, 4U);
    TEST_ASSERT_EQUAL_UINT32(0U, client.tableSkippedLong());
    TEST_ASSERT_EQUAL_UINT32(0U, client.tableSkippedInvalid());
    client.opened(4U);
    TEST_ASSERT_TRUE(
        client
            .receive(bytesOf("SOURCETABLE 200 OK\r\nSTR;AB CD;x\r\nSTR;BAD\x7f;x\r\n"
                             "STR;ABCDEFGHIJKLMNOPQ;x\r\nSTR;GOOD1;x\r\nENDSOURCETABLE\r\n"),
                     5U)
            .empty());
    TEST_ASSERT_TRUE(client.tableDone());
    TEST_ASSERT_EQUAL_UINT32(4U, client.tableMountCount());
    TEST_ASSERT_EQUAL_UINT32(1U, client.tableSkippedLong());
    TEST_ASSERT_EQUAL_UINT32(2U, client.tableSkippedInvalid());
    TEST_ASSERT_EQUAL_UINT32(1U, client.mounts().size());
    TEST_ASSERT_EQUAL_STRING("GOOD1", client.mounts().front().data());
    client.connect(true, false, 6U);
    TEST_ASSERT_EQUAL_UINT32(0U, client.tableSkippedLong());
    TEST_ASSERT_EQUAL_UINT32(0U, client.tableSkippedInvalid());
}

void testTableReplacementPublishesOnlyOnEnd()
{
    cellular::NtripClient client;
    client.connect(true, false, 0U);
    client.opened(0U);
    static_cast<void>(client.receive(
        bytesOf("SOURCETABLE 200 OK\r\nSTR;OLD1;x\r\nSTR;OLD2;x\r\nENDSOURCETABLE\r\n"), 1U));
    TEST_ASSERT_EQUAL_UINT8(2U, client.mountCache().count);

    const auto previous = client.mountCache();
    client.connect(true, false, 2U);
    client.opened(2U);
    static_cast<void>(client.receive(bytesOf("SOURCETABLE 200 OK\r\nSTR;NEW1;x\r\n"), 3U));
    // 发布方保留上次完整结果，解析器直到结束标记才允许发布。
    TEST_ASSERT_FALSE(client.tableDone());
    TEST_ASSERT_EQUAL_UINT8(2U, previous.count);
    TEST_ASSERT_EQUAL_STRING("OLD1", previous.names[0U].data());
    static_cast<void>(client.receive(bytesOf("ENDSOURCETABLE\r\n"), 4U));
    TEST_ASSERT_EQUAL_UINT8(1U, client.mountCache().count);
    TEST_ASSERT_EQUAL_STRING("NEW1", client.mountCache().names[0U].data());
}

/** @brief HIL 2026-11-28：回调用较新的时钟刷新 lastDataMs_，tick 的 nowMs 稍旧时不得误判超时。 */
void testExpireToleratesNewerCallbackClock()
{
    cellular::NtripClient client;
    client.connect(false, false, 1000U);
    client.opened(1005U);
    TEST_ASSERT_FALSE(client.expire(1000U));
    static_cast<void>(client.receive(bytesOf("ICY 200 OK\r\n\r\nRTCM"), 2008U));
    TEST_ASSERT_FALSE(client.expire(2003U));
    TEST_ASSERT_EQUAL(cellular::NtripState::kStreaming, client.state());
}

void testSilentRetry()
{
    cellular::NtripClient client;
    uint32_t now = UINT32_MAX - 100000U;
    auto start = [&]() {
        client.connect(false, false, now);
        client.opened(now);
        static_cast<void>(client.receive(bytesOf("HTTP/1.1 200 OK\r\n\r\n"), now));
    };
    start();
    now += cellular::kNtripSilenceMs;
    TEST_ASSERT_TRUE(client.expire(now));
    TEST_ASSERT_TRUE(client.held());
    client.noteGga(now - 5001U);
    client.pollRetry(now, true);
    TEST_ASSERT_TRUE(client.held());
    client.noteGga(now);
    client.pollRetry(now, false);
    TEST_ASSERT_TRUE(client.held());
    client.pollRetry(now, true);
    TEST_ASSERT_FALSE(client.held());
    for (auto delay : {30000U, 60000U, 120000U, 240000U, 300000U, 300000U}) {
        start();
        now += 10000U;
        client.noteGga(now);
        client.pollRetry(now, true);
        now += 20000U;
        client.pollRetry(now, false);
        TEST_ASSERT_TRUE(client.expire(now));
        TEST_ASSERT_EQUAL_UINT32(delay, client.remainingMs(now));
        now += delay;
        client.pollRetry(now - 1U, false);
        TEST_ASSERT_TRUE(client.held());
        client.pollRetry(now, false);
        TEST_ASSERT_FALSE(client.held());
    }
    start();
    static_cast<void>(client.receive(bytesOf("x"), now));
    TEST_ASSERT_EQUAL_UINT32(0U, client.silentCount());
    now += cellular::kNtripSilenceMs;
    TEST_ASSERT_TRUE(client.expire(now));
    TEST_ASSERT_FALSE(client.held());
    start();
    client.noteGga(now);
    client.pollRetry(now, true);
    TEST_ASSERT_TRUE(client.expire(now + cellular::kNtripSilenceMs));
    TEST_ASSERT_TRUE(client.held());
    client.connect(false, true, now + cellular::kNtripSilenceMs);
    TEST_ASSERT_FALSE(client.held());
    TEST_ASSERT_EQUAL_UINT32(0U, client.silentCount());
}

void testSilenceTimeoutAndLinkClose()
{
    cellular::NtripClient client;
    client.connect(false, false, 0U);
    client.opened(0U);
    static_cast<void>(client.receive(bytesOf("ICY 200 OK\r\n\r\nRTCM"), 10U));
    TEST_ASSERT_EQUAL(cellular::NtripState::kStreaming, client.state());
    TEST_ASSERT_FALSE(client.expire(10U + cellular::kNtripSilenceMs - 1U));
    TEST_ASSERT_TRUE(client.expire(10U + cellular::kNtripSilenceMs));
    TEST_ASSERT_EQUAL(cellular::NtripState::kError, client.state());
    TEST_ASSERT_EQUAL(cellular::NtripError::kTimeout, client.error());

    cellular::NtripClient other;
    other.connect(false, false, 0U);
    other.opened(0U);
    other.closed();
    TEST_ASSERT_EQUAL(cellular::NtripError::kLink, other.error());
}

void testGgaIntervalsAndGate()
{
    cellular::NtripClient client;
    client.connect(false, false, 0U);
    client.opened(0U);
    static_cast<void>(client.receive(bytesOf("ICY 200 OK\r\n\r\n"), 1U));

    TEST_ASSERT_FALSE(client.ggaDue(1U, 0U, true));  // 0 = 不发
    TEST_ASSERT_FALSE(client.ggaDue(1U, 10U, true)); // 尚无门控后的 GGA
    client.noteGga(1000U);
    TEST_ASSERT_FALSE(client.ggaDue(1000U, 10U, false)); // 门控不放行
    TEST_ASSERT_FALSE(client.ggaDue(10999U, 10U, true));
    client.noteGga(10999U);
    TEST_ASSERT_TRUE(client.ggaDue(11000U, 10U, true));
    client.ggaSent(11000U);
    TEST_ASSERT_FALSE(client.ggaDue(60999U, 60U, true));
    client.noteGga(71000U);
    TEST_ASSERT_TRUE(client.ggaDue(71000U, 60U, true));
    // GGA 太旧（>5 s）不再重发。
    TEST_ASSERT_FALSE(client.ggaDue(77000U, 1U, true));
    client.noteGga(77000U);
    TEST_ASSERT_TRUE(client.ggaDue(77000U, 1U, true));
}

void testStateAndErrorNames()
{
    TEST_ASSERT_EQUAL_STRING("idle", cellular::ntripStateName(cellular::NtripState::kIdle));
    TEST_ASSERT_EQUAL_STRING("streaming",
                             cellular::ntripStateName(cellular::NtripState::kStreaming));
    TEST_ASSERT_EQUAL_STRING("auth", cellular::ntripErrorName(cellular::NtripError::kAuth));
    TEST_ASSERT_EQUAL_STRING("tls_handshake",
                             cellular::ntripErrorName(cellular::NtripError::kTlsHandshake));
}

/** @brief 覆盖定位质量白名单、短帧和错误字段。 */
void testValidGgaFix()
{
    for (auto text : {"$GPGGA,1,2,N,3,E,1,10", "$GNGGA,1,2,N,3,E,2,10", "$BDGGA,1,2,N,3,E,4,10",
                      "$GNGGA,1,2,N,3,E,5,10", "$GNGGA,1,2,N,3,E,9,10"}) {
        TEST_ASSERT_TRUE(cellular::hasValidGgaFix(bytesOf(text)));
    }
    for (auto text : {"", "$GNGGA,", "$GNGGA,,,,,,0,", "$GNGGA,,,,,,,", "$GNGGA,,,,,,12,",
                      "$GNGGA,,,,,,4", "$GNGGA,,,,,,6,", "$GNGGA,,,,,,x,", "$GNRMC,,,,,,1,",
                      "$G1GGA,,,,,,1,", "$GNGGA,*,,,,,4,"}) {
        TEST_ASSERT_FALSE(cellular::hasValidGgaFix(bytesOf(text)));
    }
}

} // namespace

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testLongCredentials);
    RUN_TEST(testPhoneLongCredentials);
    RUN_TEST(testChunkedBody);
    RUN_TEST(testChunkErrors);
    RUN_TEST(testChunkTable);
    RUN_TEST(testValidGgaFix);
    RUN_TEST(testExpireToleratesNewerCallbackClock);
    RUN_TEST(testRequestFormatAndBasicAuth);
    RUN_TEST(testRequestEmptyUserOmitsAuthorizationAndTableRequest);
    RUN_TEST(testRequestRejectsInvalidFields);
    RUN_TEST(testIcyStreamHeadersSplitAcrossChunks);
    RUN_TEST(testHttp200HeadersSplitAcrossChunks);
    RUN_TEST(testResponseErrors);
    RUN_TEST(testAuthFailureStopsRetryUntilConfigChange);
    RUN_TEST(testSourcetableSplitAndEndMarker);
    RUN_TEST(testSourcetableLimitsAndOverlongName);
    RUN_TEST(testTableReplacementPublishesOnlyOnEnd);
    RUN_TEST(testSilentRetry);
    RUN_TEST(testSilenceTimeoutAndLinkClose);
    RUN_TEST(testGgaIntervalsAndGate);
    RUN_TEST(testStateAndErrorNames);
    return UNITY_END();
}
