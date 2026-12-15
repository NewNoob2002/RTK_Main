// 手机 0x12/0x11 布局、IP 回退与挂载点序列化测试（N2）。

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "cellular/NtripTypes.hpp"
#include "unity.h"

namespace {

constexpr size_t kDomainOfs = 8U;
constexpr size_t kIpOfs = 40U;
constexpr size_t kPortOfs = 56U;
constexpr size_t kUserOfs = 60U;
constexpr size_t kPassOfs = 76U;
constexpr size_t kMountOfs = 92U;
constexpr size_t kStatusOfs = 108U;

void putText(std::array<uint8_t, cellular::kNtripPhoneBytes> &buf, size_t ofs, size_t width,
             std::string_view text)
{
    std::memset(buf.data() + ofs, 0, width);
    std::memcpy(buf.data() + ofs, text.data(), text.size());
}

void putLePort(std::array<uint8_t, cellular::kNtripPhoneBytes> &buf, uint32_t port)
{
    buf[kPortOfs] = static_cast<uint8_t>(port & 0xFFU);
    buf[kPortOfs + 1U] = static_cast<uint8_t>((port >> 8U) & 0xFFU);
    buf[kPortOfs + 2U] = static_cast<uint8_t>((port >> 16U) & 0xFFU);
    buf[kPortOfs + 3U] = static_cast<uint8_t>((port >> 24U) & 0xFFU);
}

void testDecodeDomainAndLittleEndianPort()
{
    std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
    buf[1U] = 1U;
    putText(buf, kDomainOfs, 32U, "caster.example");
    putLePort(buf, 2101U);
    putText(buf, kUserOfs, 16U, "alice");
    putText(buf, kPassOfs, 16U, "secret");
    putText(buf, kMountOfs, 16U, "RTK1");
    buf[kStatusOfs] = 1U;

    cellular::NtripConfig cfg{};
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk, cellular::decodeNtripPhoneConfig(buf, cfg));
    TEST_ASSERT_TRUE(cfg.enable);
    TEST_ASSERT_EQUAL_STRING("caster.example", cfg.host.data());
    TEST_ASSERT_EQUAL_UINT16(2101U, cfg.port);
    TEST_ASSERT_EQUAL_STRING("alice", cfg.user.data());
    TEST_ASSERT_EQUAL_STRING("secret", cfg.pass.data());
    TEST_ASSERT_EQUAL_STRING("RTK1", cfg.mount.data());
}

void testValidIpPreferredOverDomain()
{
    std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
    buf[1U] = 1U;
    putText(buf, kDomainOfs, 32U, "caster.example");
    buf[kIpOfs] = 10U;
    buf[kIpOfs + 1U] = 1U;
    buf[kIpOfs + 2U] = 2U;
    buf[kIpOfs + 3U] = 3U;
    putLePort(buf, 2101U);
    putText(buf, kMountOfs, 16U, "M");
    cellular::NtripConfig cfg{};
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk, cellular::decodeNtripPhoneConfig(buf, cfg));
    TEST_ASSERT_EQUAL_STRING("10.1.2.3", cfg.host.data());
}

void testInvalidIpFallsBackToDomain()
{
    const std::array<std::array<uint8_t, 4U>, 2U> invalidIps{{
        {0U, 0U, 0U, 5U},
        {255U, 255U, 255U, 7U},
    }};
    for (const auto &ip : invalidIps) {
        std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
        buf[1U] = 1U;
        putText(buf, kDomainOfs, 32U, "fallback.example");
        std::memcpy(buf.data() + kIpOfs, ip.data(), ip.size());
        putLePort(buf, 0U); // 0 = 默认端口
        putText(buf, kMountOfs, 16U, "M");
        cellular::NtripConfig cfg{};
        TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk,
                          cellular::decodeNtripPhoneConfig(buf, cfg));
        TEST_ASSERT_EQUAL_STRING("fallback.example", cfg.host.data());
        TEST_ASSERT_EQUAL_UINT16(cellular::kNtripDefaultPort, cfg.port);
    }
}

/** @brief 满宽凭证与原值前缀相同才保留，修改其中一个字段不影响另一个。 */
void testCredentialPrefixWriteback()
{
    cellular::NtripConfig cfg{};
    std::memcpy(cfg.user.data(), "abcdefghijklmnop-q", 18U);
    std::memcpy(cfg.pass.data(), "ABCDEFGHIJKLMNOP-Q", 18U);
    std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
    putText(buf, kUserOfs, 16U, "abcdefghijklmnop");
    putText(buf, kPassOfs, 16U, "ABCDEFGHIJKLMNOP");
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk, cellular::decodeNtripPhoneConfig(buf, cfg));
    TEST_ASSERT_EQUAL_STRING("abcdefghijklmnop-q", cfg.user.data());
    TEST_ASSERT_EQUAL_STRING("ABCDEFGHIJKLMNOP-Q", cfg.pass.data());
    buf[kPassOfs] = 'Z';
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk, cellular::decodeNtripPhoneConfig(buf, cfg));
    TEST_ASSERT_EQUAL_STRING("ZBCDEFGHIJKLMNOP", cfg.pass.data());
}

void testDecodeRejectsInvalidFields()
{
    std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
    cellular::NtripConfig cfg{};
    buf[1U] = 2U;
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kValue,
                      cellular::decodeNtripPhoneConfig(buf, cfg));
    buf[1U] = 1U;
    putText(buf, kDomainOfs, 32U, "host");
    putLePort(buf, 70000U);
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kValue,
                      cellular::decodeNtripPhoneConfig(buf, cfg));
    putLePort(buf, 2101U);
    putText(buf, kUserOfs, 16U, "bad user");
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kValue,
                      cellular::decodeNtripPhoneConfig(buf, cfg));
    TEST_ASSERT_EQUAL(
        cellular::NtripPhoneError::kLength,
        cellular::decodeNtripPhoneConfig(std::span<const uint8_t>{buf}.first(108U), cfg));
}

/** @brief 核对 0x12 查询的字段位置、密码补零和配置往返。 */
void testEncodeQueryRoundTripAndStatus()
{
    cellular::NtripConfig cfg{};
    cfg.enable = true;
    std::memcpy(cfg.host.data(), "caster.example", 15U);
    cfg.port = 2101U;
    std::memcpy(cfg.user.data(), "alice", 5U);
    std::memcpy(cfg.pass.data(), "secret", 6U);
    std::memcpy(cfg.mount.data(), "RTK1", 4U);
    cfg.ggaIntervalS = 10U;

    std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
    cellular::encodeNtripPhoneConfig(cfg, 1U, buf);
    TEST_ASSERT_EQUAL_UINT8(0U, buf[0U]);
    TEST_ASSERT_EQUAL_UINT8(1U, buf[1U]);
    TEST_ASSERT_EQUAL_STRING("caster.example", reinterpret_cast<char *>(buf.data() + kDomainOfs));
    TEST_ASSERT_EQUAL_UINT8(0x35U, buf[kPortOfs]); // 2101 = 0x0835 LE
    TEST_ASSERT_EQUAL_UINT8(0x08U, buf[kPortOfs + 1U]);
    TEST_ASSERT_EQUAL_STRING("alice", reinterpret_cast<char *>(buf.data() + kUserOfs));
    constexpr std::array<uint8_t, 16U> kPassword{'s', 'e', 'c', 'r', 'e', 't'};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(kPassword.data(), buf.data() + kPassOfs, kPassword.size());
    TEST_ASSERT_EQUAL_STRING("RTK1", reinterpret_cast<char *>(buf.data() + kMountOfs));
    TEST_ASSERT_EQUAL_UINT8(1U, buf[kStatusOfs]);

    cellular::NtripConfig decoded{};
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk,
                      cellular::decodeNtripPhoneConfig(buf, decoded));
    TEST_ASSERT_EQUAL_STRING(cfg.host.data(), decoded.host.data());
    TEST_ASSERT_EQUAL_UINT16(cfg.port, decoded.port);
    TEST_ASSERT_EQUAL_STRING(cfg.user.data(), decoded.user.data());
    TEST_ASSERT_EQUAL_STRING(cfg.pass.data(), decoded.pass.data());
    TEST_ASSERT_EQUAL_STRING(cfg.mount.data(), decoded.mount.data());
}

/** @brief 验证 IPv4 查询同时填入域名和地址字段。 */
void testEncodeIpHostUsesBothFields()
{
    cellular::NtripConfig cfg{};
    cfg.enable = true;
    std::memcpy(cfg.host.data(), "192.168.10.42", 13U);
    cfg.port = 2101U;
    std::memcpy(cfg.mount.data(), "M", 1U);
    std::array<uint8_t, cellular::kNtripPhoneBytes> buf{};
    cellular::encodeNtripPhoneConfig(cfg, 0U, buf);
    TEST_ASSERT_EQUAL_UINT8(192U, buf[kIpOfs]);
    TEST_ASSERT_EQUAL_UINT8(168U, buf[kIpOfs + 1U]);
    TEST_ASSERT_EQUAL_UINT8(10U, buf[kIpOfs + 2U]);
    TEST_ASSERT_EQUAL_UINT8(42U, buf[kIpOfs + 3U]);
    TEST_ASSERT_EQUAL_STRING("192.168.10.42", reinterpret_cast<char *>(buf.data() + kDomainOfs));
    TEST_ASSERT_EQUAL_UINT8(0U, buf[kStatusOfs]);
}

/** @brief 核对所有会话状态到旧版 Nav Status 的映射。 */
void testPhoneStatusMapping()
{
    TEST_ASSERT_EQUAL_UINT8(0U, cellular::ntripPhoneStatus(cellular::NtripState::kIdle));
    TEST_ASSERT_EQUAL_UINT8(0U, cellular::ntripPhoneStatus(cellular::NtripState::kConnecting));
    TEST_ASSERT_EQUAL_UINT8(0U, cellular::ntripPhoneStatus(cellular::NtripState::kRequesting));
    TEST_ASSERT_EQUAL_UINT8(1U, cellular::ntripPhoneStatus(cellular::NtripState::kStreaming));
    TEST_ASSERT_EQUAL_UINT8(0U, cellular::ntripPhoneStatus(cellular::NtripState::kFetchingTable));
    TEST_ASSERT_EQUAL_UINT8(0U, cellular::ntripPhoneStatus(cellular::NtripState::kError));
}

/** @brief 检查容量上限和不足一字节时的原样返回。 */
void testMountSerializationCapsAt32()
{
    std::array<cellular::NtripMountName, 33U> mounts{};
    std::array<uint8_t, 516U> out{};
    const size_t len = cellular::encodeNtripMounts(mounts, out);
    TEST_ASSERT_EQUAL_UINT32(516U, len);
    TEST_ASSERT_EQUAL_UINT8(32U, out[1U]);

    out.fill(0xFFU);
    TEST_ASSERT_EQUAL_UINT32(0U, cellular::encodeNtripMounts(mounts, std::span{out}.first(515U)));
    TEST_ASSERT_EQUAL_UINT8(0xFFU, out[0U]);
}

void testIpv4TextValidation()
{
    TEST_ASSERT_TRUE(cellular::parseIpv4Text("0.0.0.1"));
    TEST_ASSERT_TRUE(cellular::parseIpv4Text("255.255.255.255"));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text("256.0.0.1"));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text("10.0.0"));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text("10.0.0."));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text("010.0.0.1"));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text("10.0.0.1.2"));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text("a.b.c.d"));
    TEST_ASSERT_FALSE(cellular::parseIpv4Text(""));
}

/** @brief v1 扩展：0xFF 保持原值，合法值覆盖，越界与版本错误拒绝且不改 cfg。 */
void testDecodePhoneExtKeepAndValidate()
{
    std::array<uint8_t, cellular::kNtripPhoneV1Bytes> buf{};
    auto ext = std::span{buf}.subspan(cellular::kNtripPhoneBytes);
    std::fill(ext.begin(), ext.end(), cellular::kNtripPhoneKeep);
    ext[0] = cellular::kNtripPhoneExtVersion;
    cellular::NtripConfig cfg{};
    cfg.tls = true;
    cfg.rev2 = true;
    cfg.caCustom = false;
    cfg.ggaIntervalS = 7U;
    cfg.source = cellular::RtcmSourceMode::kPhone;
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk, cellular::decodeNtripPhoneExt(buf, cfg));
    TEST_ASSERT_TRUE(cfg.tls);
    TEST_ASSERT_TRUE(cfg.rev2);
    TEST_ASSERT_FALSE(cfg.caCustom);
    TEST_ASSERT_EQUAL_UINT8(7U, cfg.ggaIntervalS);
    TEST_ASSERT_EQUAL(cellular::RtcmSourceMode::kPhone, cfg.source);

    ext[1] = 0U; // tls
    ext[3] = 1U; // ca_flags bit0
    ext[9] = 0U; // rev2
    ext[10] = 60U;
    ext[11] = 2U; // ntrip
    TEST_ASSERT_EQUAL(cellular::NtripPhoneError::kOk, cellular::decodeNtripPhoneExt(buf, cfg));
    TEST_ASSERT_FALSE(cfg.tls);
    TEST_ASSERT_TRUE(cfg.caCustom);
    TEST_ASSERT_FALSE(cfg.rev2);
    TEST_ASSERT_EQUAL_UINT8(60U, cfg.ggaIntervalS);
    TEST_ASSERT_EQUAL(cellular::RtcmSourceMode::kNtrip, cfg.source);

    const auto before = cfg;
    const auto expectReject = [&](size_t ofs, uint8_t value) {
        auto bad = buf;
        bad[cellular::kNtripPhoneBytes + ofs] = value;
        TEST_ASSERT_NOT_EQUAL(cellular::NtripPhoneError::kOk,
                              cellular::decodeNtripPhoneExt(bad, cfg));
        TEST_ASSERT_EQUAL(before.tls, cfg.tls);
        TEST_ASSERT_EQUAL_UINT8(before.ggaIntervalS, cfg.ggaIntervalS);
    };
    expectReject(0U, 2U);   // ext_ver
    expectReject(1U, 2U);   // tls
    expectReject(3U, 2U);   // ca_flags 保留位
    expectReject(9U, 2U);   // rev2
    expectReject(10U, 61U); // gga
    expectReject(11U, 3U);  // source
    TEST_ASSERT_NOT_EQUAL(cellular::NtripPhoneError::kOk,
                          cellular::decodeNtripPhoneExt(std::span{buf}.first(123U), cfg));
}

/** @brief v1 扩展编码：配置位、CA/连接状态与 caster 状态码按 LE 写入。 */
void testEncodePhoneExt()
{
    cellular::NtripConfig cfg{};
    cfg.tls = true;
    cfg.caCustom = true;
    cfg.rev2 = true;
    cfg.ggaIntervalS = 15U;
    cfg.source = cellular::RtcmSourceMode::kNtrip;
    const cellular::NtripPhoneLinkStatus status{.tlsState = cellular::ntrip_tls_state::kFailed,
                                                .connState = cellular::ntrip_conn_state::kFailed,
                                                .connError = cellular::ntrip_conn_error::kNoCa,
                                                .casterCode = 0x01F4U};
    std::array<uint8_t, cellular::kNtripPhoneExtBytes> out{};
    cellular::encodeNtripPhoneExt(cfg, 2U, status, out);
    const std::array<uint8_t, cellular::kNtripPhoneExtBytes> expected{
        1U, 1U, 3U, 1U, 2U, 5U, 7U, 0xF4U, 0x01U, 1U, 15U, 2U};
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(), out.data(), out.size());

    cfg.tls = false;
    cfg.caCustom = false;
    cellular::encodeNtripPhoneExt(cfg, 0U, status, out);
    TEST_ASSERT_EQUAL_UINT8(0U, out[1]);
    TEST_ASSERT_EQUAL_UINT8(cellular::ntrip_tls_state::kFailed,
                            out[2]); // 严格 TLS 被拒，仍保留明文配置
    cellular::encodeNtripPhoneExt(cfg, 0U, {.tlsState = cellular::ntrip_tls_state::kEstablished},
                                  out);
    TEST_ASSERT_EQUAL_UINT8(cellular::ntrip_tls_state::kIdle, out[2]);
    TEST_ASSERT_EQUAL_UINT8(0U, out[3]);
}

/** @brief 会话态到 tls_state/conn_state/conn_error 的映射。 */
void testPhoneLinkStatusMapping()
{
    using cellular::NtripError;
    using cellular::NtripState;
    namespace cs = cellular::ntrip_conn_state;
    namespace ce = cellular::ntrip_conn_error;
    namespace ts = cellular::ntrip_tls_state;
    cellular::NtripPhoneLinkInput in{.tls = true, .netEnabled = true, .wanted = true};
    auto out = cellular::ntripPhoneLinkStatus(in);
    TEST_ASSERT_EQUAL_UINT8(cs::kWaitNet, out.connState);

    in.netReady = true;
    in.state = NtripState::kConnecting;
    out = cellular::ntripPhoneLinkStatus(in);
    TEST_ASSERT_EQUAL_UINT8(cs::kConnecting, out.connState);
    TEST_ASSERT_EQUAL_UINT8(ts::kHandshake, out.tlsState);

    in.state = NtripState::kStreaming;
    in.casterCode = 200U;
    out = cellular::ntripPhoneLinkStatus(in);
    TEST_ASSERT_EQUAL_UINT8(cs::kStreaming, out.connState);
    TEST_ASSERT_EQUAL_UINT8(ts::kEstablished, out.tlsState);
    TEST_ASSERT_EQUAL_UINT16(200U, out.casterCode);

    in.state = NtripState::kError;
    in.error = NtripError::kAuth;
    in.casterCode = 401U;
    out = cellular::ntripPhoneLinkStatus(in);
    TEST_ASSERT_EQUAL_UINT8(cs::kFailed, out.connState);
    TEST_ASSERT_EQUAL_UINT8(ce::kAuth, out.connError);
    TEST_ASSERT_EQUAL_UINT8(ts::kEstablished, out.tlsState);

    const auto errorOf = [&in](NtripError error, uint16_t code) {
        in.error = error;
        in.casterCode = code;
        return cellular::ntripPhoneLinkStatus(in);
    };
    TEST_ASSERT_EQUAL_UINT8(ce::kRejected, errorOf(NtripError::kNotFound, 404U).connError);
    TEST_ASSERT_EQUAL_UINT8(ce::kServer, errorOf(NtripError::kResponse, 503U).connError);
    TEST_ASSERT_EQUAL_UINT8(ce::kAuth, errorOf(NtripError::kResponse, 403U).connError);
    TEST_ASSERT_EQUAL_UINT8(ce::kOther, errorOf(NtripError::kResponse, 0U).connError);
    TEST_ASSERT_EQUAL_UINT8(ce::kTimeout, errorOf(NtripError::kTimeout, 0U).connError);
    out = errorOf(NtripError::kTlsHandshake, 0U);
    TEST_ASSERT_EQUAL_UINT8(ce::kLinkOrTls, out.connError);
    TEST_ASSERT_EQUAL_UINT8(ts::kFailed, out.tlsState);
    out = errorOf(NtripError::kTlsCa, 0U);
    TEST_ASSERT_EQUAL_UINT8(ce::kNoCa, out.connError);
    TEST_ASSERT_EQUAL_UINT8(ts::kFailed, out.tlsState);
    in.netReady = false;
    TEST_ASSERT_EQUAL_UINT8(ce::kNet, errorOf(NtripError::kLink, 0U).connError);
}

} // namespace

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testDecodeDomainAndLittleEndianPort);
    RUN_TEST(testValidIpPreferredOverDomain);
    RUN_TEST(testInvalidIpFallsBackToDomain);
    RUN_TEST(testCredentialPrefixWriteback);
    RUN_TEST(testDecodeRejectsInvalidFields);
    RUN_TEST(testEncodeQueryRoundTripAndStatus);
    RUN_TEST(testEncodeIpHostUsesBothFields);
    RUN_TEST(testPhoneStatusMapping);
    RUN_TEST(testMountSerializationCapsAt32);
    RUN_TEST(testIpv4TextValidation);
    RUN_TEST(testDecodePhoneExtKeepAndValidate);
    RUN_TEST(testEncodePhoneExt);
    RUN_TEST(testPhoneLinkStatusMapping);
    return UNITY_END();
}
