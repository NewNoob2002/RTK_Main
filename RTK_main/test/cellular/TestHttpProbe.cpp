// HttpProbe 黑盒测试：URL/前置校验、UFS 证书上传、SSL context 3、QHTTP GET/READ、失败清理与借用 CA 释放。

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "cellular/AtEngine.hpp"
#include "cellular/LinkFsm.hpp"
#include "modules/net/HttpProbe.hpp"
#include "unity.h"

namespace {

using app::http::Probe;
using app::http::State;
using app::http::Step;

constexpr std::string_view kUrl = "https://example.com/ca-probe";
constexpr size_t kUrlLen = kUrl.size();

// 与 AtEngine 默认 URC 前缀表合并后的前缀表（额外加入 +QMTRECV: 验证正文隔离）。
const std::array<std::string_view, 14> &urcTable()
{
    static const auto table = [] {
        std::array<std::string_view, 14> out{};
        size_t n = 0U;
        for (const auto prefix : cellular::kUrcPrefixes) {
            out[n++] = prefix;
        }
        for (const auto prefix : Probe::prefixes()) {
            out[n++] = prefix;
        }
        out[n++] = "+QMTRECV:";
        return out;
    }();
    return table;
}

struct CaState {
    int busy = 0; // 前 busy 次 acquire 返回 kBusy，负数表示一直忙。
    int acquires = 0;
    int releases = 0;
    bool held = false;
    app::ca::Result forced = app::ca::Result::kOk;
    std::string pem = "-----BEGIN CERTIFICATE-----\nMIIBtest-ca-body\n-----END CERTIFICATE-----\n";
};

CaState g_ca;

app::ca::Result acquireCa(uint32_t revision, std::span<const uint8_t> &pem) noexcept
{
    TEST_ASSERT_EQUAL_UINT32(7U, revision);
    TEST_ASSERT_FALSE(g_ca.held);
    ++g_ca.acquires;
    if (g_ca.forced != app::ca::Result::kOk) {
        return g_ca.forced;
    }
    if (g_ca.busy != 0) {
        if (g_ca.busy > 0) {
            --g_ca.busy;
        }
        return app::ca::Result::kBusy;
    }
    g_ca.held = true;
    pem = {reinterpret_cast<const uint8_t *>(g_ca.pem.data()), g_ca.pem.size()};
    return app::ca::Result::kOk;
}

void releaseCa() noexcept
{
    TEST_ASSERT_TRUE(g_ca.held);
    g_ca.held = false;
    ++g_ca.releases;
}

app::ca::Hash makeHash(uint8_t seed)
{
    app::ca::Hash hash{};
    for (size_t i = 0U; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(seed + i * 3U);
    }
    return hash;
}

app::http::CaSource makeSource(uint8_t seed = 0xA1U)
{
    app::http::CaSource source;
    source.acquire = &acquireCa;
    source.release = &releaseCa;
    source.revision = 7U;
    source.hash = makeHash(seed);
    source.size = static_cast<uint16_t>(g_ca.pem.size());
    source.state = app::ca::State::kValid;
    return source;
}

std::string hexPrefix(uint8_t seed = 0xA1U)
{
    const auto hex = app::ca::hexOf(makeHash(seed));
    return std::string{hex.data(), 16U};
}

std::string caPath(uint8_t seed = 0xA1U)
{
    return "UFS:http_" + hexPrefix(seed) + ".pem";
}

// 独立于被测实现的 Quectel 16 位 XOR 校验。
unsigned xorSum(const std::string &data)
{
    unsigned sum = 0U;
    for (size_t i = 0U; i < data.size(); ++i) {
        sum ^= static_cast<unsigned>(static_cast<uint8_t>(data[i])) << (i % 2U == 0U ? 8U : 0U);
    }
    return sum;
}

struct Modem {
    cellular::AtEngine at;
    Probe probe;
    alignas(4) std::array<uint8_t, Probe::kScratchBytes> scratch{};
    std::vector<std::string> wire;
    std::vector<std::string> foreignUrcs;
    uint32_t now = 1000U;
    bool ready = true;

    static bool write(void *ctx, std::span<const uint8_t> bytes) noexcept
    {
        auto &self = *static_cast<Modem *>(ctx);
        self.wire.emplace_back(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        return true;
    }

    static void urc(void *ctx, std::string_view line) noexcept
    {
        auto &self = *static_cast<Modem *>(ctx);
        if (!self.probe.onUrc(line, self.now)) {
            self.foreignUrcs.emplace_back(line);
        }
    }

    Modem()
    {
        g_ca = CaState{};
        cellular::AtPort port;
        port.ctx = this;
        port.write = &Modem::write;
        port.onUrc = &Modem::urc;
        port.urcPrefixes = std::span<const std::string_view>{urcTable()};
        at.bind(port);
        TEST_ASSERT_TRUE(probe.bindScratch(scratch));
        TEST_ASSERT_TRUE(probe.bindCa(makeSource()));
    }

    void tick(uint32_t dt = 10U)
    {
        now += dt;
        at.poll(now);
        probe.poll(at, now, ready);
    }

    void feed(std::string_view text)
    {
        at.feed({reinterpret_cast<const uint8_t *>(text.data()), text.size()}, now);
    }

    // 推进一次，要求恰好发出一条命令（含 CR）。
    void expect(const std::string &cmd)
    {
        const size_t before = wire.size();
        tick();
        TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(before + 1U),
                                 static_cast<uint32_t>(wire.size()));
        TEST_ASSERT_EQUAL_STRING((cmd + "\r").c_str(), wire.back().c_str());
    }

    void exchange(const std::string &cmd, std::string_view rsp = "\r\nOK\r\n")
    {
        expect(cmd);
        feed(rsp);
    }

    void tickUntilIdle(uint32_t limitMs)
    {
        for (uint32_t t = 0U; t < limitMs && probe.active(); t += 10U) {
            tick();
        }
    }

    std::string uploadResponse(unsigned checksum) const
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "\r\n+QFUPL: %zu,%04X\r\nOK\r\n", g_ca.pem.size(),
                      checksum);
        return buf;
    }

    // 未命中缓存的完整 UFS 上传。
    void uploadCa()
    {
        exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
        expect("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0");
        feed("\r\nCONNECT\r\n");
        TEST_ASSERT_EQUAL_STRING(g_ca.pem.c_str(), wire.back().c_str());
        TEST_ASSERT_EQUAL_INT(1, g_ca.releases == 0 ? 1 : 0); // 上传中仍借用
        feed(uploadResponse(xorSum(g_ca.pem)));
        TEST_ASSERT_EQUAL_INT(1, g_ca.releases);
    }

    void tlsConfig()
    {
        exchange("AT+QSSLCFG=\"sslversion\",3,3");
        exchange("AT+QSSLCFG=\"seclevel\",3,1");
        exchange("AT+QSSLCFG=\"cacert\",3,\"" + caPath() + "\"");
        exchange("AT+QSSLCFG=\"ignorelocaltime\",3,0");
        exchange("AT+QSSLCFG=\"ignorecertitem\",3,0");
        exchange("AT+QSSLCFG=\"sni\",3,1");
        exchange("AT+QSSLCFG=\"session_cache\",3,0");
        exchange("AT+QHTTPCFG=\"contextid\",1");
        exchange("AT+QHTTPCFG=\"sslctxid\",3");
        exchange("AT+QHTTPCFG=\"responseheader\",0");
    }

    void url()
    {
        expect("AT+QHTTPURL=" + std::to_string(kUrlLen) + ",10");
        feed("\r\nCONNECT\r\n");
        TEST_ASSERT_EQUAL_STRING(std::string{kUrl}.c_str(), wire.back().c_str());
        feed("\r\nOK\r\n");
    }

    // 从启动到 QHTTPGET 的 OK 已发出的完整前半程。
    void runToGet(bool readBody = false)
    {
        TEST_ASSERT_EQUAL_INT(0, probe.start(kUrl, now, true, readBody));
        uploadCa();
        tlsConfig();
        url();
        exchange("AT+QHTTPGET=30");
    }
};

void testUrlValidation()
{
    Modem m;
    const std::string tooLong = "https://" + std::string(185U, 'a'); // 193 B
    const std::string exact = "https://" + std::string(184U, 'a');   // 192 B
    const std::string bad[] = {"",
                               "http://example.com/",
                               "https://",
                               tooLong,
                               "https://exa\"mple.com",
                               "https://exa mple.com",
                               "https://exa\tmple.com",
                               "https://exa\x7f"
                               "mple.com",
                               "https://exa\\mple.com",
                               "https://exa;mple.com"};
    for (const auto &url : bad) {
        TEST_ASSERT_EQUAL_INT(app::http::kBadUrl, m.probe.start(url, m.now, true, false));
        const auto st = m.probe.status(m.now);
        TEST_ASSERT_EQUAL(State::kFailed, st.state);
        TEST_ASSERT_EQUAL_INT(app::http::kBadUrl, st.error);
        TEST_ASSERT_FALSE(m.probe.active());
    }
    TEST_ASSERT_EQUAL_INT(0, m.probe.start("https://a", m.now, true, false));
    m.probe.abort(m.now);
    m.tickUntilIdle(200U);
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(exact, m.now, true, false));
    TEST_ASSERT_TRUE(m.probe.active());
}

void testPreconditions()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(app::http::kNotReady, m.probe.start(kUrl, m.now, false, false));
    TEST_ASSERT_EQUAL_INT(app::http::kNotReady, m.probe.status(m.now).error);

    Probe none;
    TEST_ASSERT_EQUAL_INT(app::http::kNotReady,
                          none.start(kUrl, m.now, true, false)); // 未绑定暂存区
    alignas(4) std::array<uint8_t, Probe::kScratchBytes> noneMem{};
    TEST_ASSERT_TRUE(none.bindScratch(noneMem));
    TEST_ASSERT_EQUAL_INT(app::http::kNoCa, none.start(kUrl, m.now, true, false));
    auto empty = makeSource();
    empty.size = 0U;
    TEST_ASSERT_TRUE(none.bindCa(empty));
    TEST_ASSERT_EQUAL_INT(app::http::kNoCa, none.start(kUrl, m.now, true, false));
    auto unknown = makeSource();
    unknown.state = app::ca::State::kNone;
    TEST_ASSERT_TRUE(none.bindCa(unknown));
    TEST_ASSERT_EQUAL_INT(app::http::kNoCa, none.start(kUrl, m.now, true, false));
    auto expired = makeSource();
    expired.state = app::ca::State::kExpired;
    TEST_ASSERT_TRUE(none.bindCa(expired));
    TEST_ASSERT_EQUAL_INT(app::http::kCaExpired, none.start(kUrl, m.now, true, false));
    auto timeUnknown = makeSource();
    timeUnknown.state = app::ca::State::kTimeUnknown;
    TEST_ASSERT_TRUE(none.bindCa(timeUnknown));
    TEST_ASSERT_EQUAL_INT(0, none.start(kUrl, m.now, true, false));

    // 在途时再次 start 返回 busy，且不破坏在途探测。
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.expect("AT+QFLST=\"" + caPath() + "\"");
    TEST_ASSERT_EQUAL_INT(app::http::kBusy, m.probe.start(kUrl, m.now, true, false));
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kRunning, st.state);
    TEST_ASSERT_EQUAL_INT(0, st.error);
    TEST_ASSERT_EQUAL(Step::kCaList, st.step);
}

void testHappyPath()
{
    Modem m;
    m.runToGet();
    TEST_ASSERT_TRUE(m.probe.active());
    // OK 与 URC 同批到达，URC 不能被丢失。
    m.feed("\r\n+QHTTPGET: 0,200,15\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_EQUAL(Step::kDone, st.step);
    TEST_ASSERT_EQUAL_INT(0, st.error);
    TEST_ASSERT_EQUAL_UINT32(200U, st.httpCode);
    TEST_ASSERT_EQUAL_UINT32(15U, st.contentLen);
    TEST_ASSERT_EQUAL_STRING(hexPrefix().c_str(), st.caHashPrefix.data());
    TEST_ASSERT_EQUAL_STRING("", st.bodyPreview.data());
    TEST_ASSERT_TRUE(st.elapsedMs > 0U);
    TEST_ASSERT_EQUAL_INT(1, g_ca.acquires);
    TEST_ASSERT_EQUAL_INT(1, g_ca.releases);
    TEST_ASSERT_FALSE(g_ca.held);
    TEST_ASSERT_FALSE(m.probe.active());
    // 成功后不发清理命令；可立即重新探测。
    TEST_ASSERT_EQUAL_STRING("AT+QHTTPGET=30\r", m.wire.back().c_str());
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
}

void testUfsCacheHitSkipsUpload()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+QFLST: \"" + caPath() + "\"," +
                                                    std::to_string(g_ca.pem.size()) +
                                                    "\r\n\r\nOK\r\n");
    m.expect("AT+QSSLCFG=\"sslversion\",3,3");
    TEST_ASSERT_EQUAL_INT(0, g_ca.acquires);
    TEST_ASSERT_EQUAL(Step::kTlsVersion, m.probe.status(m.now).step);
}

void testUfsSizeMismatchDeletesFirst()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+QFLST: \"" + caPath() + "\"," +
                                                    std::to_string(g_ca.pem.size() + 5U) +
                                                    "\r\n\r\nOK\r\n");
    m.exchange("AT+QFDEL=\"" + caPath() + "\"");
    m.expect("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0");
    TEST_ASSERT_EQUAL_INT(1, g_ca.acquires);
}

void testChecksumMismatchReleasesImmediately()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    m.expect("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0");
    m.feed("\r\nCONNECT\r\n");
    TEST_ASSERT_TRUE(g_ca.held);
    m.feed(m.uploadResponse(xorSum(g_ca.pem) ^ 1U));
    TEST_ASSERT_EQUAL_INT(1, g_ca.releases);
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL(Step::kCaUpload, st.step);
    TEST_ASSERT_EQUAL_INT(app::http::kCaMismatch, st.error);
    // 尚未触及 HTTP，不需要 QHTTPSTOP。
    TEST_ASSERT_EQUAL_STRING(g_ca.pem.c_str(), m.wire.back().c_str());
}

void testCaBusyBackoffThenSuccess()
{
    Modem m;
    g_ca.busy = 3;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    for (int i = 0; i < 200 && m.wire.back().rfind("AT+QFUPL", 0) != 0; ++i) {
        m.tick();
    }
    TEST_ASSERT_EQUAL_INT(4, g_ca.acquires);
    TEST_ASSERT_EQUAL_STRING(
        ("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0\r").c_str(),
        m.wire.back().c_str());
}

void testCaBusyTimeout()
{
    Modem m;
    g_ca.busy = -1;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    m.tickUntilIdle(5000U);
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL_INT(app::http::kCaBusy, st.error);
    TEST_ASSERT_EQUAL(Step::kCaUpload, st.step);
    TEST_ASSERT_EQUAL_INT(0, g_ca.releases);
    TEST_ASSERT_TRUE(g_ca.acquires >= 15 && g_ca.acquires <= 17);
}

void testCaAcquireStorageError()
{
    Modem m;
    g_ca.forced = app::ca::Result::kStorage;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    m.tickUntilIdle(100U);
    TEST_ASSERT_EQUAL_INT(app::http::kCaStorage, m.probe.status(m.now).error);
    TEST_ASSERT_EQUAL(State::kFailed, m.probe.status(m.now).state);
}

void testTlsHandshakeFailureStopsHttp()
{
    const int32_t codes[] = {732, 719};
    for (const int32_t code : codes) {
        Modem m;
        m.runToGet();
        m.feed("\r\n+QHTTPGET: " + std::to_string(code) + "\r\n");
        m.expect("AT+QHTTPSTOP");
        TEST_ASSERT_TRUE(m.probe.active());
        m.feed("\r\nOK\r\n");
        m.tick();
        const auto st = m.probe.status(m.now);
        TEST_ASSERT_EQUAL(State::kFailed, st.state);
        TEST_ASSERT_EQUAL(Step::kGet, st.step);
        TEST_ASSERT_EQUAL_INT(code, st.error);
        TEST_ASSERT_EQUAL_UINT32(0U, st.httpCode);
        TEST_ASSERT_FALSE(m.probe.active());
        TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    }
}

void testReadBodyPreview()
{
    Modem m;
    m.runToGet(true);
    m.feed("\r\n+QHTTPGET: 0,200,24\r\n");
    m.expect("AT+QHTTPREAD=10");
    m.feed("\r\nCONNECT\r\nhello world\r\nsecond line\r\n\r\nOK\r\n\r\n+QHTTPREAD: 0\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_EQUAL_UINT32(24U, st.contentLen);
    TEST_ASSERT_EQUAL_STRING("hello world\nsecond line", st.bodyPreview.data());
}

void testReadBodyTruncated()
{
    Modem m;
    m.runToGet(true);
    const std::string longLine(100U, 'x');
    const std::string body = longLine + "\r\n" + longLine + "\r\n" + std::string(96U, 'y');
    m.feed("\r\n+QHTTPGET: 0,200," + std::to_string(body.size()) + "\r\n");
    m.expect("AT+QHTTPREAD=10");
    m.feed("\r\nCONNECT\r\n" + body + "\r\nOK\r\n\r\n+QHTTPREAD: 0\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_EQUAL_UINT32(64U,
                             static_cast<uint32_t>(std::string_view{st.bodyPreview.data()}.size()));
    TEST_ASSERT_EQUAL_STRING(std::string(64U, 'x').c_str(), st.bodyPreview.data());
    TEST_ASSERT_EQUAL('\0', st.bodyPreview.back());
}

void testReadBodyIgnoresOkAndUrc()
{
    Modem m;
    m.runToGet(true);
    const std::string body = "top\r\nOK\r\n+QMTRECV: 2,0\r\nRDY\r\n+QHTTPREAD: 0\r\nend";
    m.feed("\r\n+QHTTPGET: 0,200," + std::to_string(body.size()) + "\r\n");
    m.expect("AT+QHTTPREAD=10");
    m.feed("\r\nCONNECT\r\n" + body + "\r\nOK\r\n\r\n+QHTTPREAD: 0\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_TRUE(m.foreignUrcs.empty());
    TEST_ASSERT_EQUAL_STRING("top\nOK\n+QMTRECV: 2,0\nRDY\n+QHTTPREAD: 0\nend",
                             st.bodyPreview.data());
}

void testReadSlowBodyWithin12sBudget()
{
    Modem m;
    m.runToGet(true);
    const std::string body = "slow-body";
    m.feed("\r\n+QHTTPGET: 0,200," + std::to_string(body.size()) + "\r\n");
    m.expect("AT+QHTTPREAD=10");
    m.feed("\r\nCONNECT\r\n");
    m.tick(5000U); // 超过旧版 2 s 命令超时，仍在 12 s 读取预算内。
    m.feed(body + "\r\nOK\r\n\r\n+QHTTPREAD: 0\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_EQUAL_STRING("slow-body", st.bodyPreview.data());
}

void testStaleUrcIgnoredBeforeGetOk()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+QFLST: \"" + caPath() + "\"," +
                                                    std::to_string(g_ca.pem.size()) + "\r\nOK\r\n");
    m.exchange("AT+QSSLCFG=\"sslversion\",3,3");
    m.exchange("AT+QSSLCFG=\"seclevel\",3,1");
    m.exchange("AT+QSSLCFG=\"cacert\",3,\"" + caPath() + "\"");
    m.exchange("AT+QSSLCFG=\"ignorelocaltime\",3,0");
    m.exchange("AT+QSSLCFG=\"ignorecertitem\",3,0");
    m.exchange("AT+QSSLCFG=\"sni\",3,1");
    m.exchange("AT+QSSLCFG=\"session_cache\",3,0");
    m.exchange("AT+QHTTPCFG=\"contextid\",1");
    m.exchange("AT+QHTTPCFG=\"sslctxid\",3");
    m.exchange("AT+QHTTPCFG=\"responseheader\",0");
    m.expect("AT+QHTTPURL=" + std::to_string(kUrlLen) + ",10");
    m.feed("\r\nCONNECT\r\n");
    m.feed("\r\nOK\r\n");
    m.expect("AT+QHTTPGET=30");
    // AT+QHTTPGET=30 尚未返回 OK 时收到上一轮迟到的 +QHTTPGET URC，必须忽略。
    m.feed("\r\n+QHTTPGET: 0,200,99\r\n");
    m.feed("\r\nOK\r\n");
    m.tick();
    TEST_ASSERT_TRUE(m.probe.active());
    TEST_ASSERT_EQUAL_UINT32(0U, m.probe.status(m.now).httpCode);
    // 真实本轮结果到达后正常结算。
    m.feed("\r\n+QHTTPGET: 0,204,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL(State::kOk, m.probe.status(m.now).state);
    TEST_ASSERT_EQUAL_UINT32(204U, m.probe.status(m.now).httpCode);
}

void testReadSkippedWhenEmptyBody()
{
    Modem m;
    m.runToGet(true);
    m.feed("\r\n+QHTTPGET: 0,204,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL(State::kOk, m.probe.status(m.now).state);
    TEST_ASSERT_EQUAL_STRING("AT+QHTTPGET=30\r", m.wire.back().c_str());
}

void testReadErrorStopsHttp()
{
    Modem m;
    m.runToGet(true);
    m.feed("\r\n+QHTTPGET: 0,200,3\r\n");
    m.expect("AT+QHTTPREAD=10");
    m.feed("\r\nCONNECT\r\nabc\r\nOK\r\n\r\n+QHTTPREAD: 703\r\n");
    m.expect("AT+QHTTPSTOP");
    m.feed("\r\nOK\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL(Step::kRead, st.step);
    TEST_ASSERT_EQUAL_INT(703, st.error);
    TEST_ASSERT_EQUAL_UINT32(200U, st.httpCode);
}

void testAbortDuringUploadDefersRelease()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    m.expect("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0");
    m.feed("\r\nCONNECT\r\n");
    m.probe.abort(m.now);
    // PEM 仍可能被 AT 引擎使用，AT 结束前不得归还。
    TEST_ASSERT_TRUE(g_ca.held);
    m.feed(m.uploadResponse(xorSum(g_ca.pem)));
    TEST_ASSERT_EQUAL_INT(1, g_ca.releases);
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL_INT(app::http::kAborted, st.error);
    TEST_ASSERT_EQUAL(Step::kCaUpload, st.step);
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
}

void testAbortWhileWaitingSendsStop()
{
    Modem m;
    m.runToGet();
    m.probe.abort(m.now);
    m.expect("AT+QHTTPSTOP");
    m.feed("\r\nOK\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL_INT(app::http::kAborted, st.error);
    TEST_ASSERT_EQUAL(Step::kGet, st.step);
    TEST_ASSERT_EQUAL_INT(1, g_ca.releases);
    // 迟到的 URC 不会污染下一轮探测。
    m.feed("\r\n+QHTTPGET: 0,200,1\r\n");
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    TEST_ASSERT_EQUAL_UINT32(0U, m.probe.status(m.now).httpCode);
}

void testLinkLossReleasesWithoutStop()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    m.expect("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0");
    m.feed("\r\nCONNECT\r\n");
    m.ready = false;
    m.tick();
    TEST_ASSERT_TRUE(g_ca.held);
    m.at.reset(m.now); // 链路层复位 AT 引擎，在途命令以 kAborted 结束。
    TEST_ASSERT_EQUAL_INT(1, g_ca.releases);
    const size_t sent = m.wire.size();
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL_INT(app::http::kLinkLost, st.error);
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(sent), static_cast<uint32_t>(m.wire.size()));
    m.ready = true;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
}

void testLinkLossAfterHttpSkipsStop()
{
    Modem m;
    m.runToGet();
    m.ready = false;
    const size_t sent = m.wire.size();
    m.tick();
    TEST_ASSERT_EQUAL(State::kFailed, m.probe.status(m.now).state);
    TEST_ASSERT_EQUAL_INT(app::http::kLinkLost, m.probe.status(m.now).error);
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(sent), static_cast<uint32_t>(m.wire.size()));
}

void testResultTimeoutSendsStop()
{
    Modem m;
    m.runToGet();
    for (uint32_t t = 0U; t < 34000U; t += 10U) {
        m.tick();
    }
    TEST_ASSERT_TRUE(m.probe.active());
    TEST_ASSERT_EQUAL_STRING("AT+QHTTPGET=30\r", m.wire.back().c_str());
    for (uint32_t t = 0U; t < 2000U && m.wire.back() == "AT+QHTTPGET=30\r"; t += 10U) {
        m.tick();
    }
    TEST_ASSERT_EQUAL_STRING("AT+QHTTPSTOP\r", m.wire.back().c_str());
    m.feed("\r\nOK\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL_INT(app::http::kResultTimeout, st.error);
    TEST_ASSERT_EQUAL(Step::kGet, st.step);
}

void testAtErrorAndTimeoutRecovery()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+CME ERROR: 405\r\n");
    m.expect("AT+QFUPL=\"" + caPath() + "\"," + std::to_string(g_ca.pem.size()) + ",3,0");
    m.feed("\r\nCONNECT\r\n");
    m.feed(m.uploadResponse(xorSum(g_ca.pem)));
    m.exchange("AT+QSSLCFG=\"sslversion\",3,3", "\r\nERROR\r\n");
    m.tick();
    auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL(Step::kTlsVersion, st.step);
    TEST_ASSERT_EQUAL_INT(app::http::kAtFailed, st.error);
    TEST_ASSERT_EQUAL_STRING("AT+QSSLCFG=\"sslversion\",3,3\r", m.wire.back().c_str());

    // AT 无应答超时，随后可重新探测。
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.exchange("AT+QFLST=\"" + caPath() + "\"", "\r\n+QFLST: \"" + caPath() + "\"," +
                                                    std::to_string(g_ca.pem.size()) +
                                                    "\r\n\r\nOK\r\n");
    m.expect("AT+QSSLCFG=\"sslversion\",3,3");
    m.tickUntilIdle(2000U);
    st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL_INT(app::http::kAtTimeout, st.error);
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
}

void testUrlStepErrorStopsHttp()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    m.uploadCa();
    m.tlsConfig();
    m.expect("AT+QHTTPURL=" + std::to_string(kUrlLen) + ",10");
    m.feed("\r\n+CME ERROR: 3002\r\n");
    m.expect("AT+QHTTPSTOP");
    m.feed("\r\nERROR\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kFailed, st.state);
    TEST_ASSERT_EQUAL(Step::kUrl, st.step);
    TEST_ASSERT_EQUAL_INT(3002, st.error); // QHTTPSTOP 的失败不覆盖原因
}

void testBindCaWhileActiveIsRejected()
{
    Modem m;
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    // 在途探测持有 CA 借用，重绑定必须被拒绝，且不改变其摘要。
    TEST_ASSERT_FALSE(m.probe.bindCa(makeSource(0x22U)));
    TEST_ASSERT_EQUAL_STRING(hexPrefix().c_str(), m.probe.status(m.now).caHashPrefix.data());
    m.expect("AT+QFLST=\"" + caPath() + "\"");
    m.probe.abort(m.now);
    m.feed("\r\nOK\r\n");
    m.tick();
    TEST_ASSERT_FALSE(m.probe.active());
    TEST_ASSERT_TRUE(m.probe.bindCa(makeSource(0x22U)));
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false));
    TEST_ASSERT_EQUAL_STRING(hexPrefix(0x22U).c_str(), m.probe.status(m.now).caHashPrefix.data());
    m.expect("AT+QFLST=\"" + caPath(0x22U) + "\"");
}

void testNames()
{
    const auto prefixes = Probe::prefixes();
    TEST_ASSERT_EQUAL_UINT32(2U, static_cast<uint32_t>(prefixes.size()));
    TEST_ASSERT_EQUAL_STRING("+QHTTPGET:", std::string{prefixes[0]}.c_str());
    TEST_ASSERT_EQUAL_STRING("+QHTTPREAD:", std::string{prefixes[1]}.c_str());
    TEST_ASSERT_EQUAL_STRING("get", Probe::stepName(Step::kGet));
    TEST_ASSERT_EQUAL_STRING("tls_session_cache", Probe::stepName(Step::kTlsSessionCache));
    TEST_ASSERT_EQUAL_STRING("ca_expired", Probe::errorName(app::http::kCaExpired));
    TEST_ASSERT_EQUAL_STRING("ok", Probe::errorName(0));
    TEST_ASSERT_EQUAL_STRING("module_error", Probe::errorName(732));
    TEST_ASSERT_EQUAL_STRING("unknown", Probe::errorName(-999));
}

void testPlainHttpMode()
{
    Modem m;
    auto src = makeSource();
    src.state = app::ca::State::kNone;
    src.size = 0U;
    TEST_ASSERT_TRUE(m.probe.bindCa(src));
    constexpr std::string_view kPlainUrl = "http://example.com:8080/";
    TEST_ASSERT_EQUAL_INT(app::http::kBadUrl,
                          m.probe.start(kUrl, m.now, true, false, false, false));
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kPlainUrl, m.now, true, false, false, false));
    m.exchange("AT+QHTTPCFG=\"contextid\",1");
    m.exchange("AT+QHTTPCFG=\"responseheader\",0");
    m.expect("AT+QHTTPURL=" + std::to_string(kPlainUrl.size()) + ",10");
    m.feed("\r\nCONNECT\r\n");
    m.feed("\r\nOK\r\n");
    m.exchange("AT+QHTTPGET=30");
    m.feed("\r\n+QHTTPGET: 0,200,12\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_FALSE(st.tls);
    TEST_ASSERT_FALSE(st.useCa);
    TEST_ASSERT_EQUAL_UINT32(200U, st.httpCode);
    TEST_ASSERT_EQUAL_INT(0, g_ca.acquires);
}

void testTlsWithoutCaMode()
{
    Modem m;
    auto src = makeSource();
    src.state = app::ca::State::kNone;
    src.size = 0U;
    TEST_ASSERT_TRUE(m.probe.bindCa(src));
    TEST_ASSERT_EQUAL_INT(0, m.probe.start(kUrl, m.now, true, false, true, false));
    m.exchange("AT+QSSLCFG=\"sslversion\",3,3");
    m.exchange("AT+QSSLCFG=\"seclevel\",3,0");
    m.exchange("AT+QSSLCFG=\"sni\",3,1");
    m.exchange("AT+QSSLCFG=\"session_cache\",3,0");
    m.exchange("AT+QHTTPCFG=\"contextid\",1");
    m.exchange("AT+QHTTPCFG=\"sslctxid\",3");
    m.exchange("AT+QHTTPCFG=\"responseheader\",0");
    m.expect("AT+QHTTPURL=" + std::to_string(kUrlLen) + ",10");
    m.feed("\r\nCONNECT\r\n");
    m.feed("\r\nOK\r\n");
    m.exchange("AT+QHTTPGET=30");
    m.feed("\r\n+QHTTPGET: 0,200,5\r\n");
    m.tick();
    const auto st = m.probe.status(m.now);
    TEST_ASSERT_EQUAL(State::kOk, st.state);
    TEST_ASSERT_TRUE(st.tls);
    TEST_ASSERT_FALSE(st.useCa);
    TEST_ASSERT_EQUAL_UINT32(200U, st.httpCode);
    TEST_ASSERT_EQUAL_INT(0, g_ca.acquires);
}

void testPhoneStatusMapping()
{
    using namespace app::http;
    const auto check = [](const Status &st, bool netEnabled, bool netReady, uint8_t tlsState,
                          uint8_t connState, uint8_t connError, uint16_t httpCode) {
        const auto out = phoneStatus(st, netEnabled, netReady);
        TEST_ASSERT_EQUAL_UINT8(tlsState, out.tlsState);
        TEST_ASSERT_EQUAL_UINT8(connState, out.connState);
        TEST_ASSERT_EQUAL_UINT8(connError, out.connError);
        TEST_ASSERT_EQUAL_UINT16(httpCode, out.httpCode);
    };
    check(Status{}, false, false, kPhoneTlsIdle, kPhoneConnIdle, kPhoneErrNone, 0U);
    check(Status{}, true, false, kPhoneTlsIdle, kPhoneConnWaitNet, kPhoneErrNone, 0U);
    check(Status{}, true, true, kPhoneTlsIdle, kPhoneConnIdle, kPhoneErrNone, 0U);
    check(Status{.state = State::kRunning, .step = Step::kGet, .tls = true}, true, true,
          kPhoneTlsHandshaking, kPhoneConnRunning, kPhoneErrNone, 0U);
    check(Status{.state = State::kRunning, .step = Step::kRead, .httpCode = 200U, .tls = true},
          true, true, kPhoneTlsConnected, kPhoneConnRunning, kPhoneErrNone, 200U);
    check(Status{.state = State::kRunning, .step = Step::kStop, .tls = true}, true, true,
          kPhoneTlsIdle, kPhoneConnClosing, kPhoneErrNone, 0U);
    check(Status{.state = State::kOk, .httpCode = 200U, .tls = true}, true, true,
          kPhoneTlsConnected, kPhoneConnOk, kPhoneErrNone, 200U);
    check(Status{.state = State::kOk, .httpCode = 200U, .tls = false}, true, true, kPhoneTlsIdle,
          kPhoneConnOk, kPhoneErrNone, 200U);
    check(Status{.state = State::kOk, .httpCode = 401U, .tls = true}, true, true,
          kPhoneTlsConnected, kPhoneConnFailed, kPhoneErrAuth, 401U);
    check(Status{.state = State::kOk, .httpCode = 404U, .tls = true}, true, true,
          kPhoneTlsConnected, kPhoneConnFailed, kPhoneErrRejected, 404U);
    check(Status{.state = State::kOk, .httpCode = 502U, .tls = true}, true, true,
          kPhoneTlsConnected, kPhoneConnFailed, kPhoneErrServer, 502U);
    check(Status{.state = State::kFailed, .step = Step::kIdle, .error = kNotReady, .tls = true},
          true, false, kPhoneTlsIdle, kPhoneConnWaitNet, kPhoneErrNet, 0U);
    check(Status{.state = State::kFailed, .step = Step::kIdle, .error = kNoCa, .tls = true}, true,
          true, kPhoneTlsFailed, kPhoneConnFailed, kPhoneErrNoCa, 0U);
    check(Status{.state = State::kFailed, .step = Step::kIdle, .error = kBadUrl, .tls = true}, true,
          true, kPhoneTlsIdle, kPhoneConnFailed, kPhoneErrBadConfig, 0U);
    check(Status{.state = State::kFailed, .step = Step::kGet, .error = 732, .tls = true}, true,
          true, kPhoneTlsFailed, kPhoneConnFailed, kPhoneErrLinkOrTls, 0U);
    check(Status{.state = State::kFailed, .step = Step::kGet, .error = kResultTimeout, .tls = true},
          true, true, kPhoneTlsIdle, kPhoneConnFailed, kPhoneErrTimeout, 0U);
    check(Status{.state = State::kFailed, .step = Step::kGet, .error = kAborted, .tls = true}, true,
          true, kPhoneTlsIdle, kPhoneConnFailed, kPhoneErrBusyOrAborted, 0U);
    check(Status{.state = State::kFailed,
                 .step = Step::kRead,
                 .error = 703,
                 .httpCode = 200U,
                 .tls = true},
          true, true, kPhoneTlsConnected, kPhoneConnFailed, kPhoneErrBusyOrAborted, 200U);
}

} // namespace

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

/** @brief 运行 HttpProbe 用例。 @retval Unity 状态。 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testUrlValidation);
    RUN_TEST(testPreconditions);
    RUN_TEST(testHappyPath);
    RUN_TEST(testUfsCacheHitSkipsUpload);
    RUN_TEST(testUfsSizeMismatchDeletesFirst);
    RUN_TEST(testChecksumMismatchReleasesImmediately);
    RUN_TEST(testCaBusyBackoffThenSuccess);
    RUN_TEST(testCaBusyTimeout);
    RUN_TEST(testCaAcquireStorageError);
    RUN_TEST(testTlsHandshakeFailureStopsHttp);
    RUN_TEST(testReadBodyPreview);
    RUN_TEST(testReadBodyTruncated);
    RUN_TEST(testReadBodyIgnoresOkAndUrc);
    RUN_TEST(testReadSlowBodyWithin12sBudget);
    RUN_TEST(testStaleUrcIgnoredBeforeGetOk);
    RUN_TEST(testReadSkippedWhenEmptyBody);
    RUN_TEST(testReadErrorStopsHttp);
    RUN_TEST(testAbortDuringUploadDefersRelease);
    RUN_TEST(testAbortWhileWaitingSendsStop);
    RUN_TEST(testLinkLossReleasesWithoutStop);
    RUN_TEST(testLinkLossAfterHttpSkipsStop);
    RUN_TEST(testResultTimeoutSendsStop);
    RUN_TEST(testAtErrorAndTimeoutRecovery);
    RUN_TEST(testUrlStepErrorStopsHttp);
    RUN_TEST(testBindCaWhileActiveIsRejected);
    RUN_TEST(testNames);
    RUN_TEST(testPlainHttpMode);
    RUN_TEST(testTlsWithoutCaMode);
    RUN_TEST(testPhoneStatusMapping);
    return UNITY_END();
}
