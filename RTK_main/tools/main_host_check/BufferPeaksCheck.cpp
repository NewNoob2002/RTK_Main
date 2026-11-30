// 校验生产代码使用的峰值、分流采样及堆相位窗口。
// 由 CTest 单线程执行，无硬件或串口访问。
#include <array>
#include <cassert>
#include <string_view>

#include "SppServerPeaks.h"
#include "data/GnssAppRing.hpp"
#include "modules/net/NtripRtcmPeak.hpp"
#include "demux/decoders/Nmea.hpp"
#include "demux/decoders/Ubx.hpp"
#include "modules/system/BufferMeasurements.hpp"
#include "demux/DemuxMeasurement.hpp"

namespace {

class Sink final : public demux::Sink {
public:
    /** @brief 将有效帧记录到解码器统计。
     * @param decoder: 本用例的 NMEA 或 UBX。 @param index: 解码器下标。
     * @param frame: 有效帧。 @note 主机测试单线程。 */
    void onFrame(const demux::Decoder & /*decoder*/, uint8_t index,
                 std::span<const uint8_t> frame) noexcept override
    {
        constexpr std::array kinds{app::GnssDecoderKind::kNmea, app::GnssDecoderKind::kUbx};
        // 用例缓冲只有 4096 B，转换不丢位。
        stats.recordFrame(kinds[index], static_cast<uint32_t>(frame.size()));
    }

    app::GnssDemuxMeasurement stats{};
};

/** @brief 测试各角色独立峰值，并验证低占用不会覆盖历史值。 @note 主机单线程。 */
void checkSppRoles()
{
    spp_server_rx_peak_t peak{};
    spp_server_rx_peak_record(&peak, 120U);
    peak.role = SPP_SERVER_PEAK_PHONE;
    spp_server_rx_peak_record(&peak, 256U);
    spp_server_rx_peak_record(&peak, 32U);
    peak.role = SPP_SERVER_PEAK_ALARM;
    spp_server_rx_peak_record(&peak, 64U);
    assert(peak.role_hwm[SPP_SERVER_PEAK_PROBE] == 120U);
    assert(peak.role_hwm[SPP_SERVER_PEAK_PHONE] == 256U);
    assert(peak.role_hwm[SPP_SERVER_PEAK_ALARM] == 64U);
}

/** @brief 验证 GNSS App 环分类型峰值、超限与复位后读取。 @note 主机单线程。 */
void checkAppRing()
{
    std::array<uint8_t, 32U> storage{};
    const std::array<uint8_t, 8U> gga{};
    const std::array<uint8_t, 9U> sats{};
    const std::array<uint8_t, 10U> tooLong{};
    app::data::GnssAppRing ring{};
    uint8_t readerId = 0U;
    assert(ring.initTyped(storage, sats.size(), {}) == fw::Result::kOk);
    assert(ring.attach(3U, readerId) == fw::Result::kOk);
    assert(ring.write(0U, gga) == fw::Result::kOk);
    assert(ring.write(1U, sats) == fw::Result::kOk);
    assert(ring.write(1U, tooLong) == fw::Result::kInvalidArg);
    const auto peaks = ring.peaks();
    assert(peaks.hwm == gga.size() + sats.size() + 2U * fw::kFanoutTypedHeaderBytes);
    assert(peaks.maxRecord[0] == gga.size() && peaks.maxRecord[1] == sats.size());
    assert(peaks.oversize[0] == 0U && peaks.oversize[1] == 1U);
    ring.resetPeaks();
    assert(ring.peaks().hwm == peaks.hwm && ring.peaks().maxRecord[0] == 0U);
    assert(ring.peaks().oversize[1] == 0U);
    fw::FanoutView view{};
    assert(ring.peek(readerId, view) == fw::Result::kOk);
}

/** @brief 验证分流器在回放/清空前测到完整帧，并识别早拒绝的超长 UBX。 @note 主机单线程。 */
void checkDemux()
{
    demux::Demux dmx{};
    Sink sink{};
    std::array<uint8_t, 4096U> buf{};
    constexpr std::array decoders{&demux::nmea::kDecoder, &demux::ubx::kDecoder};
    assert(dmx.init(decoders, buf, sink) == demux::Error::kOk);
    // "$ABC*40" 的 XOR 校验为 0x40；UBX 空载荷的 class/id/len 均为零。
    constexpr std::array<uint8_t, 9U> nmea{'$', 'A', 'B', 'C', '*', '4', '0', '\r', '\n'};
    constexpr std::array<uint8_t, 8U> ubx{0xB5U, 0x62U, 0U, 0U, 0U, 0U, 0U, 0U};
    constexpr std::array<uint8_t, 6U> oversize{0xB5U, 0x62U, 0U, 0U, 0xFFU, 0xFFU};
    demux::FeedMeasurement measurement{};
    assert(demux::feedMeasured(dmx, nmea, measurement) == demux::Error::kOk);
    assert(measurement.highWater == nmea.size());
    assert(!dmx.busy());
    assert(demux::feedMeasured(dmx, ubx, measurement) == demux::Error::kOk);
    assert(sink.stats.maxFrame[0].load() == nmea.size());
    assert(sink.stats.maxFrame[3].load() == ubx.size());
    assert(demux::feedMeasured(dmx, oversize, measurement) == demux::Error::kOk);
    assert(measurement.tooLong == 1U && dmx.stats().resyncs == 1U);
    sink.stats.reset();
    assert(sink.stats.maxFrame[0].load() == 0U && sink.stats.maxFrame[3].load() == 0U);
}

/** @brief 验证 NTRIP 跨块成帧、CRC 拒绝与来源中断。 @note 主机单线程。 */
void checkNtrip()
{
    app::NtripRtcmPeak peak{};
    std::array<uint8_t, 8U> bytes{0xD3U, 0U, 2U, 0U, 0U, 0U, 0U, 0U};
    const auto crc = demux::crc::crc24q(std::span{bytes}.first<5U>());
    // 逐字节截取 CRC24Q。
    bytes[5] = static_cast<uint8_t>((crc >> 16U) & 0xFFU);
    bytes[6] = static_cast<uint8_t>((crc >> 8U) & 0xFFU);
    bytes[7] = static_cast<uint8_t>(crc & 0xFFU);
    const std::span frame{bytes};
    peak.observe(frame.first<2U>());
    assert(peak.maxFrame() == 0U);
    peak.observe(frame.subspan<2U>());
    assert(peak.maxFrame() == bytes.size());
    peak.resetPeak();
    peak.observe(frame.first<4U>());
    peak.discontinuity();
    peak.observe(frame.subspan<4U>());
    assert(peak.maxFrame() == 0U);
    bytes[4] ^= 1U;
    peak.observe(frame);
    assert(peak.maxFrame() == 0U);
}

/** @brief 验证相位环覆盖、拒绝重复低点、复位后的采样低点与跨窗口拒绝。 @note 主机单线程。 */
void checkHeapHistory()
{
    app::HeapPhaseHistory history{};
    const auto oldEpoch = history.epoch();
    for (uint32_t i = 0U; i < 7U; ++i) {
        history.record(oldEpoch, {.uptimeMs = i * 50U, .bootMin = 80U, .free = 100U - i});
    }
    history.record(oldEpoch, {.bootMin = 80U, .free = 94U});
    history.record(oldEpoch, {.bootMin = 79U, .free = 95U});
    assert(history.size() == 4U);
    for (size_t i = 0U; i < history.size(); ++i) {
        assert(history.at(i).free == 97U - i);
        assert(history.at(i).uptimeMs == (i + 3U) * 50U);
    }
    history.reset(120U);
    const auto epoch = history.epoch();
    history.record(epoch, {.bootMin = 79U, .free = 120U});
    history.record(oldEpoch, {.bootMin = 79U, .free = 93U});
    assert(history.size() == 0U);
    // 复位后下降，但仍高于复位前采样低点及开机以来低水位。
    history.record(epoch, {.bootMin = 79U, .free = 119U});
    assert(history.size() == 1U && history.at(0U).free == 119U && history.at(0U).bootMin == 79U);
}

} // namespace

/** @brief 运行 M1d 的主机回归。 @retval 0 全部断言满足。 */
int main()
{
    checkSppRoles();
    checkAppRing();
    checkDemux();
    checkNtrip();
    checkHeapHistory();
    return 0;
}
