// Nav GSV 生成器测试。仅主机运行。
#include "modules/bt_link/NavGsv.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {

using gnss::Constellation;
using gnss::SatTable;

/** @brief 检查条件，保留 Release 构建的检查。 */
void check(bool condition, const char *reason)
{
    if (!condition) {
        std::fprintf(stderr, "Nav GSV: %s\n", reason);
        std::exit(EXIT_FAILURE);
    }
}

/** @brief 编码后逐句检查 NMEA 校验和，返回完整语句的视图。 */
std::string_view encode(const SatTable &table, std::span<uint8_t> bytes)
{
    constexpr std::string_view kHex = "0123456789ABCDEF";
    const size_t len = app::encodeNavGsv(table, bytes);
    check(len <= bytes.size(), "output fits");
    const std::string_view result{reinterpret_cast<const char *>(bytes.data()), len};
    auto rest = result;
    while (!rest.empty()) {
        const size_t star = rest.find('*');
        check(rest.starts_with('$') && star < rest.size() && rest.size() - star >= 5U,
              "complete sentence");
        uint8_t sum = 0U;
        for (const char c : rest.substr(1, star - 1)) {
            sum ^= static_cast<uint8_t>(c);
        }
        check(rest[star + 1U] == kHex[sum / 16U] && rest[star + 2U] == kHex[sum % 16U] &&
                  rest.substr(star + 3U, 2U) == "\r\n",
              "checksum and CRLF");
        rest.remove_prefix(star + 5U);
    }
    return result;
}

} // namespace

/** @brief 检查空表、星座映射、分句与 1 KiB 下的截断边界。 */
int main()
{
    std::array<uint8_t, 1024U> bytes{};
    SatTable table{};
    check(encode(table, bytes) == "$GPGSV,1,1,00*79\r\n", "empty epoch");
    table.count = 1U;
    table.sats[0] = {Constellation::kGps, 7, -3, 359, 0, false};
    const auto one = encode(table, bytes);
    check(one.starts_with("$GPGSV,1,1,01,7,-3,359,*"), "one GPS satellite and blank SNR");
    check(encode(table, std::span{bytes}.first(one.size() - 1U)).empty(), "no partial line");

    table.count = 10U;
    for (uint8_t i = 0U; i < 5U; ++i) {
        table.sats[i] = {Constellation::kGps, static_cast<uint8_t>(i + 1U), 10, 20, 35, true};
    }
    table.sats[5] = {Constellation::kNavic, 1, 15, 150, 40, false};
    table.sats[6] = {Constellation::kBeidou, 2, 15, 150, 40, false};
    table.sats[7] = {Constellation::kGalileo, 3, 15, 150, 40, false};
    table.sats[8] = {Constellation::kGlonass, 4, 15, 150, 40, false};
    table.sats[9] = {Constellation::kQzss, 5, 15, 150, 40, false};
    const auto all = encode(table, bytes);
    check(all.starts_with("$GPGSV,2,1,05,1,10,20,35,2,10,20,35,3,10,20,35,4,10,20,35*") &&
              all.find("$GPGSV,2,2,05,5,10,20,35*") != std::string_view::npos,
          "five GPS satellites in two sentences");
    size_t pos = 0U;
    for (const auto talker : {"$GLGSV,1,1,01,", "$GAGSV,1,1,01,", "$GBGSV,1,1,01,",
                              "$GQGSV,1,1,01,", "$GIGSV,1,1,01,"}) {
        pos = all.find(talker, pos + 1U);
        check(pos != std::string_view::npos, "constellation order and talker mapping");
    }
    check(encode(table, std::span{bytes}.first(34U)).starts_with("$GPGSV,1,1,01,"),
          "capacity for one satellite in the first group");

    table.count = gnss::kMaxSats;
    for (uint8_t i = 0U; i < table.count; ++i) {
        table.sats[i] = {i < 48U ? Constellation::kGps : Constellation::kBeidou,
                         static_cast<uint8_t>(100U + i),
                         80,
                         359,
                         50,
                         false};
    }
    const auto truncated = encode(table, bytes);
    check(truncated.starts_with("$GPGSV,12,1,48,") &&
              truncated.find("$GPGSV,12,12,48,") != std::string_view::npos,
          "complete first constellation");
    check(truncated.find("$GBGSV,2,2,06,") != std::string_view::npos,
          "truncated constellation reports the retained count");
    return EXIT_SUCCESS;
}
