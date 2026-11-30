// 手机 0x12/0x11 布局、IP 回退与挂载点序列化测试（N2）。

#include <array>
#include <cstdint>
#include <cstring>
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

void testMountSerializationCapsAt15()
{
    cellular::NtripMounts mounts{};
    for (size_t i = 0U; i < cellular::kNtripMountCount; ++i) {
        std::memcpy(mounts.names[i].data(), "M", 1U);
        mounts.names[i][1U] = static_cast<char>('0' + (i % 10U));
    }
    mounts.count = cellular::kNtripMountCount;
    std::array<uint8_t, 256U> out{};
    const size_t len = cellular::encodeNtripMounts(mounts, out);
    TEST_ASSERT_EQUAL_UINT32(4U + (cellular::kNtripMountCount * 16U), static_cast<uint32_t>(len));
    TEST_ASSERT_EQUAL_UINT8(1U, out[0U]);
    TEST_ASSERT_EQUAL_UINT8(15U, out[1U]);
    TEST_ASSERT_EQUAL_STRING("M0", reinterpret_cast<char *>(out.data() + 4U));

    mounts.count = 20U; // 非法大值按 15 截断
    const size_t clamped = cellular::encodeNtripMounts(mounts, out);
    TEST_ASSERT_EQUAL_UINT8(15U, out[1U]);
    TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(len), static_cast<uint32_t>(clamped));

    TEST_ASSERT_EQUAL_UINT32(0U, static_cast<uint32_t>(cellular::encodeNtripMounts(
                                     mounts, std::span<uint8_t>{out}.first(20U))));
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

} // namespace

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testDecodeDomainAndLittleEndianPort);
    RUN_TEST(testValidIpPreferredOverDomain);
    RUN_TEST(testInvalidIpFallsBackToDomain);
    RUN_TEST(testDecodeRejectsInvalidFields);
    RUN_TEST(testEncodeQueryRoundTripAndStatus);
    RUN_TEST(testEncodeIpHostUsesBothFields);
    RUN_TEST(testPhoneStatusMapping);
    RUN_TEST(testMountSerializationCapsAt15);
    RUN_TEST(testIpv4TextValidation);
    return UNITY_END();
}
