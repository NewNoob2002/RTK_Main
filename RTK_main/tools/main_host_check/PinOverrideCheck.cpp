#include <array>
#include <cassert>
#include <cstdio>
#include <string_view>

#include "app/BootGuard.hpp"
#include "board/PinOverride.hpp"
#include "board/products/P2V141.hpp"
#include "board/products/S20.hpp"
#include "board/products/TestBoard.hpp"
#include "modules/web/WebPins.hpp"
#include "proto/Frame.hpp"
#include "web_proto/Request.hpp"

namespace {
using namespace app::board;
using namespace app::board::pins;
using resource::ChipPackage;
using resource::Limits;

/** @brief 在两种产品默认值上检查非法引脚、共享资源及合法组合。 */
void validation()
{
    const auto &p2 = products::kP2V141;
    const auto &s20 = products::kS20;
    const Limits d0wd{};
    const Limits u4wdh{.package = ChipPackage::kU4wdh};
    const Limits wrover{.package = ChipPackage::kD0wd, .psram = true};
    const Limits r2{.package = ChipPackage::kD0wdr2V3, .psram = true};
    const Limits unknown{.package = ChipPackage::kUnknown};
    Items items{};
    Profile result{};
    const auto check = [&](const Profile &profile, const Limits &limits, std::string_view text,
                           Error expected, bool confirm = false) {
        assert(parse(text, items).error == Error::kNone);
        const auto status = compose(profile, items, limits, confirm, result);
        if (status.error != expected) {
            std::fprintf(stderr, "%.*s: expected %s, got %s\n", static_cast<int>(text.size()),
                         text.data(), errorName(expected), errorName(status.error));
        }
        assert(status.error == expected);
    };
    for (const auto bad : {"1=-1", "1=40", "0=4", "15=4", "1=1,1=2", "1=1,", " 1=7", "1= 7", "1==2",
                           "1=99999999999999", "1=2,,3=4", "gnss.rx=4"}) {
        assert(parse(bad, items).error == Error::kBadValue);
    }
    check(p2, d0wd, "1=20", Error::kBadValue);
    check(p2, d0wd, "1=24", Error::kBadValue);
    check(p2, d0wd, "1=9", Error::kFlash);
    check(s20, u4wdh, "1=16", Error::kFlash);
    check(s20, wrover, "1=17", Error::kPsram);
    check(s20, r2, "1=16", Error::kPsram);
    check(p2, unknown, "1=35", Error::kUnsupported);
    check(p2, d0wd, "1=35", Error::kNone);
    assert(result.gnss.rxGpio == 35);
    check(p2, d0wd, "2=35", Error::kInputOnly);
    check(p2, d0wd, "7=35", Error::kInputOnly);
    check(p2, d0wd, "3=19", Error::kUnsupported);
    check(p2, d0wd, "1=17", Error::kConflict);
    check(p2, d0wd, "2=16,1=17", Error::kNone);
    assert(result.gnss.txGpio == 16 && result.gnss.rxGpio == 17);
    for (const auto protectedPin : {"12=1", "12=3", "12=4", "12=2", "12=18", "12=25", "1=34",
                                    "12=26", "12=27", "12=21", "12=13", "7=19", "12=19,13=23"}) {
        assert(parse(protectedPin, items).error == Error::kNone);
        const auto status = compose(p2, items, d0wd, true, result);
        assert(status.error == Error::kConflict);
        assert(status.function != 0U);
    }
    check(p2, d0wd, "1=15", Error::kConflict);
    for (const auto strap : {"1=0", "1=5", "1=12"}) {
        check(p2, d0wd, strap, Error::kStrapping);
    }
    check(p2, d0wd, "1=2", Error::kStrapping);
    check(p2, d0wd, "1=5", Error::kNone, true);
    check(p2, d0wd, "13=15", Error::kNone);
    assert(items == Items{});
    check(p2, d0wd, "12=19", Error::kNone);
    assert(result.led.gpio == 19 && result.safeOutputs.data() == p2.safeOutputs.data());
    check(s20, u4wdh, "2=9,1=10", Error::kNone);
    const auto &testBoard = products::kTestBoard;
    check(testBoard, wrover, "12=19,13=21,14=22",
          kAllowDevBoards ? Error::kNone : Error::kUnsupported);
    if constexpr (kAllowDevBoards) {
        assert(hasFeature(result, Feature::kLeds) && hasFeature(result, Feature::kMotor) &&
               hasFeature(result, Feature::kBeeper));
        check(testBoard, wrover, "12=15", Error::kStrapping);
        check(testBoard, wrover, "12=15", Error::kNone, true);
    }
}

/** @brief 验证编码、状态机决策及 WebSocket 帧最大组合。 */
void protocol()
{
    Record pending{.state = State::kPending};
    assert(parse("1=39,14=0", pending.items).error == Error::kNone);
    Bytes bytes{};
    const auto encoded = std::span{bytes}.first(encode(pending, bytes));
    assert(decode(encoded) == pending);
    for (size_t size = 0U; size < encoded.size(); ++size) {
        assert(!decode(encoded.first(size)).has_value());
    }
    bytes.front() ^= 1U;
    assert(!decode(encoded).has_value());
    bytes.front() ^= 1U;
    encoded.back() ^= 1U;
    assert(!decode(encoded).has_value());
    ++encoded.front();
    const size_t crcOffset = encoded.size() - sizeof(uint32_t);
    const auto newerCrc = proto::crc32(encoded.first(crcOffset));
    for (size_t i = 0U; i < sizeof(newerCrc); ++i) {
        encoded[crcOffset + i] = static_cast<uint8_t>(newerCrc >> (i * 8U));
    }
    assert(decode(encoded) == Record{.state = State::kInvalid});
    constexpr auto kThreshold = app::boot_guard::kSafeThreshold;
    assert(bootAction(pending, kThreshold, false) == BootAction::kTrial);
    pending.attempts = kThreshold;
    assert(bootAction(pending, kThreshold, true) == BootAction::kDisable);
    assert(bootAction(pending, kThreshold - 1U, true) == BootAction::kSkip);
    assert(bootAction({.state = State::kActive}, kThreshold, false) == BootAction::kApply);
    assert(bootAction({.state = State::kActive}, kThreshold, true) == BootAction::kSkip);
    assert(bootAction({.state = State::kDisabled}, 0U, false) == BootAction::kFirstConfig);
    assert(bootAction({.state = State::kInvalid}, 0U, false) == BootAction::kFirstConfig);

    Items items{};
    bool confirm = false;
    using namespace app::web_cfg;
    assert(parsePinArgs(R"({"pins":"14=0,1=39","confirm":1})", items, confirm).error ==
           Error::kNone);
    assert(items == pending.items && confirm);
    assert(parsePinArgs(R"({"pins":"","confirm":0})", items, confirm).error == Error::kNone);
    assert(items == Items{} && !confirm);
    for (const auto bad : {R"({"pins":"1=39"})", R"({"pins":"1=39","confirm":true})",
                           R"({"pins":"1=39","confirm":2})", R"({"pins":39,"confirm":0})",
                           R"({"pins":"1=39","confirm":0,"pins":""})"}) {
        assert(parsePinArgs(bad, items, confirm).error == Error::kBadValue);
    }
    Profile all{.gnss = {.rxGpio = 39, .txGpio = 10, .powerGpio = 11},
                .oled = {.sdaGpio = 22, .sclGpio = 23, .powerGpio = 24},
                .cellular = {.rxGpio = 33, .txGpio = 25, .pwrenGpio = 26},
                .can = {.txGpio = 14, .rxGpio = 34},
                .led = {12},
                .motor = {13},
                .beeper = {15}};
    pending.items.fill(40U);
    std::array<char, web::kMaxFrameBytes> frame{};
    const auto length = buildPinsFrame(UINT16_MAX, {&all, pending, true}, frame);
    assert(length > 0U && length <= web::kMaxFrameBytes);
    auto json = std::string_view{frame.data(), length};
    assert(json.starts_with(
        R"({"t":"factory.pins","id":65535,"state":"pending","applied":true,"items":[)"));
    assert(json.ends_with(R"({"f":14,"d":15,"v":39}]})"));
    assert(buildPinsFrame(9U, {&all, pending, true}, std::span{frame}.first(32U)) == 0U);
    auto count = buildPinsFrame(9U, {nullptr, pending, false}, frame);
    assert((std::string_view{frame.data(), count}.ends_with(R"("items":[]})")));
    count = buildPinsAck(10U, {Error::kConflict, 1U, 10}, frame);
    assert((std::string_view{frame.data(), count} ==
            R"({"t":"ack","id":10,"ok":false,"err":"pin_conflict","f":1,"gpio":10})"));
}

} // namespace

/** @brief 执行覆盖纯逻辑测试。 @return 通过时为零。 */
int main()
{
    validation();
    protocol();
    return 0;
}
