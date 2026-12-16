// host 验证：GNSS 输出配置（gnss/out blob）、输出计划推导、最新句缓存与超限查询、订阅降采样与断连清空。
// 线程：仅主机单线程测试运行，不依赖 FreeRTOS 或硬件。

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string_view>

#include "core/services/GnssService.hpp"
#include "data/GnssOutput.hpp"
#include "data/GnssAppRing.hpp"
#include "esp_task_wdt.h"
#include "freertos/task.h"
#include "fw/FanoutRing.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "modules/gnss/GnssConsoleValue.hpp"
#include "AppContext.hpp"
#include "app/SettingsBackend.hpp"
#include "modules/net/MqttProto.hpp"
#include "settings/Registry.hpp"
#include "web_proto/Writer.hpp"
#include "modules/gnss/GnssMaintenance.hpp"

/** @brief 供真实存储键表引用的主机错误名。 */
extern "C" const char *esp_err_to_name(esp_err_t error)
{
    return error == ESP_OK ? "OK" : "FAIL";
}

/** @brief 返回测试线程当前绑定的 FreeRTOS 任务句柄。 @retval 当前句柄。 */
extern "C" TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return fake_current_task;
}

/** @brief 在主机上模拟空闲栈查询。 @param task: 未使用。 @retval 0。 */
extern "C" UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t /*task*/)
{
    return 0U;
}

/** @brief 在主机上模拟看门狗订阅。 @param task: 未使用。 @retval ESP_OK。 */
extern "C" esp_err_t esp_task_wdt_add(TaskHandle_t /*task*/)
{
    return ESP_OK;
}

/** @brief 在主机上模拟喂狗。 @retval ESP_OK。 */
extern "C" esp_err_t esp_task_wdt_reset(void)
{
    return ESP_OK;
}

void testGnssFactoryReset();
void testGnssPhonePpp();
void testBaseKeysAndCommandDispatch();
void testGnssTargetBaudPolicy();
void testGgaGateNvsAndModuleFlow();
void testGnssSettingsBusAndGgaPersist();
void testGnssF9pEndToEnd();

namespace {

void check_impl(bool cond, const char *expr, int line) noexcept
{
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check_impl((expr), #expr, __LINE__)

/** @brief 校验默认表、周期选择和按型号过滤覆盖。 */
void testOutputPlan() noexcept
{
    using namespace app::data;
    namespace gn = ::gnss;
    constexpr auto kGga = gn::outputMsgId(gn::OutputMsg::kGga);
    constexpr auto kGsa = gn::outputMsgId(gn::OutputMsg::kGsa);
    constexpr auto kGsv = gn::outputMsgId(gn::OutputMsg::kGsv);
    constexpr auto kSats = gn::outputMsgId(gn::OutputMsg::kSatsInfo);
    constexpr auto kHeading = gn::outputMsgId(gn::OutputMsg::kHeading);

    GnssOutConfig cfg{};
    const auto um = outputCatalog(gn::Model::kUm980);
    const auto cm = outputCatalog(gn::Model::kCm680);
    CHECK(gn::findMsg(um, kSats) != nullptr && gn::findMsg(cm, kSats) == nullptr);
    CHECK(gn::findMsg(cm, kHeading) == nullptr);
    CHECK(gn::findMsg(cm, gn::kBestPosId)->defaultPeriodMs == 500U);
    CHECK(gn::findMsg(cm, 1005U)->defaultPeriodMs == 1000U);
    CHECK(gn::findMsg(cm, 1033U)->defaultPeriodMs == 10000U);
    CHECK(gn::findMsg(gn::lg290pCatalog(), kGsv)->defaultPeriodMs == 1000U);
    CHECK(findOutputName(cm, "gGa") == gn::findMsg(cm, kGga));

    const auto umPlan = makeOutputPlan(cfg, gn::Model::kUm980, 10U, 2U);
    const auto cmPlan = makeOutputPlan(cfg, gn::Model::kCm680, 2U, 1U);
    CHECK(gn::catalogPlanPeriod(umPlan, gn::catalogSlot(kGga)) == 500U);
    CHECK(gn::catalogPlanPeriod(umPlan, gn::catalogSlot(kGsa)) == 500U);
    CHECK(gn::catalogPlanPeriod(umPlan, gn::catalogSlot(kSats)) == 3000U);
    CHECK(gn::catalogPlanPeriod(umPlan, gn::catalogSlot(gn::kBaseInfoId)) == 5000U);
    const auto f9pPlan = makeOutputPlan(cfg, gn::Model::kZedF9p, 5U, 1U);
    CHECK(gn::catalogPlanPeriod(f9pPlan, gn::catalogSlot(gn::kNavSatId)) == 1000U);
    CHECK(gn::catalogPlanPeriod(f9pPlan, gn::catalogSlot(kGga)) == 200U);
    CHECK(gn::catalogPlanPeriod(cmPlan, gn::catalogSlot(kGsa)) == 1000U);
    CHECK(gn::catalogPlanPeriod(cmPlan, gn::catalogSlot(kGsv)) == 1000U);
    CHECK(gn::catalogPlanPeriod(cmPlan, gn::catalogSlot(gn::kBestPosId)) == 500U);
    CHECK(gn::catalogPlanPeriod(cmPlan, gn::catalogSlot(1005U)) == 0U);

    // RTCM 槽紧随非 RTCM 目录，首末项都通过控制器使用的周期访问器读回。
    constexpr size_t kFirstRtcmSlot = gn::catalogSlot(1005U);
    constexpr size_t kLastRtcmSlot = gn::catalogSlot(1127U);
    static_assert(kFirstRtcmSlot == gn::kCatalogNonRtcmCount);
    static_assert(kLastRtcmSlot == gn::kCatalogSlotCount - 1U);
    auto rtcmPlan = cmPlan;
    rtcmPlan.extraPeriodMs[kFirstRtcmSlot - gn::kOutputMsgCount] = 1000U;
    rtcmPlan.extraPeriodMs[kLastRtcmSlot - gn::kOutputMsgCount] = 5000U;
    CHECK(gn::catalogPlanPeriod(rtcmPlan, kFirstRtcmSlot) == 1000U);
    CHECK(gn::catalogPlanPeriod(rtcmPlan, kLastRtcmSlot) == 5000U);
    CHECK(gn::catalogPlanPeriod(rtcmPlan, gn::catalogSlot(gn::kBestPosId)) == 500U);

    CHECK(fw::isOk(cfg.set(kSats, 3000U)));
    CHECK(fw::isOk(cfg.set(kGsv, 0U)));
    CHECK(cfg.ignored(um) == 0U && cfg.ignored(cm) == 1U);
    CHECK(gn::catalogPlanPeriod(makeOutputPlan(cfg, gn::Model::kCm680, 2U, 1U),
                                gn::catalogSlot(kGsv)) == 0U);
    CHECK(gn::catalogPlanPeriod(makeOutputPlan(cfg, gn::Model::kUm980, 2U, 1U),
                                gn::catalogSlot(kSats)) == 3000U);
    CHECK(fw::isOk(cfg.set(kGsv, kUseOutputDefault)));
    CHECK(!cfg.period(kGsv).has_value());
    CHECK(gn::catalogSlot(0U) == gn::kCatalogSlotCount);
    CHECK(gn::catalogSlot(UINT16_MAX) == gn::kCatalogSlotCount);
    CHECK(gn::catalogIdAt(gn::kCatalogSlotCount) == 0U);
    CHECK(gn::catalogPlanPeriod(cmPlan, gn::catalogSlot(UINT16_MAX)) == 0U);
    CHECK(gn::catalogPlanPeriod(umPlan, gn::catalogSlot(gn::kBestPosId)) == 0U);
    CHECK(gn::findMsg(cm, kGsa)->defaultPeriodMs == 1000U);
    uint32_t parsed = 0U;
    CHECK(parseOutputPeriod("0.050", parsed) && parsed == 50U);
    CHECK(parseOutputPeriod("default", parsed) && parsed == kUseOutputDefault);
    CHECK(!parseOutputPeriod("1.0001", parsed) && !parseOutputPeriod("129", parsed));
}

/** @brief 跨型号、历元不整除和 v1 大周期使用合法非零档，保留原始覆盖。 */
void testOutputPeriodFallback() noexcept
{
    using namespace app::data;
    namespace gn = ::gnss;
    constexpr auto kGga = gn::outputMsgId(gn::OutputMsg::kGga);
    constexpr auto kGsv = gn::outputMsgId(gn::OutputMsg::kGsv);
    GnssOutConfig cfg{};
    CHECK(fw::isOk(cfg.set(kGga, 10000U)));
    CHECK(fw::isOk(cfg.set(kGsv, 4500U)));
    const auto um = makeOutputPlan(cfg, gn::Model::kUm980, 2U, 2U);
    const auto cm = makeOutputPlan(cfg, gn::Model::kCm680, 2U, 1U);
    const auto f9p = makeOutputPlan(cfg, gn::Model::kZedF9p, 5U, 1U);
    CHECK(gn::catalogPlanPeriod(um, gn::catalogSlot(kGga)) == 10000U);
    CHECK(gn::catalogPlanPeriod(cm, gn::catalogSlot(kGga)) == 5000U);
    CHECK(gn::catalogPlanPeriod(f9p, gn::catalogSlot(kGga)) == 1000U);
    CHECK(gn::catalogPlanPeriod(f9p, gn::catalogSlot(kGsv)) == 5000U);
    CHECK(cfg.period(kGsv) == 4500U && cfg.period(kGga) == 10000U);

    const std::array<uint8_t, 8U> legacy{1U, 1U, 128U, 0U, 0U, 0U, 0U, 0U};
    CHECK(fw::isOk(GnssOutConfig::migrate(legacy, 2U, true, cfg)));
    const auto migrated = makeOutputPlan(cfg, gn::Model::kCm680, 2U, 1U);
    CHECK(cfg.period(kGga) == 128000U);
    CHECK(gn::catalogPlanPeriod(migrated, gn::catalogSlot(kGga)) == 5000U);
    CHECK(gn::catalogPlanPeriod(migrated, gn::catalogSlot(kGsv)) == 0U);
}

/** @brief 覆盖 v1 迁移、v2 损坏及回滚旧固件的读取条件。 */
void testOutConfigAndNvsBlob() noexcept
{
    using app::data::GnssOutConfig;
    using gnss::OutputMsg;
    constexpr auto kGga = gnss::outputMsgId(OutputMsg::kGga);
    constexpr auto kGsv = gnss::outputMsgId(OutputMsg::kGsv);
    constexpr auto kSats = gnss::outputMsgId(OutputMsg::kSatsInfo);
    constexpr auto kGsa = gnss::outputMsgId(OutputMsg::kGsa);
    constexpr auto kGst = gnss::outputMsgId(OutputMsg::kGst);
    const std::array<uint8_t, 8U> legacy{1U, 0x37U, 1U, 128U, 1U, 0U, 2U, 253U};
    GnssOutConfig cfg{};
    CHECK(fw::isOk(GnssOutConfig::migrate(legacy, 5U, false, cfg)));
    CHECK(cfg.period(kGga) == 200U && cfg.period(kGsv) == 0U && cfg.period(kGst) == 0U);
    CHECK(cfg.period(kSats) == 128000U && cfg.period(kGsa) == 3000U);
    auto invalid = legacy;
    invalid[1] = 0xFFU;
    CHECK(GnssOutConfig::migrate(invalid, 5U, false, cfg) == fw::Result::kInvalidArg);
    CHECK(cfg.period(kGsa) == 3000U);

    std::array<uint8_t, GnssOutConfig::kBlobBytes> blob{};
    size_t len = 0U;
    CHECK(fw::isOk(cfg.encode(blob, len)));
    CHECK(blob[0] == 2U && len != GnssOutConfig::kLegacyBlobBytes); // v1 固件拒绝。
    GnssOutConfig decoded{};
    CHECK(fw::isOk(GnssOutConfig::decode(std::span{blob}.first(len), decoded)) && decoded == cfg);
    auto bad = blob;
    bad[0] = 0x99U;
    CHECK(GnssOutConfig::decode(std::span{bad}.first(len), decoded) == fw::Result::kInvalidArg);
    bad = blob;
    bad[3] ^= 1U;
    CHECK(GnssOutConfig::decode(std::span{bad}.first(len), decoded) == fw::Result::kInvalidArg);
    CHECK(GnssOutConfig::decode(std::span{blob}.first(len - 1U), decoded) ==
          fw::Result::kInvalidArg);
    CHECK(decoded == cfg);

    static constexpr fw::StoreKey kOutKey{
        .ns = "gnss",
        .key = "out",
        .type = fw::StoreType::kBlob,
        .maxSize = GnssOutConfig::kBlobBytes,
        .help = "out",
    };
    CHECK(app::store::writeBlob(kOutKey, std::span{blob}.first(len)) == ESP_OK);
    std::array<uint8_t, GnssOutConfig::kBlobBytes> readback{};
    size_t readLen = 0U;
    CHECK(app::store::readBlob(kOutKey, readback, readLen) == ESP_OK);
    CHECK(readLen == len && readback == blob);

    // N5 前保存的 v2 字节覆盖 SATSINFOA、BESTPOSB、GLL、VTG、ZDA 和 RTCM1005。
    constexpr std::array<uint8_t, 30U> kLegacyV2{
        0x02U, 0x06U, 0x02U, 0x00U, 0x00U, 0x00U, 0x08U, 0x40U, 0x1FU, 0x00U,
        0x09U, 0x80U, 0x3EU, 0x00U, 0x0AU, 0x00U, 0x7DU, 0x00U, 0x0BU, 0x80U,
        0x3EU, 0x00U, 0xEDU, 0x83U, 0x3EU, 0x00U, 0x0CU, 0x97U, 0x3BU, 0xD8U,
    };
    CHECK(fw::isOk(GnssOutConfig::decode(kLegacyV2, decoded)));
    CHECK(decoded.period(kSats) == 0U && decoded.period(gnss::kBestPosId) == 500U);
    CHECK(decoded.period(gnss::kGllId) == 1000U && decoded.period(gnss::kVtgId) == 2000U &&
          decoded.period(gnss::kZdaId) == 1000U && decoded.period(1005U) == 1000U);
    CHECK(!decoded.period(gnss::kBaseInfoId) && !decoded.period(gnss::kNavSatId));
    CHECK(fw::isOk(decoded.encode(blob, len)) &&
          std::ranges::equal(std::span{blob}.first(len), kLegacyV2));

    const auto plan = app::data::makeOutputPlan(decoded, gnss::Model::kUm980, 1U, 2U);
    CHECK(gnss::catalogPlanPeriod(plan, gnss::catalogSlot(kSats)) == 0U);
    CHECK(gnss::catalogPlanPeriod(plan, gnss::catalogSlot(gnss::kBestPosId)) == 500U);
    CHECK(gnss::catalogPlanPeriod(plan, gnss::catalogSlot(gnss::kGllId)) == 1000U);
    CHECK(gnss::catalogPlanPeriod(plan, gnss::catalogSlot(gnss::kVtgId)) == 2000U);
    CHECK(gnss::catalogPlanPeriod(plan, gnss::catalogSlot(gnss::kZdaId)) == 1000U);
    CHECK(gnss::catalogPlanPeriod(plan, gnss::catalogSlot(gnss::kBaseInfoId)) == 5000U);
}

/** @brief 验证旧手机查询限制、原始帧容量及各槽的超限统计。 */
void testLatestCacheAndQueryCaps() noexcept
{
    app::data::GnssLatestCache cache{};
    cache.bindLock(fw::kNoLock);
    std::array<uint8_t, app::data::kGnssLatestTotalBytes> cacheBuf{};
    CHECK(fw::isOk(cache.init(cacheBuf)));

    std::array<uint8_t, 256U> queryBuf{};
    // 无缓存时不命中且不计 oversize。
    auto q0 = cache.query(0U, queryBuf);
    CHECK(!q0.ok && !q0.oversize && (q0.len == 0U));

    // GGA 上限 256 B：256 B 成功，257 B 丢弃并计 oversizeDrops。
    std::array<uint8_t, 257U> gga{};
    gga.fill(static_cast<uint8_t>('G'));
    CHECK(cache.update(0U, std::span<const uint8_t>{gga}.first(256U)));
    q0 = cache.query(0U, queryBuf);
    CHECK(q0.ok && !q0.oversize && (q0.len == 256U));
    CHECK(cache.snapshot()[0].oversizeDrops == 0U);

    CHECK(!cache.update(0U, gga));
    CHECK(cache.snapshot()[0].oversizeDrops == 1U);

    // HEADINGA（1024 B 上限）与 SATSINFOA（4096 B 上限）：更新 >256 B 后查询不截断，返回 oversize=true。
    std::array<uint8_t, 300U> heading{};
    heading.fill(static_cast<uint8_t>('H'));
    CHECK(cache.update(2U, heading));
    const auto qh = cache.query(2U, queryBuf);
    CHECK(!qh.ok && qh.oversize && (qh.len == 0U));

    std::array<uint8_t, 4096U> sats{};
    sats.fill(static_cast<uint8_t>('S'));
    CHECK(cache.update(1U, sats));
    CHECK(cache.snapshot()[1].oversizeDrops == 0U);
    const auto qs = cache.query(1U, queryBuf);
    CHECK(!qs.ok && qs.oversize && (qs.len == 0U));
    CHECK(cache.snapshot()[1].queryOversize == 1U);

    std::array<uint8_t, 4097U> satsOver{};
    satsOver.fill(static_cast<uint8_t>('S'));
    CHECK(!cache.update(1U, satsOver));
    CHECK(cache.snapshot()[1].oversizeDrops == 1U);

    constexpr uint8_t kGsv = static_cast<uint8_t>(gnss::OutputMsg::kGsv);
    static_assert(kGsv == 6U);
    CHECK(!cache.update(kGsv, std::span{gga}.first(1U)));
    CHECK(!cache.update(kGsv, gga));
    const auto gsv = cache.query(kGsv, queryBuf);
    CHECK(!gsv.ok && !gsv.oversize && gsv.len == 0U);
    const auto gsvStats = cache.snapshot()[kGsv];
    CHECK(gsvStats.cap == 0U && gsvStats.len == 0U && gsvStats.updates == 0U);
    CHECK(gsvStats.oversizeDrops == 0U && gsvStats.queryOversize == 0U);

    constexpr uint8_t kBaseInfo = static_cast<uint8_t>(gnss::OutputMsg::kBaseInfo);
    constexpr uint8_t kNavSat = static_cast<uint8_t>(gnss::OutputMsg::kNavSat);
    static_assert(kBaseInfo == 7U && kNavSat == 8U);
    static_assert(app::data::kGnssLatestTotalBytes == 1792U);
    std::array<uint8_t, 256U> base{};
    base.fill('B');
    CHECK(cache.update(kBaseInfo, base));
    CHECK(!cache.update(kBaseInfo, gga));
    CHECK(cache.query(kBaseInfo, std::span{queryBuf}.first(255U)).oversize);

    constexpr uint8_t kSatsInfo = static_cast<uint8_t>(gnss::OutputMsg::kSatsInfo);
    constexpr std::array<uint8_t, 2U> kAscii{'#', 'S'};
    constexpr std::array<uint8_t, 2U> kUbx{0xB5U, 0x62U};
    CHECK(cache.update(kSatsInfo, kAscii));
    CHECK(cache.update(kNavSat, kUbx));
    CHECK(cache.query(kNavSat, queryBuf).len == kUbx.size() &&
          std::ranges::equal(std::span{queryBuf}.first(kUbx.size()), kUbx));
    CHECK(!cache.query(kSatsInfo, queryBuf).ok);
    CHECK(cache.update(kSatsInfo, kAscii));
    CHECK(cache.query(kSatsInfo, queryBuf).len == kAscii.size() &&
          std::ranges::equal(std::span{queryBuf}.first(kAscii.size()), kAscii));
    CHECK(!cache.query(kNavSat, queryBuf).ok);

    std::array<uint8_t, 3073U> navSat{};
    CHECK(!cache.update(kNavSat, navSat));
    CHECK(cache.query(kSatsInfo, queryBuf).ok);
    CHECK(cache.update(kNavSat, std::span{navSat}.first(3072U)));
    CHECK(!cache.query(kSatsInfo, queryBuf).ok);
    std::array<uint8_t, 3072U> readback{};
    readback.fill(0xFFU);
    const auto result = cache.query(kNavSat, readback);
    CHECK(!result.ok && result.oversize && result.len == 0U);
    CHECK(std::ranges::all_of(readback, [](uint8_t byte) { return byte == 0xFFU; }));
    CHECK(cache.query(kBaseInfo, queryBuf).ok && queryBuf == base);
    const auto stats = cache.snapshot();
    CHECK(stats[kBaseInfo].len == 256U && stats[kBaseInfo].oversizeDrops == 1U);
    CHECK(stats[kNavSat].cap == 3072U && stats[kNavSat].len == 3072U &&
          stats[kNavSat].updates == 2U);
    CHECK(stats[kNavSat].oversizeDrops == 1U && stats[kNavSat].queryOversize == 1U);
    CHECK(stats[kSatsInfo].len == 0U && cache.maxLengths()[kNavSat] == 3072U);
    cache.invalidateSharedFrames();
    CHECK(!cache.query(kSatsInfo, queryBuf).ok && !cache.query(kNavSat, queryBuf).oversize);
    CHECK(cache.snapshot()[kNavSat].len == 0U && cache.snapshot()[kNavSat].updates == 2U);
    CHECK(cache.query(kBaseInfo, queryBuf).ok);
    CHECK(core::services::GnssService::typeIndexOf(0x05U) == kSatsInfo);
    CHECK(!core::services::GnssService::typeIndexOf(gnss::kNavSatId));
    CHECK(!core::services::GnssService::typeIndexOf(gnss::kBaseInfoId));
}

void testSubscriptionAndAppRing() noexcept
{
    app::data::GnssAppSubState sub{};
    sub.bindLock(fw::kNoLock);

    std::array<uint32_t, app::data::kGnssAppMsgCount> periods{1000U, 5000U, 0U, 0U, 0U, 0U};
    sub.setSubscription((1U << 0U) | (1U << 1U), periods);
    CHECK(sub.snapshot().activeMask == 3U && sub.snapshot().periodsMs == periods);

    sub.addTxSent(0U);
    sub.addSkipped({1U});
    sub.addRingOversize(1U);
    sub.setQueryOversizeTotal(2U);

    // App FanoutRing（4096 B，maxRecord=4093）：4093 B 可写入读出，4094 B 触发 oversizeDrop。
    std::array<uint8_t, 4096U> backing{};
    fw::FanoutRing ring{};
    const size_t maxPayload = 4096U - fw::kFanoutTypedHeaderBytes;
    CHECK(fw::isOk(ring.initTyped(backing, maxPayload, fw::kNoLock)));
    uint8_t readerId = 0U;
    CHECK(fw::isOk(ring.attach(0U, readerId)));

    static std::array<uint8_t, 4093U> frame{};
    frame.fill(static_cast<uint8_t>('A'));
    // 未订阅时写侧不入环，记 noSubscriber。
    CHECK(ring.write(0U, std::span<const uint8_t>{frame}.first(32U)) == fw::Result::kOk);
    CHECK(ring.typedWriterStats().noSubscriber == 1U);

    // 订阅后 4093 B 成功，4094 B 触发 oversizeDrop。
    CHECK(fw::isOk(ring.setMask(readerId, (1U << 0U) | (1U << 1U))));
    CHECK(fw::isOk(ring.write(1U, frame)));
    fw::FanoutView view{};
    CHECK(fw::isOk(ring.peek(readerId, view)));
    CHECK((view.type == 1U) && ((view.first.size() + view.second.size()) == 4093U));
    CHECK(fw::isOk(ring.commit(view.lease)));

    static std::array<uint8_t, 4094U> oversize{};
    oversize.fill(static_cast<uint8_t>('B'));
    CHECK(ring.write(1U, oversize) == fw::Result::kInvalidArg);
    CHECK(ring.typedWriterStats().oversizeDrop == 1U);

    // 断连清零：mask=0 后不再有活跃订阅。
    std::array<uint32_t, app::data::kGnssAppMsgCount> zeroPeriods{};
    sub.setSubscription(0U, zeroPeriods);
    const auto snap = sub.snapshot();
    CHECK(snap.activeMask == 0U);
    CHECK(snap.txSent[0] == 1U);
    CHECK(snap.skipped[0] == 1U);
    CHECK(snap.ringOversize[1] == 1U);
    CHECK(snap.queryOversizeTotal == 2U);
}

/** @brief 验证移到读侧的降采样、半周期容差及时间回绕。仅主机。 */
void testReaderInterval() noexcept
{
    app::data::GnssAppRing ring;
    std::array<uint8_t, 64U> storage{};
    constexpr std::array<uint8_t, 1U> kPayload{42U};
    std::array<uint32_t, gnss::kOutputMsgCount> requested{};
    auto module = requested;
    module[0] = 100U;
    uint8_t id = 0U;
    CHECK(fw::isOk(ring.initTyped(storage, 32U, {})));
    CHECK(fw::isOk(ring.attach(1U, id)));
    fw::FanoutView view{};
    for (auto period : {50U, 100U}) {
        requested[0] = period;
        CHECK(fw::isOk(ring.setMask(id, 1U, requested, module)));
        for (auto now : {1U, 2U}) {
            CHECK(fw::isOk(ring.write(0U, kPayload)));
            CHECK(fw::isOk(ring.peek(id, view, now)));
            CHECK(fw::isOk(ring.commit(view.lease, now)));
        }
    }
    requested[0] = 300U;
    constexpr uint32_t kFirst = UINT32_MAX - 100U;
    CHECK(fw::isOk(ring.setMask(id, 1U, requested, module)));
    CHECK(fw::isOk(ring.write(0U, kPayload)));
    CHECK(fw::isOk(ring.peek(id, view, kFirst)));
    CHECK(fw::isOk(ring.commit(view.lease, kFirst)));
    CHECK(fw::isOk(ring.setMask(id, 3U, requested, module)));
    CHECK(fw::isOk(ring.write(0U, kPayload)));
    CHECK(ring.peek(id, view, kFirst + 249U) == fw::Result::kNotFound);
    CHECK(fw::isOk(ring.write(0U, kPayload)));
    CHECK(fw::isOk(ring.peek(id, view, kFirst + 250U)));
    CHECK(fw::isOk(ring.commit(view.lease, kFirst + 250U)));
    CHECK(ring.peaks().readers[id].skipped == 1U);
}

/** @brief 验证写后通知的掩码及锁外调用，并检查满环只裁需要受影响的读者。 */
void testMultipleReaders() noexcept
{
    struct NotifyState {
        bool held = false;
        std::array<unsigned, 2> calls{};
    } notices;
    const fw::LockOps lock{
        .lock = [](void *ctx) noexcept { static_cast<NotifyState *>(ctx)->held = true; },
        .unlock = [](void *ctx) noexcept { static_cast<NotifyState *>(ctx)->held = false; },
        .ctx = &notices,
    };
    const auto slowNotify = [](void *ctx) noexcept {
        auto &state = *static_cast<NotifyState *>(ctx);
        CHECK(!state.held);
        ++state.calls[0];
    };
    const auto fastNotify = [](void *ctx) noexcept {
        auto &state = *static_cast<NotifyState *>(ctx);
        CHECK(!state.held);
        ++state.calls[1];
    };
    app::data::GnssAppRing ring;
    std::array<uint8_t, 12U> data{};
    constexpr std::array<uint8_t, 1> kGga{0xA0U};
    constexpr std::array<uint8_t, 1> kOldGsv{0xB0U};
    constexpr std::array<uint8_t, 1> kNewGsv{0xB1U};
    constexpr uint8_t kGsv = static_cast<uint8_t>(gnss::OutputMsg::kGsv);
    constexpr uint32_t kGsvBit = 1U << kGsv;
    uint8_t slow = 0U;
    uint8_t fast = 0U;
    uint8_t disabled = 0U;
    CHECK(fw::isOk(ring.initTyped(data, data.size() - fw::kFanoutTypedHeaderBytes, lock)));
    CHECK(fw::isOk(ring.attach(1U | kGsvBit, slow, slowNotify, &notices)));
    CHECK(fw::isOk(ring.attach(kGsvBit, fast, fastNotify, &notices)));
    CHECK(fw::isOk(ring.attach(0U, disabled)));
    CHECK(fw::isOk(ring.write(0U, kGga)));
    CHECK(notices.calls[0] == 1U && notices.calls[1] == 0U);
    CHECK(fw::isOk(ring.write(kGsv, kOldGsv)));
    fw::FanoutView view{};
    CHECK(fw::isOk(ring.peek(fast, view)));
    CHECK(fw::isOk(ring.commit(view.lease)));
    CHECK(fw::isOk(ring.write(kGsv, kNewGsv)));
    CHECK(fw::isOk(ring.write(kGsv, kNewGsv)));
    CHECK(notices.calls[0] == 4U && notices.calls[1] == 3U);
    const auto peaks = ring.peaks();
    CHECK(peaks.readers[slow].overwritten == 1U);
    CHECK(peaks.readers[fast].overwritten == 0U);
    CHECK(peaks.readers[disabled].lag == 0U);
    CHECK(fw::isOk(ring.peek(slow, view)) && view.type == 0U && view.first[0] == kGga[0]);
    CHECK(fw::isOk(ring.commit(view.lease)));
    CHECK(fw::isOk(ring.peek(fast, view)) && view.first[0] == kNewGsv[0]);
    CHECK(fw::isOk(ring.commit(view.lease)));
    CHECK(fw::isOk(ring.detach(slow)));
    CHECK(fw::isOk(ring.write(kGsv, kOldGsv)));
    CHECK(notices.calls[0] == 4U && notices.calls[1] == 4U);
}

/** @brief 验证 Hz 文本、协议间隔和命令保护的边界。 */
void testConsoleRates()
{
    using app::detail::formatGnssHz;
    using app::detail::parseGnssHz;
    int8_t interval = 0;
    CHECK(parseGnssHz("0.2", interval) && interval == -5);
    CHECK(parseGnssHz("1/127", interval) && interval == -127);
    CHECK(parseGnssHz("20", interval) && interval == 20);
    CHECK(parseGnssHz("off", interval) && interval == 0);
    std::array<char, app::detail::kGnssRateTextBytes> display{};
    CHECK(parseGnssHz("0.2", interval));
    formatGnssHz(interval, display);
    CHECK(std::string_view{display.data()} == "1/5 Hz");
    formatGnssHz(-3, display);
    CHECK(std::string_view{display.data()} == "1/3 Hz");
    formatGnssHz(-1, display);
    CHECK(std::string_view{display.data()} == "1 Hz");
    formatGnssHz(1, display);
    CHECK(std::string_view{display.data()} == "1 Hz");
    formatGnssHz(0, display);
    CHECK(std::string_view{display.data()} == "off");
    for (const auto text :
         {"-1", "0.3", "0.7", "1/128", "1/0", "1/1", "NaN", "3", "0.001", "0.200x"}) {
        CHECK(!parseGnssHz(text, interval));
    }
    for (int period = 2; period <= 127; ++period) {
        std::array<char, app::detail::kGnssRateTextBytes> text{};
        formatGnssHz(static_cast<int8_t>(-period), text);
        std::string_view value{text.data()};
        CHECK(value.ends_with(" Hz"));
        value.remove_suffix(3U);
        CHECK(parseGnssHz(value, interval) && interval == -period);
    }

    using app::detail::changesConnectedGnssBaud;
    CHECK(changesConnectedGnssBaud("CoNfIg\tCOM2 460800 8 n 1", 2U));
    CHECK(changesConnectedGnssBaud("  COM com2 115200", 2U));
    CHECK(changesConnectedGnssBaud("COM 115200", 2U));
    CHECK(changesConnectedGnssBaud("$PUBX,41,2,0007,0003,19200,0*26", 2U));
    CHECK(!changesConnectedGnssBaud("$PUBX,41,1,0007,0003,19200,0*25", 2U));
    CHECK(!changesConnectedGnssBaud("CONFIG COM1 460800", 2U));
    CHECK(!changesConnectedGnssBaud("COM COM3 115200", 2U));
    CHECK(!changesConnectedGnssBaud("CONFIG COM2", 2U));
}

/** @brief 验证 GnssAppRing 满环淘汰优先级（GSV→GSA→GST→RMC→GGA）、GGA 保留与 gga_drop 统计。 */
void testGnssAppRingPriority() noexcept
{
    constexpr uint8_t kGga = static_cast<uint8_t>(::gnss::OutputMsg::kGga);
    constexpr uint8_t kGst = static_cast<uint8_t>(::gnss::OutputMsg::kGst);
    constexpr uint8_t kRmc = static_cast<uint8_t>(::gnss::OutputMsg::kRmc);
    constexpr uint8_t kGsa = static_cast<uint8_t>(::gnss::OutputMsg::kGsa);
    constexpr uint8_t kGsv = static_cast<uint8_t>(::gnss::OutputMsg::kGsv);
    constexpr fw::FanoutMask kNmeaMask =
        (1U << kGga) | (1U << kGst) | (1U << kRmc) | (1U << kGsa) | (1U << kGsv);

    // 1. 4096 B 满环混合压测：严格按 GSV → GSA → GST → RMC 淘汰，GGA 全部保留且 gga_drop == 0。
    {
        std::array<uint8_t, 4096U> storage{};
        app::data::GnssAppRing ring{};
        const size_t maxPayload = storage.size() - fw::kFanoutTypedHeaderBytes;
        CHECK(fw::isOk(ring.initTyped(storage, maxPayload, fw::kNoLock)));
        uint8_t rid = 0U;
        CHECK(fw::isOk(ring.attach(kNmeaMask, rid)));

        // 先验证单条最大记录（4093 B）可写入、4094 B 拒收并计 oversizeDrop。
        static std::array<uint8_t, 4094U> bigBuf{};
        bigBuf.fill(static_cast<uint8_t>('X'));
        CHECK(ring.write(kGga, std::span<const uint8_t>{bigBuf}.first(4093U)) == fw::Result::kOk);
        fw::FanoutView bigView{};
        CHECK(fw::isOk(ring.peek(rid, bigView)));
        CHECK((bigView.type == kGga) && (bigView.first.size() == 4093U) && bigView.second.empty());
        CHECK(fw::isOk(ring.commit(bigView.lease)));
        CHECK(ring.write(kGga, bigBuf) == fw::Result::kInvalidArg);
        CHECK(ring.typedWriterStats().oversizeDrop == 1U);
        ring.resetPeaks();
        CHECK(ring.typedWriterStats().oversizeDrop == 1U && ring.peaks().oversize[kGga] == 0U);

        // 连续写入 40 组 (GGA/RMC/GST/GSA/GSV)，每条 80 B（每组 5*83=415 B，40 组约 16.6 KB >> 4 KB）。
        // 40 条 GGA 共 40*83=3320 B < 4096 B，应全部保留，剩余空间留给最新 RMC，GSV/GSA/GST 全被淘汰。
        std::array<uint8_t, 80U> pkt{};
        for (uint8_t seq = 0U; seq < 40U; ++seq) {
            for (const uint8_t type : {kGga, kRmc, kGst, kGsa, kGsv}) {
                pkt.fill(seq);
                pkt[0] = type;
                const fw::Result res = ring.write(type, pkt);
                if (type == kGga) {
                    CHECK(res == fw::Result::kOk);
                } else {
                    CHECK((res == fw::Result::kOk) || (res == fw::Result::kNoSpace));
                }
            }
        }
        CHECK(ring.ggaDropCount() == 0U);
        CHECK(ring.typedReaderStats(rid).base.dropped > 0U);

        uint32_t ggaCount = 0U;
        uint32_t rmcCount = 0U;
        uint32_t gstCount = 0U;
        uint32_t gsaCount = 0U;
        uint32_t gsvCount = 0U;
        uint8_t expectedGgaSeq = 0U;
        fw::FanoutView view{};
        while (fw::isOk(ring.peek(rid, view))) {
            CHECK(view.first.size() + view.second.size() == pkt.size());
            if (view.type == kGga) {
                const auto seq = view.first.size() > 1U ? view.first[1] : view.second[0];
                CHECK(seq == expectedGgaSeq);
                ++expectedGgaSeq;
                ++ggaCount;
            } else if (view.type == kRmc) {
                ++rmcCount;
            } else if (view.type == kGst) {
                ++gstCount;
            } else if (view.type == kGsa) {
                ++gsaCount;
            } else if (view.type == kGsv) {
                ++gsvCount;
            }
            CHECK(fw::isOk(ring.commit(view.lease)));
        }
        CHECK(ggaCount == 40U);
        CHECK(gsvCount == 0U);
        CHECK(gsaCount == 0U);
        CHECK(gstCount == 0U);
        CHECK(rmcCount > 0U);
    }

    // 2. 精确逐步淘汰顺序：5 条记录占满小环，随后每写入一条新 GGA，淘汰顺序严格为 GSV → GSA → GST → RMC → GGA。
    {
        // 每条 20 B 负载 + 3 B 头 = 23 B；5 条共 115 B，总容量 120 B（仅剩 5 B，不够再放第 6 条）。
        std::array<uint8_t, 120U> smallStorage{};
        app::data::GnssAppRing ring{};
        CHECK(fw::isOk(ring.initTyped(
            smallStorage, smallStorage.size() - fw::kFanoutTypedHeaderBytes, fw::kNoLock)));
        uint8_t rid = 0U;
        CHECK(fw::isOk(ring.attach(kNmeaMask, rid)));

        std::array<uint8_t, 20U> rec{};
        const std::array<uint8_t, 5U> initialOrder = {kGga, kRmc, kGst, kGsa, kGsv};
        for (size_t i = 0U; i < initialOrder.size(); ++i) {
            rec.fill(static_cast<uint8_t>(i));
            CHECK(ring.write(initialOrder[i], rec) == fw::Result::kOk);
        }

        // 再写 4 条 GGA：依次淘汰 GSV、GSA、GST、RMC，gga_drop 始终为 0。
        for (uint8_t step = 0U; step < 4U; ++step) {
            rec.fill(static_cast<uint8_t>(10U + step));
            CHECK(ring.write(kGga, rec) == fw::Result::kOk);
            CHECK(ring.ggaDropCount() == 0U);
        }

        // 此时环内 5 条全为 GGA：再尝试写入 GSV/GSA/GST/RMC，必须全部拒收（kNoSpace）且 gga_drop == 0。
        for (const uint8_t lowType : {kGsv, kGsa, kGst, kRmc}) {
            rec.fill(0xEEU);
            CHECK(ring.write(lowType, rec) == fw::Result::kNoSpace);
            CHECK(ring.ggaDropCount() == 0U);
        }

        // 环已全为 GGA 时再写入第 6 条 GGA：淘汰最旧一条 GGA，gga_drop == 1。
        rec.fill(99U);
        CHECK(ring.write(kGga, rec) == fw::Result::kOk);
        CHECK(ring.ggaDropCount() == 1U);

        // 读出剩余 5 条：应为 step=0..3 的 GGA 以及最后的 99（最旧的 0 号 GGA 已被淘汰）。
        const std::array<uint8_t, 5U> expectedSeqs = {10U, 11U, 12U, 13U, 99U};
        for (const uint8_t expected : expectedSeqs) {
            fw::FanoutView view{};
            CHECK(fw::isOk(ring.peek(rid, view)));
            CHECK((view.type == kGga) && (view.first[0] == expected));
            CHECK(fw::isOk(ring.commit(view.lease)));
        }
        fw::FanoutView emptyView{};
        CHECK(ring.peek(rid, emptyView) == fw::Result::kNotFound);
    }

    // 3. 实际用满时，最老记录受租约保护，不能回收连续前缀。
    {
        std::array<uint8_t, 120U> smallStorage{};
        app::data::GnssAppRing ring{};
        CHECK(fw::isOk(ring.initTyped(
            smallStorage, smallStorage.size() - fw::kFanoutTypedHeaderBytes, fw::kNoLock)));
        uint8_t rid = 0U;
        CHECK(fw::isOk(ring.attach(kNmeaMask, rid)));

        std::array<uint8_t, 20U> rec{};
        rec.fill(0xAAU);
        CHECK(ring.write(kGsv, rec) == fw::Result::kOk); // 首条为 GSV，随后 pin 住。
        rec.fill(0xBBU);
        CHECK(ring.write(kGsv, rec) == fw::Result::kOk);
        rec.fill(0xCCU);
        CHECK(ring.write(kGga, rec) == fw::Result::kOk);
        rec.fill(0xDDU);
        CHECK(ring.write(kGga, rec) == fw::Result::kOk);
        rec.fill(0xEEU);
        CHECK(ring.write(kGga, rec) == fw::Result::kOk);

        fw::FanoutView pinned{};
        CHECK(fw::isOk(ring.peek(rid, pinned)));
        CHECK((pinned.type == kGsv) && (pinned.first[0] == 0xAAU));

        // 没有可复用前缀时整条拒收，释放后可优先淘汰 GSV 并重试。
        rec.fill(0x55U);
        CHECK(ring.write(kGga, rec) == fw::Result::kNoSpace);
        CHECK(ring.typedWriterStats().pinnedDrop == 1U);
        CHECK(pinned.first[0] == 0xAAU);
        CHECK(fw::isOk(ring.commit(pinned.lease)));
        CHECK(ring.write(kGga, rec) == fw::Result::kOk);
        CHECK(ring.ggaDropCount() == 1U);
    }
}

/** @brief 尾部记录持租约时复用已消费前缀，并验证长度头和载荷回绕。 */
void testPinDoesNotBlockWrap() noexcept
{
    app::data::GnssAppRing ring{};
    std::array<uint8_t, 128U> storage{};
    constexpr std::array<uint8_t, 96U> kPrefix{};
    constexpr std::array<uint8_t, 25U> kHeld{0xabU};
    constexpr std::array<uint8_t, 5U> kNext{1U, 2U, 3U, 4U, 5U};
    uint8_t id = 0U;
    fw::FanoutView view{};
    CHECK(fw::isOk(ring.initTyped(storage, kPrefix.size(), {})));
    CHECK(fw::isOk(ring.attach(1U, id)));
    CHECK(fw::isOk(ring.write(0U, kPrefix)));
    CHECK(fw::isOk(ring.peek(id, view)));
    CHECK(fw::isOk(ring.commit(view.lease)));
    CHECK(fw::isOk(ring.write(0U, kHeld))); // head=127，下一条长度头跨环尾。
    CHECK(fw::isOk(ring.peek(id, view)));
    CHECK(fw::isOk(ring.write(0U, kNext)));
    CHECK(std::ranges::equal(view.first, kHeld));
    CHECK(fw::isOk(ring.commit(view.lease)));
    CHECK(fw::isOk(ring.peek(id, view)));
    CHECK(std::ranges::equal(view.first, kNext));
    CHECK(fw::isOk(ring.commit(view.lease)));
    CHECK(ring.typedWriterStats().pinnedDrop == 0U && ring.ggaDropCount() == 0U);
}

/** @brief 旧 GGA 只拖慢落后者，快读者持有的视图和未读记录得到保留。 */
void testSlowReaderGgaIsolation() noexcept
{
    constexpr uint8_t kGsv = static_cast<uint8_t>(gnss::OutputMsg::kGsv);
    constexpr uint8_t kGga = static_cast<uint8_t>(gnss::OutputMsg::kGga);
    constexpr auto kMask = (1U << kGsv) | (1U << kGga);
    constexpr std::array<uint8_t, 20U> kOld{1U};
    constexpr std::array<uint8_t, 20U> kShared{2U};
    constexpr std::array<uint8_t, 20U> kNew{3U};
    constexpr std::array<uint8_t, 26U> kTooMuch{};
    for (const auto incoming : {kGsv, kGga}) {
        app::data::GnssAppRing ring{};
        std::array<uint8_t, 46U> storage{};
        uint8_t slow = 0U;
        uint8_t fast = 0U;
        fw::FanoutView view{};
        CHECK(fw::isOk(ring.initTyped(storage, kTooMuch.size(), {})));
        CHECK(fw::isOk(ring.attach(kMask, slow)));
        CHECK(fw::isOk(ring.attach(kMask, fast)));
        CHECK(fw::isOk(ring.write(kGga, kOld)));
        CHECK(fw::isOk(ring.peek(fast, view)));
        CHECK(fw::isOk(ring.commit(view.lease)));
        CHECK(fw::isOk(ring.write(kGsv, kShared)));
        CHECK(fw::isOk(ring.peek(fast, view)));
        CHECK(ring.write(incoming, kTooMuch) == fw::Result::kNoSpace);
        CHECK(ring.typedWriterStats().pinnedDrop == 0U);
        CHECK(fw::isOk(ring.write(incoming, kNew)));
        CHECK(std::ranges::equal(view.first, kShared));
        CHECK(fw::isOk(ring.commit(view.lease)));
        CHECK(fw::isOk(ring.peek(fast, view)));
        CHECK(view.type == incoming && std::ranges::equal(view.first, kNew));
        CHECK(fw::isOk(ring.commit(view.lease)));
        CHECK(ring.typedReaderStats(fast).base.dropped == 0U);
        CHECK(ring.typedReaderStats(slow).base.dropped == 1U);
        CHECK(fw::isOk(ring.detach(slow)));
        CHECK(ring.peaks().readers[slow].overwritten == 1U);
        CHECK(fw::isOk(ring.attach(kMask, slow)));
        CHECK(ring.peaks().readers[slow].overwritten == 1U);
        ring.resetPeaks();
        CHECK(ring.peaks().readers[slow].overwritten == 0U);
        CHECK(ring.typedReaderStats(slow).base.dropped == 1U);
        CHECK(ring.typedWriterStats().base.overwritten == 1U);
    }
}

/** @brief 多次排队只补发一次，清除后可以继续接收下一轮。 */
void testSaveCoalescing()
{
    app::GnssSaveQueue queue;
    CHECK(!queue.take(true));
    queue.request();
    CHECK(queue.take(true));
    queue.request();
    queue.request();
    CHECK(!queue.take(false));
    CHECK(queue.take(true));
    CHECK(!queue.take(true));
    queue.request();
    queue.clear();
    CHECK(!queue.take(true));
}

/** @brief #4：验证 gnss.out.* 经动态输出目录通过 cfg.keys 与 cfg.get 返回一致的枚举整数周期。 */
void testMqttCfgGetGnssOutputs()
{
    auto &context = app::appContext();
    context.data.init();
    app::bindSettings(context);

    auto status = context.data.gnssStatus.read();
    status.model = gnss::Model::kUm980;
    status.navRateHz = 5U;
    context.data.gnssStatus.write(status);

    app::data::GnssOutConfig outCfg{};
    CHECK(fw::isOk(outCfg.set(gnss::outputMsgId(gnss::OutputMsg::kGga), 1000U)));
    CHECK(fw::isOk(outCfg.set(gnss::outputMsgId(gnss::OutputMsg::kRmc), 200U)));
    context.data.gnssOutCfg.write(outCfg);

    // 验证 SettingsBackend::getGnssOutput 同步回填 number（毫秒）与 text（秒）。
    settings::Value direct{};
    CHECK(context.settings.get("gnss.out.gga", direct));
    CHECK(direct.number == 1000 && direct.textView() == "1");
    CHECK(context.settings.get("gnss.out.rmc", direct));
    CHECK(direct.number == 200 && direct.textView() == "0.2");

    // 按 MqttCfgPort 同路径接入 MqttProto 验证 cfg.keys 与 cfg.get。
    app::mqtt::CfgPort port{};
    port.ctx = &context;
    port.get = [](void *c, settings::KeyId id, settings::Value &out) noexcept {
        auto &svc = static_cast<app::AppContext *>(c)->settings;
        if (settings::isLegacyGnssOutput(id)) {
            const auto *spec = settings::keyAt(id);
            if (spec == nullptr || !svc.get(spec->name, out)) {
                return false;
            }
            out.kind = settings::ValueKind::kInt;
            return true;
        }
        return svc.get(id, out);
    };
    port.domain = [](void *c, settings::KeyId id, settings::Domain &out) noexcept {
        auto &svc = static_cast<app::AppContext *>(c)->settings;
        if (settings::isLegacyGnssOutput(id)) {
            const auto *spec = settings::keyAt(id);
            return spec != nullptr && svc.domain(spec->name, out);
        }
        return svc.domain(id, out);
    };
    port.cfgRev = [](void *) noexcept { return uint32_t{7U}; };

    app::mqtt::Requests proto{};
    std::array<char, app::mqtt::kRxBytes> rx{};
    std::array<char, app::mqtt::kTxBytes> tx{};
    web::JsonWriter writer{};
    const app::mqtt::DeviceState devState{.fix = "none"};

    constexpr std::string_view kKeysReq = R"({"v":1,"id":601,"op":"cfg.keys","args":{"page":0}})";
    CHECK(proto.handle(kKeysReq, rx, {}, devState, 10U, false, {}, true, port) ==
          app::mqtt::Dispatch::kReply);
    const auto keysResp = proto.response(writer, tx, rx, "1.0");
    CHECK(keysResp.find(R"("code":0)") != std::string_view::npos &&
          keysResp.find(R"("k":"gnss.out.gga","type":"enum","mode":"ro")") !=
              std::string_view::npos &&
          keysResp.find(R"("enum":[0,)") != std::string_view::npos);

    constexpr std::string_view kGetReq =
        R"({"v":1,"id":602,"op":"cfg.get","args":{"keys":["gnss.out.gga","gnss.out.rmc"]}})";
    CHECK(proto.handle(kGetReq, rx, {}, devState, 20U, false, {}, true, port) ==
          app::mqtt::Dispatch::kReply);
    const auto getResp = proto.response(writer, tx, rx, "1.0");
    CHECK(getResp.find(R"("code":0)") != std::string_view::npos &&
          getResp.find(R"("gnss.out.gga":1000)") != std::string_view::npos &&
          getResp.find(R"("gnss.out.rmc":200)") != std::string_view::npos);
}

} // namespace

int main()
{
    testOutputPlan();
    testOutputPeriodFallback();
    testOutConfigAndNvsBlob();
    testLatestCacheAndQueryCaps();
    testSubscriptionAndAppRing();
    testGnssAppRingPriority();
    testPinDoesNotBlockWrap();
    testSlowReaderGgaIsolation();
    testReaderInterval();
    testMultipleReaders();
    testConsoleRates();
    testSaveCoalescing();
    testGnssFactoryReset();
    testBaseKeysAndCommandDispatch();
    testGnssPhonePpp();
    testGnssTargetBaudPolicy();
    testGgaGateNvsAndModuleFlow();
    testGnssSettingsBusAndGgaPersist();
    testGnssF9pEndToEnd();
    testMqttCfgGetGnssOutputs();
    return 0;
}
