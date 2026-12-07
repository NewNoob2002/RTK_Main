// CA1 回归用的真实 X.509 证书，只含公开证书字节。测试时钟固定在有效及过期区间。
#pragma once

#include <chrono>
#include <cstdint>
#include <span>
#include <string_view>

namespace ca_fixture {
inline constexpr std::string_view kValid = R"(-----BEGIN CERTIFICATE-----
MIIBbDCCARKgAwIBAgIUSjA9LBiY370GSv2RIS+LnaDL76kwCgYIKoZIzj0EAwIw
FDESMBAGA1UEAwwJQ0ExIHZhbGlkMB4XDTI2MTIwNzA0MjU0M1oXDTI3MTIwNzA0
MjU0M1owFDESMBAGA1UEAwwJQ0ExIHZhbGlkMFkwEwYHKoZIzj0CAQYIKoZIzj0D
AQcDQgAEDhdYpi3RVT95TDt3DHuCp0efYEBR0dcMkQzGfr4hGVNbiI9yaFHkxSLW
WlRig626bWd2Arcr8XZ4l0WjGJ9b1qNCMEAwHQYDVR0OBBYEFGhV9mLscySfxYx2
bUyky48xsuWoMA8GA1UdEwEB/wQFMAMBAf8wDgYDVR0PAQH/BAQDAgeAMAoGCCqG
SM49BAMCA0gAMEUCIQCXqahgXmDw1mXXfCHsQVdVO5pNKZC4I9TUlG+7hw+cZwIg
FdOA0pKsM82Z0AbEsN0Wld24IdWGFk/vF52iU8B3/MQ=
-----END CERTIFICATE-----
)";
inline constexpr char kValidSha[] =
    "97f8b56f34d00ce4354f7336d5e00c8a10e77470a12b5b6b8b878513309ab92d";
inline constexpr std::string_view kExpired = R"(-----BEGIN CERTIFICATE-----
MIIBcTCCARagAwIBAgIURtDgeCh10eGEhB94h98rhchTk6owCgYIKoZIzj0EAwIw
FjEUMBIGA1UEAwwLQ0ExIGV4cGlyZWQwHhcNMjYxMjA3MDQyNTQzWhcNMjYxMjA4
MDQyNTQzWjAWMRQwEgYDVQQDDAtDQTEgZXhwaXJlZDBZMBMGByqGSM49AgEGCCqG
SM49AwEHA0IABAyOKTxBkrs0BB1GAWQPqk0cSWVYc2NSPTTI04iJeDP3Pe8DBRnJ
RHAhRDLZi2XWdw5Vca2Ot/o4JRtAht+L07WjQjBAMB0GA1UdDgQWBBRG2MiHWYG9
yjCzwp90uVE4L9IxNjAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIHgDAK
BggqhkjOPQQDAgNJADBGAiEAz8baqS/7Gi8/wAalPBN9EGIE6bc8vupIDUp2rtJN
uYsCIQCgxeyLhVXz49wBEO0Xs85rnTWyutlQegLVn0EgIXpIeQ==
-----END CERTIFICATE-----
)";
inline constexpr std::string_view kLeaf = R"(-----BEGIN CERTIFICATE-----
MIIBaDCCAQ2gAwIBAgIUToq/S8VZQdKkumlzslwSxXmJX5QwCgYIKoZIzj0EAwIw
EzERMA8GA1UEAwwIQ0ExIGxlYWYwHhcNMjYxMjA3MDQyNTQzWhcNMjcxMjA3MDQy
NTQzWjATMREwDwYDVQQDDAhDQTEgbGVhZjBZMBMGByqGSM49AgEGCCqGSM49AwEH
A0IABLVKvY3THBs8KTu1f13Uasg5kxcjM77/eeTPjejK2kBNZj/QafoA+u8ersaU
1CP4ls08pC9l8F/SqALRc3mitjejPzA9MB0GA1UdDgQWBBRUDcRikiGmgUtqJB95
74WdC/ipSTAMBgNVHRMBAf8EAjAAMA4GA1UdDwEB/wQEAwIHgDAKBggqhkjOPQQD
AgNJADBGAiEArNRndFnfN6G08jYQTqUeyaWNJOqp8u7vhz69yFNz6xwCIQCZtUa5
H92fC+YR6093T9uO3BXc9M0MPnEYmgWe0CqhHg==
-----END CERTIFICATE-----
)";
// 到期日 9999-12-31 的 CA，超过 32 位 Unix 秒上限（2106-02-07）。
inline constexpr std::string_view kFarFuture = R"(-----BEGIN CERTIFICATE-----
MIIBazCCARCgAwIBAgIUdQr3sdYVajiAFCIqNAxS/wS+xFEwCgYIKoZIzj0EAwIw
EjEQMA4GA1UEAwwHQ0ExIGZhcjAgFw0yNjEyMDcwNDI1NDNaGA85OTk5MTIzMTIz
NTk1OVowEjEQMA4GA1UEAwwHQ0ExIGZhcjBZMBMGByqGSM49AgEGCCqGSM49AwEH
A0IABMoqh4/sUqwPVB46NnEzaj60htLxZS8KYS1kx2egJqjBNEZhuLouk4WVBmlf
vvysZSXnF2yuuOm2GBlnfFtEG+SjQjBAMB0GA1UdDgQWBBTD7t+eolwZzYE8WSUi
BN4jc/CSNDAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwICBDAKBggqhkjO
PQQDAgNJADBGAiEA6SQQq5evKPhLzdoOOENHhlgU4KFk1C6Je066uVf5k5gCIQCo
NEbruflLyIdgEPiP3PryGvt8bCjXZ3CdPUiYZ1fs5Q==
-----END CERTIFICATE-----
)";
inline constexpr auto kNow =
    std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::sys_days{std::chrono::year{2026} / 12 / 9}.time_since_epoch())
        .count();

/** @brief 取 PEM 原始字节。 @param text: 场景证书。 @retval 字节视图。 */
inline std::span<const uint8_t> bytes(std::string_view text) noexcept
{
    // uint8_t 与 char 在测试平台上均为单字节类型。
    return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
}
} // namespace ca_fixture
