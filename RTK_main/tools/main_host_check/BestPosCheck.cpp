// 主机验证 OEM 分帧、BESTPOS 字段和 Nav GST 改写。
// 单线程测试，无串口与硬件依赖。
#include "BestPos.hpp"
#include "BestPosFixture.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "demux/Crc.hpp"
#include "demux/Demux.hpp"
#include "demux/decoders/Nmea.hpp"
#include "demux/decoders/Rtcm3.hpp"

namespace {

void check(bool ok, const char *expression, int line)
{
    if (!ok) {
        std::fprintf(stderr, "line %d: %s\n", line, expression);
        std::abort();
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

/** @brief 纯分流回调，记录命中的协议帧数。 */
class CountSink final : public demux::Sink {
public:
    void onFrame(const demux::Decoder &, uint8_t index, std::span<const uint8_t>) noexcept override
    {
        ++frames[index];
    }

    std::array<unsigned, 3> frames{};
};

std::span<const uint8_t> bytes(std::string_view str) noexcept
{
    return {reinterpret_cast<const uint8_t *>(str.data()), str.size()};
}

void testFrames()
{
    demux::Demux demultiplexer{};
    std::array<uint8_t, 4096> buffer{};
    CountSink sink{};
    const std::array decoders{&gnss::bestpos::kDecoder, &demux::nmea::kDecoder,
                              &demux::rtcm3::kDecoder};
    CHECK(demultiplexer.init(decoders, buffer, sink) == demux::Error::kOk);

    const auto frame = std::span{gnss_test::kBestPos};
    CHECK(demultiplexer.feed(frame.first(12U)) == demux::Error::kOk);
    CHECK(demultiplexer.busy() && sink.frames[0] == 0U);
    CHECK(demultiplexer.feed(frame.subspan(12U)) == demux::Error::kOk);
    CHECK(!demultiplexer.busy() && sink.frames[0] == 1U);

    auto corrupt = gnss_test::kBestPos;
    corrupt.back() ^= 1U;
    CHECK(demultiplexer.feed(corrupt) == demux::Error::kOk);
    CHECK(sink.frames[0] == 1U && demultiplexer.stats().resyncs > 0U);

    constexpr std::array<uint8_t, 4> kBadHeader{0xAAU, 0x44U, 0x12U, 27U};
    CHECK(demultiplexer.feed(kBadHeader) == demux::Error::kOk);
    CHECK(!demultiplexer.busy());
    constexpr std::array<uint8_t, 10> kHuge{0xAAU, 0x44U, 0x12U, 28U,   42U,
                                            0U,    0U,    0U,    0xFFU, 0xFFU};
    CHECK(demultiplexer.feed(kHuge) == demux::Error::kOk);
    CHECK(!demultiplexer.busy());

    CHECK(demultiplexer.feed(frame.first(32U)) == demux::Error::kOk);
    CHECK(demultiplexer.feed(frame) == demux::Error::kOk);
    CHECK(!demultiplexer.busy() && sink.frames[0] == 2U);
    CHECK(demultiplexer.feed(frame.first(16U)) == demux::Error::kOk);
    CHECK(demultiplexer.abort() == demux::Error::kOk);
    CHECK(demultiplexer.feed(bytes(gnss_test::kRawGst)) == demux::Error::kOk);
    CHECK(sink.frames[1] == 1U);

    std::array<uint8_t, 8> rtcm{0xD3U, 0U, 2U, 0x3EU, 0xD0U};
    const uint32_t crc = demux::crc::crc24q(std::span{rtcm}.first(5U));
    rtcm[5] = static_cast<uint8_t>(crc >> 16U);
    rtcm[6] = static_cast<uint8_t>(crc >> 8U);
    rtcm[7] = static_cast<uint8_t>(crc);
    CHECK(demultiplexer.feed(rtcm) == demux::Error::kOk);
    CHECK(sink.frames[2] == 1U);
}

void testAccuracyAndGst()
{
    const auto sample = gnss::bestpos::parse(gnss_test::kBestPos);
    CHECK(sample && sample->solStatus == 0U && sample->posType == 50U && sample->satsUsed == 15U);
    CHECK((sample->axisMm == std::array<uint32_t, 3>{3U, 4U, 12U}));
    CHECK(sample->hAccMm == 5U);
    auto invalid = gnss_test::kBestPos;
    invalid[28] = 1U;
    const auto noFix = gnss::bestpos::parse(invalid);
    CHECK(noFix && noFix->solStatus == 1U && !noFix->hAccMm);
    auto otherLog = gnss_test::kBestPos;
    otherLog[4] = 43U;
    CHECK(!gnss::bestpos::parse(otherLog));
    CHECK(!gnss::bestpos::parse(std::span{gnss_test::kBestPos}.first(103U)));

    CHECK(gnss::bestpos::isFresh(100U, 400U, 10U));
    CHECK(!gnss::bestpos::isFresh(100U, 401U, 10U));
    CHECK(gnss::bestpos::isFresh(UINT32_MAX - 10U, 20U, 10U));

    std::array<uint8_t, 256> out{};
    const auto input = bytes(gnss_test::kRawGst);
    const auto expected = bytes(gnss_test::kRewrittenGst);
    const auto len = gnss::bestpos::rewriteGst(input, sample->axisMm, out);
    CHECK(len == expected.size() && std::ranges::equal(std::span{out}.first(len), expected));
    CHECK(gnss::bestpos::rewriteGst(input, sample->axisMm, std::span{out}.first(len - 1U)) == 0U);
    CHECK(gnss::bestpos::rewriteGst(bytes(gnss_test::kValidGga), sample->axisMm, out) == 0U);
}

} // namespace

int main()
{
    testFrames();
    testAccuracyAndGst();
    return 0;
}
