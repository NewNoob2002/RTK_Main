#include "modules/web/WebAuthLogic.hpp"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <limits>
#include <string>

namespace {
using namespace app::web_auth;

/** @brief 检查固定长度比较、hex 编解码、多 Cookie 和畸形 Cookie。 */
void testCookie()
{
    Token token{};
    token.front() = 0x01U;
    token.back() = 0xfbU;
    const auto hex = encodeToken(token);
    const std::string_view text{hex.data()};
    assert(text == "010000000000000000000000000000fb");
    Token decoded{};
    assert(decodeToken(text, decoded) && decoded == token);
    assert(constantTimeEqual(std::as_bytes(std::span{token}), std::as_bytes(std::span{decoded})));
    decoded.back() ^= 1U;
    assert(!constantTimeEqual(std::as_bytes(std::span{token}), std::as_bytes(std::span{decoded})));
    assert(!constantTimeEqual(std::as_bytes(std::span{token}).first(1U),
                              std::as_bytes(std::span{decoded})));
    assert(extractCookie("a=b;\t rtk_sid = \"" + std::string{text} + "\" ;foo=1", kCookieName) ==
           text);
    const std::string prefix = "rtk_sid=";
    assert(extractCookie(prefix + std::string{text}, kCookieName) == text);
    assert(extractCookie("x" + prefix + std::string{text}, kCookieName).empty());
    assert(
        extractCookie(prefix + std::string{text} + "; " + prefix + std::string{text}, kCookieName)
            .empty());
    assert(extractCookie("rtk_sid; " + prefix + std::string{text}, kCookieName).empty());
    assert(extractCookie(prefix + std::string{text.substr(1U)}, kCookieName).empty());
    assert(extractCookie(prefix + "\"" + std::string{text}, kCookieName).empty());
    assert(extractCookie(prefix + std::string{text} + "x", kCookieName).empty());
    assert(!decodeToken("010000000000000000000000000000fx", decoded));
    assert(!decodeToken("010000000000000000000000000000FB", decoded));
}

/** @brief 检查满表、同时间的 LRU、触摸、回绕、轮换和显式吊销。 */
void testSessions()
{
    constexpr uint32_t idle = 100U;
    constexpr uint32_t now = std::numeric_limits<uint32_t>::max() - 50U;
    SessionTable sessions;
    std::array<Token, kSessionCapacity + 2U> tokens{};
    std::array<SessionId, kSessionCapacity> ids{};
    for (size_t i = 0U; i < tokens.size(); ++i) {
        // 测例只有六个 token。
        tokens[i].front() = static_cast<uint8_t>(i);
    }
    for (size_t i = 0U; i < ids.size(); ++i) {
        const auto created = sessions.create(tokens[i], now, idle);
        ids[i] = created.id;
        assert(ids[i] != 0U && created.revoked.front() == 0U);
    }
    assert(sessions.create(tokens.front(), now, idle).id == 0U);
    assert(sessions.verify(tokens.front(), now, idle) == ids.front());
    const auto next = sessions.create(tokens[4U], now, idle);
    assert(next.id != 0U && next.revoked.front() == ids[1U]);
    assert(sessions.verify(tokens[1U], now, idle) == 0U);
    assert(sessions.valid(ids.front(), 48U, idle));
    assert(!sessions.valid(ids.front(), 49U, idle));
    assert(sessions.touch(ids[2U], 30U, idle));
    assert(sessions.verify(tokens[2U], 50U, idle) == ids[2U]);
    sessions.invalidate(next.id);
    assert(!sessions.valid(next.id, 50U, idle));
    const auto revoked = sessions.invalidateOthers(ids[2U]);
    assert(std::ranges::find(revoked, ids[3U]) != revoked.end());
    assert(std::ranges::find(revoked, ids[2U]) == revoked.end());
    sessions.rotate(ids[2U], tokens.back(), 51U);
    assert(sessions.verify(tokens[2U], 52U, idle) == 0U);
    assert(sessions.verify(tokens.back(), 52U, idle) == ids[2U]);
    sessions.clear();
    assert(!sessions.touch(ids[2U], 52U, idle));

    const auto expired = sessions.create(tokens.front(), now, idle);
    const auto replacement = sessions.create(tokens[1U], 49U, idle);
    assert(replacement.revoked.front() == expired.id);
}

/** @brief 检查五次失败、30 秒锁定、向上取整、回绕及锁定后计数复位。 */
void testThrottle()
{
    constexpr auto now = std::numeric_limits<uint32_t>::max() - 999U;
    AuthThrottle throttle;
    for (uint32_t i = 1U; i <= AuthThrottle::kMaxFailures; ++i) {
        assert(throttle.failure(now) == AuthThrottle::kMaxFailures - i);
    }
    assert(throttle.retryAfterSeconds(now) == 30U);
    assert(throttle.retryAfterSeconds(0U) == 29U);
    assert(throttle.failure(20000U) == 0U);
    assert(throttle.retryAfterSeconds(28999U) == 1U);
    assert(throttle.retryAfterSeconds(29000U) == 0U);
    assert(throttle.failure(29000U) == 4U);
    throttle.clear();
    assert(throttle.failure(29000U) == 4U);
}

/** @brief 检查按来源 IP 与请求类别独立计数、表满淘汰、回绕解锁及未知对端槽。 */
void testPeerThrottle()
{
    constexpr auto kLogin = RequestKind::kLogin;
    constexpr auto kPassword = RequestKind::kPassword;
    constexpr PeerAddr kA = 0x0200A8C0U;
    constexpr PeerAddr kB = 0x0300A8C0U;
    const auto lock = [](PeerThrottle &table, PeerAddr peer, RequestKind kind, uint32_t now) {
        for (uint32_t i = 1U; i <= AuthThrottle::kMaxFailures; ++i) {
            assert(table.failure(peer, kind, now) == AuthThrottle::kMaxFailures - i);
        }
        assert(table.retryAfterSeconds(peer, kind, now) == 30U);
    };

    // 一个 IP 被锁时，另一 IP 与同 IP 的改密维度都不受影响。
    PeerThrottle table;
    constexpr auto wrapNow = std::numeric_limits<uint32_t>::max() - 999U;
    lock(table, kA, kLogin, wrapNow);
    assert(table.retryAfterSeconds(kB, kLogin, wrapNow) == 0U);
    assert(table.failure(kB, kLogin, wrapNow) == 4U);
    assert(table.retryAfterSeconds(kA, kPassword, wrapNow) == 0U);
    assert(table.failure(kA, kPassword, wrapNow) == 4U);
    // 时间回绕后按差值到期解锁。
    assert(table.retryAfterSeconds(kA, kLogin, 28999U) == 1U);
    assert(table.retryAfterSeconds(kA, kLogin, 29000U) == 0U);
    assert(table.failure(kA, kLogin, 29000U) == 4U);
    // 成功只清零对应维度。
    table.clear(kA, kLogin);
    assert(table.failure(kA, kLogin, 29000U) == 4U);
    assert(table.failure(kA, kPassword, 29000U) == 3U);

    // 未知对端共用一个槽，仍然锁定，且不占用 IP 表项。
    table.clear();
    lock(table, kUnknownPeer, kLogin, 100U);
    assert(table.failure(kUnknownPeer, kLogin, 100U) == 0U);
    assert(table.retryAfterSeconds(kA, kLogin, 100U) == 0U);
    table.clear(kUnknownPeer, kLogin);
    assert(table.retryAfterSeconds(kUnknownPeer, kLogin, 100U) == 0U);

    // 8 项全部锁定时，第 9 个 IP 淘汰最久未活动项，被淘汰 IP 计数不再保留。
    table.clear();
    for (PeerAddr peer = 1U; peer <= kThrottlePeers; ++peer) {
        lock(table, peer, kLogin, 1000U + peer);
    }
    lock(table, kUnknownPeer, kLogin, 1000U);
    assert(table.failure(100U, kLogin, 2000U) == 4U);
    assert(table.retryAfterSeconds(1U, kLogin, 2000U) == 0U);
    assert(table.failure(1U, kLogin, 2000U) == 4U); // 重新占位，从完整次数开始。
    assert(table.retryAfterSeconds(3U, kLogin, 2000U) != 0U);
    assert(table.retryAfterSeconds(kUnknownPeer, kLogin, 2000U) != 0U);

    // 已清零或锁定已到期的项优先于更久未活动但仍有失败计数的项被淘汰。
    table.clear();
    for (PeerAddr peer = 1U; peer <= kThrottlePeers; ++peer) {
        static_cast<void>(table.failure(peer, kLogin, 1000U + peer));
    }
    table.clear(5U, kLogin);
    assert(table.failure(100U, kLogin, 2000U) == 4U);
    assert(table.failure(1U, kLogin, 2000U) == 3U);
    assert(table.failure(5U, kLogin, 2000U) == 4U);
}

/** @brief 检查固定记录往返、字节顺序及损坏字段拒绝。 */
void testRecord()
{
    Credential input{};
    constexpr char user[] = "asm-user";
    std::ranges::copy(user, input.user.begin());
    input.salt.fill(0x5aU);
    input.hash.fill(0xa5U);
    const auto bytes = serialize(input);
    static_assert(bytes.size() == 88U);
    assert(bytes[0] == 1U && bytes[2] == 88U && bytes[3] == 0U && bytes[4] == 8U);
    assert(bytes[85U] == 0U && bytes[86U] == 0x10U);
    Credential decoded{};
    assert(deserialize(bytes, decoded));
    assert(decoded.user == input.user && decoded.salt == input.salt && decoded.hash == input.hash);
    assert(decoded.iterations == input.iterations);
    assert(!deserialize(std::span{bytes}.first(87U), decoded));
    for (const size_t at : {0U, 1U, 2U, 3U, 4U, 5U, 14U, 36U, 86U}) {
        auto corrupt = bytes;
        corrupt[at] = (bytes[at] == 0U) ? 1U : 0U;
        assert(!deserialize(corrupt, decoded));
    }
    auto reserved = bytes;
    reserved.back() = 1U;
    assert(!deserialize(reserved, decoded));
}

/** @brief 检查请求边界、两字段顺序、转义及密码合法字符。 */
void testRequest()
{
    SecretPair input{};
    const auto login = RequestKind::kLogin;
    const auto password = RequestKind::kPassword;
    assert(parseRequest(R"( { "pass":"a\"b\\c\/d\u007e", "user":"admin" } )", login, input));
    assert(std::string_view{input.first.data()} == "admin");
    assert(std::string_view{input.second.data()} == "a\"b\\c/d~");
    for (const auto invalid :
         {R"({"user":"admin","pass":"a\n"})", R"({"user":"admin","pass":"a\u0000"})",
          R"({"user":"admin","pass":"a\u10ff"})", R"({"user":"admin","pass":"a\x"})",
          R"({"user":"admin","pass":"a","user":"dup"})", R"({"user":"admin","pass":"a"}false)",
          R"({"user":"admin","pass":null})", R"({"user":"admin","pass":"a",})",
          R"({"user":"admin"})", R"({"user":"admin","pass":"unfinished})",
          R"({"user":"01234567890123456789012345678901","pass":"a"})"}) {
        assert(!parseRequest(invalid, login, input));
    }
    const std::string max(kPasswordMax, '~');
    std::string escaped;
    for (size_t i = 0U; i < kPasswordMax; ++i) {
        escaped += "\\\\";
    }
    assert(
        parseRequest("{\"old\":\"" + escaped + "\",\"new\":\"" + escaped + "\"}", password, input));
    assert(std::string_view{input.second.data()}.size() == kPasswordMax);
    assert(!parseRequest("{\"old\":\"" + max + "x\",\"new\":\"abcdef\"}", password, input));
    assert(validPassword(max) && validPassword(" abc ~"));
    assert(!validPassword(max + "x") && !validPassword("abcde") && !validPassword("abcdef\t"));
}
} // namespace

/** @brief 运行 Web 认证纯逻辑回归。 @retval 0 所有断言通过。 @note 主机单线程。 */
int main()
{
    testCookie();
    testSessions();
    testThrottle();
    testPeerThrottle();
    testRecord();
    testRequest();
    std::puts("PASS web_auth_check (6 groups)");
    return 0;
}
