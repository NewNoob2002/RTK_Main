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
#include "modules/storage/StorageModule.hpp"
#include "rtos/EspStatus.hpp"

namespace app {

using detail::isValidRateHz;
using detail::kBaudMax;
using detail::kBaudMin;
using detail::readU32;
using detail::traceGnssSub;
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

fw::Result GnssModule::loadRate(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.empty() || !isValidRateHz(in[0])) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.ensureRoverCfg().rateHz = in[0];
    appContext().gnss.rate_loaded_ = true;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveRate(const void * /*obj*/, std::span<uint8_t> out, size_t &len) noexcept
{
    if (out.empty()) {
        return fw::Result::kInvalidArg;
    }
    const auto &gnss = appContext().gnss;
    out[0] = (gnss.rate_loaded_ && gnss.rover_cfg_.has_value())
                 ? gnss.rover_cfg_->rateHz
                 : static_cast<uint8_t>(CONFIG_RTK_GNSS_RATE_HZ);
    len = 1U;
    return fw::Result::kOk;
}

fw::Result GnssModule::loadGsv(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.empty() || (in[0] > 1U)) {
        return fw::Result::kInvalidArg;
    }
    appContext().gnss.ensureRoverCfg().gsv = (in[0] != 0U);
    appContext().gnss.gsv_loaded_ = true;
    return fw::Result::kOk;
}

fw::Result GnssModule::saveGsv(const void * /*obj*/, std::span<uint8_t> out, size_t &len) noexcept
{
    if (out.empty()) {
        return fw::Result::kInvalidArg;
    }
    const auto &gnss = appContext().gnss;
    out[0] =
        (gnss.gsv_loaded_ && gnss.rover_cfg_.has_value()) ? (gnss.rover_cfg_->gsv ? 1U : 0U) : 1U;
    len = 1U;
    return fw::Result::kOk;
}

/** @brief 加载 v2 或一次性转换 v1。 @param in: NVS 字节。 @retval 读取结果。 */
fw::Result GnssModule::loadOut(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    auto &gnss = appContext().gnss;
    gnss.out_cfg_ = {};
    const auto &rover = gnss.ensureRoverCfg();
    gnss.out_migration_pending_ = fw::isOk(
        data::GnssOutConfig::migrate(in, gnss.rate_loaded_ ? rover.rateHz : CONFIG_RTK_GNSS_RATE_HZ,
                                     !gnss.gsv_loaded_ || rover.gsv, gnss.out_cfg_));
    if (gnss.out_migration_pending_) {
        return fw::Result::kOk;
    }
    const auto decoded = data::GnssOutConfig::decode(in, gnss.out_cfg_);
    if (!fw::isOk(decoded)) {
        traceGnssSub(GnssSubTrace::kOutCfg, 0U, 1U);
    }
    return decoded;
}

/** @brief 持久化当前覆盖表。 @param[out] out: NVS 字节缓冲。 @param[out] len: 编码长度。 @retval 写入结果。 */
fw::Result GnssModule::saveOut(const void * /*obj*/, std::span<uint8_t> out, size_t &len) noexcept
{
    return appContext().gnss.out_cfg_.encode(out, len);
}

void GnssModule::publishGgaGateStatus() noexcept
{
    const auto st =
        gga_gate_.has_value()
            ? gga_gate_->stats()
            : ::gnss::GgaGateStats{
                  .enabled = gga_gate_cfg_.enabled,
                  .blocked = false,
                  .minSats = gga_gate_min_sats_loaded_ ? gga_gate_cfg_.minSats
                                                       : ::gnss::GgaGateConfig::kDefaultMinSats,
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

fw::Result GnssModule::loadGgaGate(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.empty() || (in[0] > 1U)) {
        return fw::Result::kInvalidArg;
    }
    auto &gnss = appContext().gnss;
    gnss.gga_gate_cfg_.enabled = (in[0] != 0U);
    gnss.gga_gate_enabled_loaded_ = true;
    if (gnss.gga_gate_.has_value()) {
        if (!gnss.gga_gate_min_sats_loaded_) {
            gnss.gga_gate_cfg_.minSats = ::gnss::GgaGateConfig::kDefaultMinSats;
            gnss.gga_gate_min_sats_loaded_ = true;
        }
        static_cast<void>(gnss.gga_gate_->setConfig(gnss.gga_gate_cfg_));
        gnss.publishGgaGateStatus();
    }
    return fw::Result::kOk;
}

fw::Result GnssModule::saveGgaGate(const void * /*obj*/, std::span<uint8_t> out,
                                   size_t &len) noexcept
{
    if (out.empty()) {
        return fw::Result::kInvalidArg;
    }
    const auto &gnss = appContext().gnss;
    out[0] = (gnss.gga_gate_enabled_loaded_ && gnss.gga_gate_cfg_.enabled) ? 1U : 0U;
    len = 1U;
    return fw::Result::kOk;
}

fw::Result GnssModule::loadGgaMinSats(void * /*obj*/, std::span<const uint8_t> in) noexcept
{
    if (in.empty() || (in[0] > ::gnss::GgaGateConfig::kMaxMinSats)) {
        return fw::Result::kInvalidArg;
    }
    auto &gnss = appContext().gnss;
    gnss.gga_gate_cfg_.minSats = in[0];
    gnss.gga_gate_min_sats_loaded_ = true;
    if (gnss.gga_gate_.has_value()) {
        static_cast<void>(gnss.gga_gate_->setConfig(gnss.gga_gate_cfg_));
        gnss.publishGgaGateStatus();
    }
    return fw::Result::kOk;
}

fw::Result GnssModule::saveGgaMinSats(const void * /*obj*/, std::span<uint8_t> out,
                                      size_t &len) noexcept
{
    if (out.empty()) {
        return fw::Result::kInvalidArg;
    }
    const auto &gnss = appContext().gnss;
    out[0] = gnss.gga_gate_min_sats_loaded_ ? gnss.gga_gate_cfg_.minSats
                                            : ::gnss::GgaGateConfig::kDefaultMinSats;
    len = 1U;
    return fw::Result::kOk;
}

} // namespace app
