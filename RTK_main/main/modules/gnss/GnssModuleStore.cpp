// GNSS 模块 NVS 绑定：型号/波特率/频率/GSV/输出配置的编解码（ADR-0011 存储分层）。
// 线程：init() 启动前单线程；start()/wait()/poll()/onCommand 仅 kIo 任务；keys/load/save 由 storage 与 kIo 调用。
// 均非 ISR；不分配堆。实时路径只用 GnssTrace；文本诊断经 FW_LOG*（ADR-0009 §2.12）：状态变化 I，逐帧/逐句 D。

#include "modules/gnss/GnssModule.hpp"
#include "modules/gnss/GnssModulePrivate.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "freertos/task.h"

#include "AppContext.hpp"
#include "def/GnssDef.hpp"
#include "def/GnssSubDef.hpp"
#include "demux/decoders/Nmea.hpp"
#include "demux/decoders/Rtcm3.hpp"
#include "demux/decoders/UnicoreHash.hpp"
#include "fw/Status.hpp"
#include "fw/Log.hpp"
#include "fw/Tlog.hpp"
#include "gnss/Receiver.hpp"
#include "modules/gnss/GnssKeys.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "rtos/EspStatus.hpp"

namespace app {

using detail::isValidRateHz;
using detail::kBaudMax;
using detail::kBaudMin;
using detail::readU32;
using detail::writeU32;

fw::Result GnssModule::loadFamily(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.empty()) {
        return fw::Result::kInvalidArg;
    }
    // 家族号越界（旧格式或损坏）由 familyFromU8() 报告，避免手工维护上限。
    const std::optional<::gnss::Family> family = ::gnss::familyFromU8(in[0]);
    if (!family.has_value()) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.hint_.family = *family;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveFamily(const void * /*obj*/, std::span<uint8_t> out,
                                  size_t &len) noexcept
{
    if (out.empty()) {
        return fw::Result::kInvalidArg;
    }
    out[0] = static_cast<uint8_t>(appContext().gnss.hint_.family);
    len = 1U;
    return fw::Result::kOk;
}

fw::Result GnssModule::loadModel(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.empty()) {
        return fw::Result::kInvalidArg;
    }
    const std::optional<::gnss::Model> model = ::gnss::modelFromU8(in[0]);
    if (!model.has_value()) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.hint_.model = *model;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveModel(const void * /*obj*/, std::span<uint8_t> out, size_t &len) noexcept
{
    if (out.empty()) {
        return fw::Result::kInvalidArg;
    }
    out[0] = static_cast<uint8_t>(appContext().gnss.hint_.model);
    len = 1U;
    return fw::Result::kOk;
}

fw::Result GnssModule::loadBaud(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.size() < 4U) {
        return fw::Result::kInvalidArg;
    }
    const uint32_t baud = readU32(in);
    if ((baud != 0U) && ((baud < kBaudMin) || (baud > kBaudMax))) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.hint_.baud = baud;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveBaud(const void * /*obj*/, std::span<uint8_t> out, size_t &len) noexcept
{
    if (out.size() < 4U) {
        return fw::Result::kInvalidArg;
    }
    writeU32(appContext().gnss.hint_.baud, out);
    len = 4U;
    return fw::Result::kOk;
}

fw::Result GnssModule::loadUserBaud(void *, std::span<const uint8_t> in) noexcept
{
    if (in.size() != sizeof(uint32_t)) {
        return fw::Result::kInvalidArg;
    }
    const uint32_t baud = readU32(in);
    if (!gnss_store::validUserBaud(baud) && baud != CONFIG_RTK_GNSS_DEFAULT_BAUD) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.preferred_baud_ = baud;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveUserBaud(const void *, std::span<uint8_t> out, size_t &len) noexcept
{
    if (out.size() < sizeof(uint32_t)) {
        return fw::Result::kNoSpace;
    }
    const uint32_t baud = appContext().gnss.preferred_baud_;
    writeU32(baud == 0U ? CONFIG_RTK_GNSS_DEFAULT_BAUD : baud, out);
    len = sizeof(uint32_t);
    return fw::Result::kOk;
}

namespace {

/**
 * @brief 校验完整用户配置及输出表的长度和 CRC。
 * @param bytes: 持久化字节。
 * @param[out] record: 字节布局。
 * @param[out] out: 已解码输出表。
 * @retval true 整条记录有效。
 * @note 纯函数，调用方仅在成功后发布结果。
 */
bool decodeConfigRecord(std::span<const uint8_t> bytes, gnss_store::ConfigRecord &record,
                        data::GnssOutConfig &out) noexcept
{
    if (bytes.size() != sizeof(record)) {
        return false;
    }
    std::array<uint8_t, sizeof(record)> raw{};
    std::ranges::copy(bytes, raw.begin());
    record = std::bit_cast<gnss_store::ConfigRecord>(raw);
    return isValidRateHz(record.rate) && record.gsv <= 1U && record.ggaGate <= 1U &&
           record.ggaMinSats <= ::gnss::GgaGateConfig::kMaxMinSats &&
           record.outLen <= record.out.size() &&
           fw::isOk(data::GnssOutConfig::decode(std::span{record.out}.first(record.outLen), out));
}

} // namespace

bool gnss_store::validConfigRecord(std::span<const uint8_t> bytes) noexcept
{
    ConfigRecord record{};
    data::GnssOutConfig out{};
    return decodeConfigRecord(bytes, record, out);
}

fw::Result GnssModule::loadConfigRecord(void *, std::span<const uint8_t> in) noexcept
{
    gnss_store::ConfigRecord record{};
    data::GnssOutConfig out{};
    if (!decodeConfigRecord(in, record, out)) {
        return fw::Result::kInvalidArg;
    }
    auto &gnss = appContext().gnss;
    auto &rover = gnss.ensureRoverCfg();
    rover.rateHz = record.rate;
    rover.gsv = record.gsv != 0U;
    gnss.gga_gate_cfg_ = {.enabled = record.ggaGate != 0U, .minSats = record.ggaMinSats};
    gnss.out_cfg_ = out;
    gnss.user_config_loaded_ = true;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveUserConfig(uint8_t rate, bool gsv, const data::GnssOutConfig &out,
                                      const ::gnss::GgaGateConfig &gate) noexcept
{
    gnss_store::ConfigRecord record{};
    record.rate = rate;
    record.gsv = gsv ? 1U : 0U;
    record.ggaGate = gate.enabled ? 1U : 0U;
    record.ggaMinSats = gate.minSats;
    size_t len = 0U;
    const auto encoded = out.encode(record.out, len);
    if (!fw::isOk(encoded)) {
        return encoded;
    }
    record.outLen = static_cast<uint8_t>(len); // 编码长度不超过 106 字节。
    const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(record)>>(record);
    return store::writeBlob(gnss_store::kConfigRecordKey, bytes) == ESP_OK ? fw::Result::kOk
                                                                           : fw::Result::kIoError;
}

fw::Result GnssModule::saveUserConfig() noexcept
{
    const auto &rover = ensureRoverCfg();
    return saveUserConfig(rover.rateHz, rover.gsv, out_cfg_, gga_gate_cfg_);
}

void GnssModule::publishGgaGateStatus() noexcept
{
    const auto st = gga_gate_.has_value() ? gga_gate_->stats()
                                          : ::gnss::GgaGateStats{
                                                .enabled = gga_gate_cfg_.enabled,
                                                .blocked = false,
                                                .minSats = gga_gate_cfg_.minSats,
                                                .ggaBlocked = 0U,
                                                .gateTrans = 0U,
                                            };
    ctx().data.ggaGateStatus.write({
        .enabled = st.enabled,
        .blocked = st.blocked,
        .minSats = st.minSats,
        .ggaBlocked = st.ggaBlocked,
        .gateTrans = st.gateTrans,
    });
    ctx().data.ggaAllowedFlag.store(!st.enabled || !st.blocked, std::memory_order_release);
}

} // namespace app
