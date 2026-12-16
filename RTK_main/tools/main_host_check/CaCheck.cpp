// 主机 OpenSSL 证书校验和真实 NvsStore freset 回归，不访问硬件。
#include <algorithm>
#include <array>
#include <cassert>
#include <string>

#include "CaFixtures.hpp"
#include "FakeNvs.h"
#include "NvsPowerLossFuzzer.hpp"
#include "NvsStore.h"
#include "modules/ca/CaStore.hpp"
#include "modules/ca/CaTime.hpp"
#include "modules/ca/CaVerify.hpp"
#include "modules/net/MqttCa.hpp"
#include "nvs.h"
#include "proto/Bytes.hpp"
#include "proto/Frame.hpp"
#include "support/UtcTime.hpp"

namespace rtos {
/** @brief 提供写门禁的固定单调时间。 @retval 测试时间。 */
uint32_t nowMs() noexcept
{
    return 100U;
}
} // namespace rtos

namespace {
using namespace app::ca;
using app::CaTimeSource;
using app::CellTimeSample;
using app::kCaTimeConflictMs;
using app::kCellTimeTtlMs;
using ca_fixture::bytes;
constexpr uint32_t kTick = 100U;

/** @brief 模拟 HTTP 原始 PEM 导入。 @param target: 目标。 @param pem: 完整 PEM。
 * @param now: UTC 秒。 @param[out] out: 提交摘要。 @param badCrc: 注入错误 CRC。
 * @param hash: 可选期望摘要。 @retval 导入结果。 */
Result put(Target target, std::string_view pem, Epoch now, Info &out, bool badCrc = false,
           const Hash *hash = nullptr)
{
    constexpr auto kOwner = Owner::kHttp;
    const auto result = begin(kOwner, target, pem.size(), kTick);
    if (result != Result::kOk) {
        return result;
    }
    assert(append(kOwner, 0, bytes(pem), kTick) == Result::kOk);
    assert(seal(kOwner, kTick) == Result::kOk);
    const auto crc = proto::crc32(bytes(pem)) ^ unsigned { badCrc };
    return finish(now, crc, hash, out);
}

/** @brief 检查校验顺序、拒绝路径和 CA 链全员日期。 */
void testVerify()
{
    const Epoch now = ca_fixture::kNow;
    Info meta{};
    const Hash zero{};
    assert(put(Target::kInvalid, {}, now, meta) == Result::kTarget);
    assert(put(Target::kNtrip, {}, now, meta) == Result::kSize);
    const std::string oversized(kMaxPem + 1U, 'x');
    assert(put(Target::kNtrip, oversized, now, meta) == Result::kSize);
    assert(put(Target::kNtrip, "garbage", now, meta, true) == Result::kDigest);
    assert(put(Target::kNtrip, ca_fixture::kValid, now, meta, false, &zero) == Result::kDigest);
    assert(put(Target::kNtrip, "garbage", now, meta) == Result::kNotPem);
    assert(put(Target::kNtrip, "-----BEGIN PRIVATE KEY-----\nAAAA\n-----END PRIVATE KEY-----\n",
               now, meta) == Result::kNotPem);
    assert(put(Target::kNtrip, ca_fixture::kLeaf, now, meta) == Result::kNotCa);
    assert(put(Target::kNtrip, ca_fixture::kExpired, now, meta) == Result::kExpired);
    const auto chain = std::string{ca_fixture::kValid};
    assert(put(Target::kNtrip, chain + ca_fixture::kLeaf.data(), now, meta) == Result::kNotCa);
    assert(put(Target::kNtrip, chain + ca_fixture::kExpired.data(), now, meta) == Result::kExpired);
    assert(put(Target::kNtrip, chain + chain + chain + chain + chain, now, meta) ==
           Result::kNotPem);
    assert(put(Target::kNtrip, chain + ca_fixture::kExpired.data(), {}, meta) == Result::kOk);
    assert(meta.state == State::kTimeUnknown && std::string_view{meta.cn.data()} == "CA1 valid");
    assert(info(Target::kNtrip, now, meta) == Result::kOk && meta.state == State::kExpired);
    assert(put(Target::kNtrip, chain + chain, now, meta) == Result::kOk);
    assert(meta.state == State::kValid && meta.size == chain.size() * 2U);
    // 到期日晚于 2106 的合法 CA 不得被拒；展示用到期日饱和到 32 位上限，有效期仍按 64 位判断。
    assert(put(Target::kNtrip, ca_fixture::kFarFuture, now, meta) == Result::kOk);
    assert(meta.state == State::kValid && meta.notAfter == 0xFFFFFFFFU);
    const auto farDate = dateOf(meta.notAfter);
    assert(farDate.year == 2106 && farDate.month == 2 && farDate.day == 7);
    // CN 含控制字符时展示名被净化，保证 JSON 应答不会因转义膨胀而超限。
    assert(put(Target::kNtrip, ca_fixture::kCtrlCn, now, meta) == Result::kOk);
    assert(meta.cn[0] != '\0' && std::ranges::all_of(std::string_view{meta.cn.data()}, [](char ch) {
               return static_cast<unsigned char>(ch) >= 0x20U;
           }));
    // 链内展示到期日取最早者，与生效判断一致。
    const auto mixed = std::string{ca_fixture::kFarFuture} + ca_fixture::kValid.data();
    assert(put(Target::kNtrip, mixed, now, meta) == Result::kOk);
    assert(put(Target::kNtrip, chain, now, meta) == Result::kOk);
    const auto validAfter = meta.notAfter;
    assert(put(Target::kNtrip, mixed, now, meta) == Result::kOk && meta.notAfter == validAfter);
    assert(put(Target::kNtrip, chain + "trailing", now, meta) == Result::kNotPem);
    assert(put(Target::kNtrip, std::string_view{chain}.substr(0, chain.size() - 1U), now, meta) ==
           Result::kOk);
}

/** @brief 验证上传所有权、固定记录格式和多个不同长度证书槽的启动加载。 */
void testStorage()
{
    const Epoch now = ca_fixture::kNow;
    Info meta{};
    assert(begin(Owner::kPhone, Target::kMqtt, 1U, kTick) == Result::kOk);
    assert(put(Target::kMqtt, ca_fixture::kValid, now, meta) == Result::kBusy);
    assert(erase(Target::kNtrip) == Result::kBusy);
    cancel(Owner::kPhone);
    assert(put(Target::kMqtt, ca_fixture::kValid, now, meta) == Result::kOk);
    const auto mqtt = meta;
    assert(std::string_view{hexOf(mqtt.hash).data()} == ca_fixture::kValidSha);
    std::span<const uint8_t> borrowed;
    const auto revision = mqttCa().revision;
    setTime(now);
    assert(begin(Owner::kPhone, Target::kMqtt, 1U, kTick) == Result::kOk);
    assert(acquireMqttPem(revision, borrowed) == Result::kBusy);
    // 较早的 HTTP 时间快照不能取消刚创建的蓝牙上传。
    expire(kTick - 1U);
    assert(acquireMqttPem(revision, borrowed) == Result::kBusy);
    expire(kTick + 30000U);
    assert(acquireMqttPem(revision, borrowed) == Result::kOk);
    assert(std::ranges::equal(borrowed, bytes(ca_fixture::kValid)));
    assert(begin(Owner::kPhone, Target::kHttp, 1U, kTick) == Result::kBusy);
    assert(put(Target::kMqtt, ca_fixture::kValid, now, meta) == Result::kBusy);
    assert(erase(Target::kMqtt) == Result::kBusy);
    releaseMqttPem();
    assert(acquireMqttPem(revision + 1U, borrowed) == Result::kTransaction);
    assert(acquireMqttPem(revision, borrowed) == Result::kOk);
    releaseMqttPem();
    assert(put(Target::kNtrip, ca_fixture::kExpired, {}, meta) == Result::kOk);
    assert(meta.state == State::kTimeUnknown && meta.hash != mqtt.hash);
    const auto ntrip = meta;
    // FakeNvs 支持 2561 B 的记录；本槽大于四证书槽以覆盖不同的暂存区长度。
    constexpr size_t kHttpFixtureBytes = 2500U;
    const auto httpPem = std::string{ca_fixture::kValid} +
                         std::string(kHttpFixtureBytes - ca_fixture::kValid.size(), '\n');
    assert(put(Target::kHttp, httpPem, now, meta) == Result::kOk);
    const auto http = meta;
    assert(http.hash != mqtt.hash && http.hash != ntrip.hash);

    nvs_handle_t handle{};
    assert(nvs_store_open_cfg("ca", NVS_READONLY, &handle) == ESP_OK);
    std::array<uint8_t, kBlobSize> raw{};
    size_t size = raw.size();
    assert(nvs_get_blob(handle, "mqtt", raw.data(), &size) == ESP_OK);
    nvs_close(handle);
    proto::ByteReader in{std::span{raw}.first(size)};
    assert(in.u8() == 1U && in.u8() == 0U && in.u16() == mqtt.size);
    assert(std::ranges::equal(in.take(mqtt.hash.size()), mqtt.hash));
    assert(in.u32() == mqtt.notAfter);
    assert(std::ranges::equal(in.take(in.remaining()), bytes(ca_fixture::kValid)));

    // 模拟 HIL 的四证书链，最后一块没有换行，必须在记录边界补 NUL。
    std::string chain;
    for (size_t i = 0U; i < 4U; ++i) {
        chain += ca_fixture::kValid;
    }
    chain.pop_back();
    assert(put(Target::kMqtt, chain, now, meta) == Result::kOk);
    const auto chainMeta = meta;
    const auto beforeLoad = mqttCa().revision;
    assert(nvs_store_erase_user() == ESP_OK);
    load();
    assert(info(Target::kMqtt, now, meta) == Result::kOk && meta.state == State::kValid &&
           meta.hash == chainMeta.hash && meta.size == chain.size());
    const auto loaded = mqttCa();
    assert(loaded.revision == beforeLoad + 1U);
    assert(acquireMqttPem(loaded.revision, borrowed) == Result::kOk);
    assert(std::ranges::equal(borrowed, bytes(chain)));
    releaseMqttPem();
    assert(info(Target::kNtrip, now, meta) == Result::kOk && meta.state == State::kExpired &&
           meta.hash == ntrip.hash);
    assert(info(Target::kHttp, now, meta) == Result::kOk && meta.state == State::kValid &&
           meta.hash == http.hash);
    // 中间槽的损坏记录不能影响两侧正常槽，也不能保留旧摘要。
    const std::array<uint8_t, kHeaderSize + 1U> truncated{1U, 0U, 2U};
    assert(nvs_store_open_cfg("ca", NVS_READWRITE, &handle) == ESP_OK);
    assert(nvs_set_blob(handle, "ntrip", truncated.data(), truncated.size()) == ESP_OK);
    assert(nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
    load();
    assert(info(Target::kNtrip, now, meta) == Result::kStorage && meta.state == State::kNone);
    assert(info(Target::kMqtt, now, meta) == Result::kOk && meta.hash == chainMeta.hash);
    assert(info(Target::kHttp, now, meta) == Result::kOk && meta.hash == http.hash);
    assert(erase(Target::kMqtt) == Result::kOk);
    assert(erase(Target::kMqtt) == Result::kNotFound);
    assert(info(Target::kMqtt, now, meta) == Result::kOk && meta.state == State::kNone);
    assert(info(Target::kHttp, now, meta) == Result::kOk && meta.hash == http.hash);
}

/** @brief 走 CA3 端口逐页上传。 @param port: 存储端口。 @param work: 完整请求及完成结果。 @param pem: PEM 字节。 */
void sendCa(app::mqtt::CaPort port, app::mqtt::CaWork &work, std::string_view pem)
{
    for (size_t offset = 0; offset < pem.size(); offset += app::mqtt::kCaPageBytes) {
        work.request.page = static_cast<uint8_t>(offset / app::mqtt::kCaPageBytes);
        work.request.data = bytes(pem.substr(offset, app::mqtt::kCaPageBytes));
        const bool final = offset + work.request.data.size() == pem.size();
        assert(port.request(work) == final);
        if (!final) {
            assert(work.result == Result::kOk);
        }
    }
    assert(work.done.load(std::memory_order_acquire));
}

/** @brief 验证跨通道互斥、暂存隔离、正式写失败和引导只信任正式槽。 */
void testRotationStorage()
{
    using namespace app::mqtt;
    const auto port = caPort();
    const auto now = ca_fixture::kNow;
    Info old{};
    assert(put(Target::kMqtt, ca_fixture::kValid, now, old) == Result::kOk);
    for (const size_t size : {768U, 769U, 4096U}) {
        const auto revision = mqttCa().revision;
        const auto pem =
            std::string{ca_fixture::kValid} + std::string(size - ca_fixture::kValid.size(), '\n');
        Info direct{};
        assert(put(Target::kHttp, pem, now, direct) == Result::kOk);
        CaWork work;
        work.request = {.hash = direct.hash,
                        .received = kTick,
                        .size = static_cast<uint16_t>(size),
                        .command = CaCommand::kSet,
                        .target = Target::kMqtt};
        sendCa(port, work, pem);
        assert(work.result == Result::kOk);
        assert(mqttCa().hash == old.hash && mqttCa().revision == revision);
        const auto pending = candidate();
        assert(pending && pending->hash == direct.hash &&
               std::ranges::equal(candidatePem(), bytes(pem)));
        Info active{};
        CaWork query;
        query.request = {.command = CaCommand::kGet, .target = Target::kMqtt};
        query.query = &active;
        assert(!port.request(query) && query.result == Result::kOk);
        assert(active.hash == old.hash);
        assert(erase(Target::kNtrip) == Result::kBusy);
        if (size == 768U) {
            dropCandidate(); // 模拟掉电丢失 RAM，保留实际暂存键供启动清除。
            load();
            assert(!candidate() && mqttCa().hash == old.hash);
            nvs_handle_t handle{};
            size_t len = 0U;
            assert(nvs_store_open_cfg("ca", NVS_READONLY, &handle) == ESP_OK);
            assert(nvs_get_blob(handle, "mqtt_new", nullptr, &len) == ESP_ERR_NVS_NOT_FOUND);
            nvs_close(handle);
        } else {
            if (size == 769U) {
                fake_nvs_fail_key_write("mqtt");
            }
            work.request.command = CaCommand::kApply;
            assert(port.request(work) && work.done.load(std::memory_order_acquire));
            const bool applied = size == 4096U;
            assert(work.result == (applied ? Result::kOk : Result::kStorage));
            const auto &expected = applied ? direct.hash : old.hash;
            assert(!candidate() && mqttCa().hash == expected);
            load();
            assert(mqttCa().hash == expected);
        }
    }
    const auto active = mqttCa().hash;
    for (const auto target : {Target::kNtrip, Target::kHttp}) {
        CaWork work;
        work.request = {.hash = old.hash,
                        .received = kTick,
                        .size = static_cast<uint16_t>(ca_fixture::kValid.size()),
                        .command = CaCommand::kSet,
                        .target = target};
        sendCa(port, work, ca_fixture::kValid);
        assert(work.result == Result::kOk);
        Info infoAfter{};
        assert(info(target, now, infoAfter) == Result::kOk && infoAfter.hash == old.hash);
        assert(!candidate() && mqttCa().hash == active);
        work.request.command = CaCommand::kReset;
        assert(port.request(work) && work.result == Result::kOk);
        work.query = &infoAfter;
        work.request.command = CaCommand::kGet;
        assert(!port.request(work) && work.result == Result::kOk &&
               infoAfter.state == State::kNone);
        work.request.command = CaCommand::kReset;
        assert(port.request(work) && work.result == Result::kNotFound);
    }
}

/** @brief 验证断线、错序及恰好 60 秒无进展都废弃上传。 */
void testRemoteUploadExpiry()
{
    using namespace app::mqtt;
    const auto port = caPort();
    constexpr std::array<uint8_t, kCaPageBytes> page{};
    CaWork work;
    work.request = {.data = page,
                    .received = kTick,
                    .size = 769U,
                    .command = CaCommand::kSet,
                    .target = Target::kHttp};
    for (const bool disconnected : {true, false}) {
        work.request.page = 0U;
        work.request.data = page;
        assert(!port.request(work) && work.result == Result::kOk);
        port.expire(kTick + kCaTimeoutMs - 1U, disconnected);
        if (!disconnected) {
            assert(erase(Target::kNtrip) == Result::kBusy);
            port.expire(kTick + kCaTimeoutMs, false);
        }
        work.request.page = 1U;
        work.request.data = std::span{page}.first(1U);
        assert(!port.request(work) && work.result == Result::kTransaction);
    }
    work.request.page = 0U;
    work.request.data = page;
    assert(!port.request(work) && work.result == Result::kOk);
    assert(!port.request(work) && work.result == Result::kTransaction);
    work.request.size = 1U;
    sendCa(port, work, "a");
    assert(work.result == Result::kDigest);
}

/** @brief 清空三个目标槽并校验空槽快照。 @param now: 可靠 UTC 秒。 */
void resetSlots(Epoch now)
{
    setTime(now);
    for (const auto target : {Target::kMqtt, Target::kNtrip, Target::kHttp}) {
        const auto result = erase(target);
        assert(result == Result::kOk || result == Result::kNotFound);
        const auto empty = slotCa(target);
        assert(empty.size == 0U && empty.state == State::kNone &&
               slotState(target) == State::kNone);
    }
}

/** @brief 验证三目标的快照、修订号隔离及非法目标处理。 */
void testSlotSnapshots()
{
    const Epoch now = ca_fixture::kNow;
    Info meta{};
    resetSlots(now);
    assert(slotCa(Target::kInvalid).size == 0U && slotCa(Target::kInvalid).revision == 0U &&
           slotState(Target::kInvalid) == State::kNone);
    const auto mqttRev = slotCa(Target::kMqtt).revision;
    const auto ntripRev = slotCa(Target::kNtrip).revision;
    const auto httpRev = slotCa(Target::kHttp).revision;
    assert(put(Target::kHttp, ca_fixture::kValid, now, meta) == Result::kOk);
    const auto http = meta;
    assert(slotCa(Target::kHttp).revision == httpRev + 1U &&
           slotCa(Target::kHttp).hash == http.hash && slotCa(Target::kHttp).size == http.size &&
           slotCa(Target::kHttp).state == State::kValid &&
           slotState(Target::kHttp) == State::kValid);
    assert(slotCa(Target::kMqtt).revision == mqttRev &&
           slotCa(Target::kNtrip).revision == ntripRev);
    assert(slotCa(Target::kMqtt).state == State::kNone && slotCa(Target::kNtrip).size == 0U);
    // 其他目标换证不得改变 HTTP 槽的内容及修订号。
    assert(put(Target::kMqtt, ca_fixture::kFarFuture, now, meta) == Result::kOk);
    const auto mqtt = meta;
    assert(put(Target::kNtrip, std::string{ca_fixture::kValid} + ca_fixture::kFarFuture.data(), now,
               meta) == Result::kOk);
    const auto ntrip = meta;
    assert(mqtt.hash != http.hash && ntrip.hash != http.hash && ntrip.hash != mqtt.hash);
    assert(slotCa(Target::kHttp).revision == httpRev + 1U &&
           slotCa(Target::kHttp).hash == http.hash);
    assert(slotCa(Target::kMqtt).revision == mqttRev + 1U &&
           slotCa(Target::kMqtt).hash == mqtt.hash);
    assert(slotCa(Target::kNtrip).revision == ntripRev + 1U &&
           slotCa(Target::kNtrip).hash == ntrip.hash);
    assert(mqttCa().revision == slotCa(Target::kMqtt).revision && mqttState() == State::kValid);
    // 导入过期证书仅在无可靠时间时成功；时间恢复后槽状态转为过期，修订号仍随发布递增。
    assert(put(Target::kHttp, ca_fixture::kExpired, {}, meta) == Result::kOk);
    assert(slotCa(Target::kHttp).revision == httpRev + 2U &&
           slotState(Target::kHttp) == State::kExpired);
    assert(slotState(Target::kMqtt) == State::kValid && slotState(Target::kNtrip) == State::kValid);
    // 删除后空槽的修订号再次递增，另两个目标保持不变。
    assert(erase(Target::kHttp) == Result::kOk);
    assert(slotCa(Target::kHttp).revision == httpRev + 3U && slotCa(Target::kHttp).size == 0U &&
           slotState(Target::kHttp) == State::kNone);
    assert(slotCa(Target::kMqtt).revision == mqttRev + 1U &&
           slotCa(Target::kNtrip).revision == ntripRev + 1U);
}

/** @brief 验证过期证书在失去可信时间后不会回落为 time_unknown（P1-1）。 */
void testExpiredSticky()
{
    const Epoch now = ca_fixture::kNow;
    Info meta{};
    resetSlots({});
    // 冷启动：从未判定过期，保持 time_unknown 且可用。
    assert(put(Target::kMqtt, ca_fixture::kExpired, {}, meta) == Result::kOk);
    assert(slotState(Target::kMqtt) == State::kTimeUnknown && usable(slotState(Target::kMqtt)));
    assert(slotCa(Target::kMqtt).state == State::kTimeUnknown);
    // 授时判过期：不可用。
    setTime(now);
    assert(slotState(Target::kMqtt) == State::kExpired && !usable(slotState(Target::kMqtt)));
    // 失去时源（如 24 h 蜂窝 TTL 到期）：仍保持过期，不复活。
    setTime({});
    assert(slotState(Target::kMqtt) == State::kExpired && !usable(slotState(Target::kMqtt)));
    assert(slotCa(Target::kMqtt).state == State::kExpired && mqttState() == State::kExpired);
    assert(info(Target::kMqtt, {}, meta) == Result::kOk && meta.state == State::kExpired);
    // 错误 NITZ 误判后，收到落在有效期内的新时间应恢复 valid，并在再次失去时源后继续可用。
    std::array<uint8_t, ca_fixture::kExpired.size() + 1U> pem{};
    std::copy(ca_fixture::kExpired.begin(), ca_fixture::kExpired.end(), pem.begin());
    Certificate cert{};
    assert(verify(pem, {}, {}, nullptr, cert) == Result::kOk);
    setTime((cert.from + cert.through) / 2);
    assert(slotState(Target::kMqtt) == State::kValid);
    setTime({});
    assert(slotState(Target::kMqtt) == State::kTimeUnknown);
    // 替换证书后旧证书的过期记忆被清除。
    setTime(now);
    assert(slotState(Target::kMqtt) == State::kExpired);
    assert(put(Target::kMqtt, ca_fixture::kValid, now, meta) == Result::kOk);
    setTime({});
    assert(slotState(Target::kMqtt) == State::kTimeUnknown);
    // 删除后为空槽，再次导入过期证书同样从头判定。
    setTime(now);
    assert(erase(Target::kMqtt) == Result::kOk && slotState(Target::kMqtt) == State::kNone);
    setTime({});
    assert(slotState(Target::kMqtt) == State::kNone);
    assert(put(Target::kMqtt, ca_fixture::kExpired, {}, meta) == Result::kOk);
    assert(slotState(Target::kMqtt) == State::kTimeUnknown);
    resetSlots(now);
}

/** @brief 验证共享公历转换的年份、闰日和时分秒边界。 @note 仅主机测试。 */
void utcCheck()
{
    assert(app::utcToEpochMs(2024U, 1U, 1U, 0U, 0U, 0U) == 1704067200000U);
    assert(app::utcToEpochMs(2024U, 2U, 29U, 0U, 0U, 0U) == 1709164800000U);
    assert(app::utcToEpochMs(2079U, 12U, 31U, 23U, 59U, 59U, 999U) == 3471292799999U);
    assert(app::utcToEpochMs(2023U, 12U, 31U, 23U, 59U, 59U) == 0U);
    assert(app::utcToEpochMs(2080U, 1U, 1U, 0U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2025U, 2U, 29U, 0U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 4U, 31U, 0U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 1U, 0U, 0U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 0U, 1U, 0U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 13U, 1U, 0U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 1U, 1U, 24U, 0U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 1U, 1U, 0U, 60U, 0U) == 0U);
    assert(app::utcToEpochMs(2026U, 1U, 1U, 0U, 0U, 60U) == 0U);
    assert(app::utcToEpochMs(2026U, 1U, 1U, 0U, 0U, 0U, 1000U) == 0U);
}

/** @brief 验证 CA 校期的来源优先级、冲突阈值和 64 位样本时间。 @note 仅主机测试。 */
void caTimeCheck()
{
    constexpr uint64_t kTickWrap = uint64_t{1} << 32U;
    constexpr CellTimeSample kCell{1796874153000U, kTickWrap - 500U, 1U, true};
    constexpr uint64_t kNow = kTickWrap + 2000U;
    constexpr uint64_t kCellNow = kCell.epochMs + 2500U;
    const auto cellOnly = app::ca::arbitrateCaTime({}, kCell, kNow);
    assert(cellOnly.epochSec == 1796874155 && cellOnly.source == CaTimeSource::kCell);
    assert(cellOnly.hasCell && cellOnly.cellAgeSec == 2U && !cellOnly.conflict);

    const auto within = app::ca::arbitrateCaTime(kCellNow + kCaTimeConflictMs, kCell, kNow);
    assert(within.epochSec == 1796874455 && within.source == CaTimeSource::kGnss);
    assert(within.hasCell && within.cellAgeSec == 2U && !within.conflict);
    assert(app::ca::arbitrateCaTime(kCellNow + kCaTimeConflictMs + 1U, kCell, kNow).conflict);
    assert(app::ca::arbitrateCaTime(kCellNow - kCaTimeConflictMs - 1U, kCell, kNow).conflict);

    constexpr uint64_t kExpires = kCell.anchorUptimeMs + kCellTimeTtlMs;
    const auto ttlEdge = app::ca::arbitrateCaTime({}, kCell, kExpires);
    assert(ttlEdge.hasCell && ttlEdge.cellAgeSec == 86400U);
    const auto expired = app::ca::arbitrateCaTime({}, kCell, kExpires + 1U);
    assert(!expired.hasCell && !expired.epochSec && expired.source == CaTimeSource::kNone);
    const auto gnssOnly = app::ca::arbitrateCaTime(kCellNow, kCell, kExpires + 1U);
    assert(gnssOnly.epochSec == 1796874155 && gnssOnly.source == CaTimeSource::kGnss);
    assert(!gnssOnly.hasCell && !gnssOnly.conflict);
    assert(!app::ca::arbitrateCaTime({}, kCell, kCell.anchorUptimeMs - 1U).hasCell);
    assert(!app::ca::arbitrateCaTime({}, {.valid = true}, kNow).hasCell);

    // 无 GNSS 且无有效 cell 样本时没有可信来源。
    const auto none = app::ca::arbitrateCaTime({}, {}, kNow);
    assert(!none.epochSec && none.source == CaTimeSource::kNone);
}

/** @brief 验证 HTTP 探测借用的内容、互斥、所有者隔离及各类拒绝结果。 */
void testAcquirePem()
{
    using ca_fixture::kFarFuture;
    using ca_fixture::kValid;
    const Epoch now = ca_fixture::kNow;
    Info meta{};
    std::span<const uint8_t> pem;
    resetSlots(now);
    constexpr auto kProbe = Owner::kHttpProbe;
    assert(acquirePem(Target::kHttp, kProbe, 0U, pem) == Result::kNotFound);
    assert(put(Target::kMqtt, kValid, now, meta) == Result::kOk);
    assert(put(Target::kHttp, kFarFuture, now, meta) == Result::kOk);
    const auto http = slotCa(Target::kHttp);
    const auto mqtt = slotCa(Target::kMqtt);
    // 非法目标或借用方不触碰事务缓冲。
    assert(acquirePem(Target::kInvalid, kProbe, 0U, pem) == Result::kTarget);
    assert(acquirePem(Target::kHttp, Owner::kHttp, http.revision, pem) == Result::kTarget);
    assert(acquirePem(Target::kHttp, Owner::kNone, http.revision, pem) == Result::kTarget);
    assert(begin(Owner::kPhone, Target::kNtrip, 1U, kTick) == Result::kOk);
    cancel(Owner::kPhone);
    // 修订号过期不占用缓冲。
    assert(acquirePem(Target::kHttp, kProbe, http.revision + 1U, pem) == Result::kTransaction);
    assert(begin(Owner::kPhone, Target::kNtrip, 1U, kTick) == Result::kOk);
    cancel(Owner::kPhone);

    assert(acquirePem(Target::kHttp, kProbe, http.revision, pem) == Result::kOk);
    assert(std::ranges::equal(pem, bytes(kFarFuture)));
    // 借用期间所有其他通道均被拒绝。
    assert(acquireMqttPem(mqtt.revision, pem) == Result::kBusy);
    assert(begin(Owner::kHttp, Target::kHttp, 1U, kTick) == Result::kBusy);
    assert(begin(Owner::kPhone, Target::kNtrip, 1U, kTick) == Result::kBusy);
    assert(erase(Target::kHttp) == Result::kBusy);
    // 错误的所有者不得释放探测借用，也不得影响其内容。
    releasePem(Owner::kMqtt);
    releaseMqttPem();
    releasePem(Owner::kHttp);
    releasePem(Owner::kNone);
    assert(begin(Owner::kHttp, Target::kHttp, 1U, kTick) == Result::kBusy);
    std::span<const uint8_t> again;
    assert(acquirePem(Target::kHttp, kProbe, http.revision, again) == Result::kBusy);
    releasePem(kProbe);
    // 释放后 MQTT 借用与 HTTP 探测都可复用同一缓冲，且各取自己的 PEM。
    assert(acquireMqttPem(mqtt.revision, pem) == Result::kOk);
    assert(std::ranges::equal(pem, bytes(kValid)));
    assert(acquirePem(Target::kHttp, kProbe, http.revision, again) == Result::kBusy);
    releasePem(kProbe);
    assert(begin(Owner::kHttp, Target::kHttp, 1U, kTick) == Result::kBusy);
    releaseMqttPem();
    assert(acquirePem(Target::kHttp, kProbe, http.revision, pem) == Result::kOk);
    releasePem(kProbe);
    releasePem(kProbe);
    assert(begin(Owner::kHttp, Target::kHttp, 1U, kTick) == Result::kOk);
    cancel(Owner::kHttp);
    // 版本冲突：换证后旧修订号失效。
    assert(put(Target::kHttp, kValid, now, meta) == Result::kOk);
    assert(acquirePem(Target::kHttp, kProbe, http.revision, pem) == Result::kTransaction);
    const auto fresh = slotCa(Target::kHttp);
    assert(fresh.revision == http.revision + 1U);
    assert(acquirePem(Target::kHttp, kProbe, fresh.revision, pem) == Result::kOk);
    assert(std::ranges::equal(pem, bytes(kValid)));
    releasePem(kProbe);
    // 过期证书不可借用。
    assert(put(Target::kHttp, ca_fixture::kExpired, {}, meta) == Result::kOk);
    assert(acquirePem(Target::kHttp, kProbe, slotCa(Target::kHttp).revision, pem) ==
           Result::kExpired);
    assert(begin(Owner::kPhone, Target::kNtrip, 1U, kTick) == Result::kOk);
    cancel(Owner::kPhone);
    // 删除后空槽返回未找到。
    assert(erase(Target::kHttp) == Result::kOk);
    assert(acquirePem(Target::kHttp, kProbe, slotCa(Target::kHttp).revision, pem) ==
           Result::kNotFound);
    // 缓存有效但持久化记录缺失时拒绝并释放缓冲。
    assert(put(Target::kHttp, kValid, now, meta) == Result::kOk);
    nvs_handle_t handle{};
    assert(nvs_store_open_cfg("ca", NVS_READWRITE, &handle) == ESP_OK);
    assert(nvs_erase_key(handle, "http") == ESP_OK && nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
    assert(acquirePem(Target::kHttp, kProbe, slotCa(Target::kHttp).revision, pem) ==
           Result::kNotFound);
    assert(begin(Owner::kPhone, Target::kNtrip, 1U, kTick) == Result::kOk);
    cancel(Owner::kPhone);
}

/** @brief 遍历 CA3 两阶段提交全部 NVS 断电切点（0..N）并验证瞬态读错误恢复。 */
void testPowerLossTraversalAndReadErrors()
{
    using namespace app::mqtt;
    struct FakeNvsBackend {
        static void snapshot() noexcept
        {
            fake_nvs_snapshot();
        }
        static void restore() noexcept
        {
            fake_nvs_restore();
        }
        static void arm(unsigned cut) noexcept
        {
            fake_nvs_power_loss_arm(cut);
        }
        static void disarm() noexcept
        {
            fake_nvs_power_loss_disarm();
        }
        static bool tripped() noexcept
        {
            return fake_nvs_power_loss_tripped();
        }
    };

    const auto port = caPort();
    const Epoch now = ca_fixture::kNow;
    load();
    resetSlots(now);
    Info oldMeta{};
    assert(put(Target::kMqtt, ca_fixture::kValid, now, oldMeta) == Result::kOk);
    // 先借 HTTP 槽算出目标新证书摘要，随后清空 HTTP 槽保持现场干净。
    Info newMeta{};
    assert(put(Target::kHttp, ca_fixture::kFarFuture, now, newMeta) == Result::kOk);
    assert(erase(Target::kHttp) == Result::kOk);
    assert(oldMeta.hash != newMeta.hash);

    const auto verifyCleanMqtt = [&](const Hash &expectedHash, std::string_view expectedPem) {
        dropCandidate();
        load();
        assert(!candidate());
        nvs_handle_t handle{};
        size_t len = 0U;
        assert(nvs_store_open_cfg("ca", NVS_READONLY, &handle) == ESP_OK);
        assert(nvs_get_blob(handle, "mqtt_new", nullptr, &len) == ESP_ERR_NVS_NOT_FOUND);
        nvs_close(handle);
        const auto cur = mqttCa();
        assert(cur.state == State::kValid && cur.hash == expectedHash);
        std::span<const uint8_t> pem;
        assert(acquireMqttPem(cur.revision, pem) == Result::kOk);
        assert(std::ranges::equal(pem, bytes(expectedPem)));
        releaseMqttPem();
    };

    // 阶段一：CA3 暂存（写入 mqtt_new）任意切点断电，重启后必须完整保留旧正式槽且清理暂存键。
    const unsigned setCuts = test_fuzzer::traversePowerLossCuts(
        FakeNvsBackend{}, 32U,
        [&]() {
            dropCandidate();
            load();
        },
        [&](unsigned) {
            CaWork work;
            work.request = {.hash = newMeta.hash,
                            .received = kTick,
                            .size = static_cast<uint16_t>(ca_fixture::kFarFuture.size()),
                            .command = CaCommand::kSet,
                            .target = Target::kMqtt};
            sendCa(port, work, ca_fixture::kFarFuture);
        },
        [&](unsigned, bool) { verifyCleanMqtt(oldMeta.hash, ca_fixture::kValid); });
    assert(setCuts >= 2U);

    // 阶段二：精确切分 apply 阶段本身（写 mqtt + 擦 mqtt_new）：先在解除断电下完成暂存，再武装切点。
    const unsigned applyCuts = test_fuzzer::traversePowerLossCuts(
        FakeNvsBackend{}, 32U,
        [&]() {
            dropCandidate();
            load();
            CaWork stage;
            stage.request = {.hash = newMeta.hash,
                             .received = kTick,
                             .size = static_cast<uint16_t>(ca_fixture::kFarFuture.size()),
                             .command = CaCommand::kSet,
                             .target = Target::kMqtt};
            sendCa(port, stage, ca_fixture::kFarFuture);
            assert(stage.result == Result::kOk && candidate().has_value());
        },
        [&](unsigned) {
            CaWork apply;
            apply.request = {.command = CaCommand::kApply, .target = Target::kMqtt};
            assert(port.request(apply) && apply.done.load(std::memory_order_acquire));
        },
        [&](unsigned, bool tripped) {
            dropCandidate();
            load();
            assert(!candidate());
            nvs_handle_t handle{};
            size_t len = 0U;
            assert(nvs_store_open_cfg("ca", NVS_READONLY, &handle) == ESP_OK);
            assert(nvs_get_blob(handle, "mqtt_new", nullptr, &len) == ESP_ERR_NVS_NOT_FOUND);
            nvs_close(handle);
            const auto cur = mqttCa();
            assert(cur.state == State::kValid);
            const bool isOld = cur.hash == oldMeta.hash;
            const bool isNew = cur.hash == newMeta.hash;
            assert(isOld || isNew);
            if (!tripped) {
                assert(isNew);
            }
            std::span<const uint8_t> pem;
            assert(acquireMqttPem(cur.revision, pem) == Result::kOk);
            assert(std::ranges::equal(pem,
                                      bytes(isNew ? ca_fixture::kFarFuture : ca_fixture::kValid)));
            releaseMqttPem();
        });
    assert(applyCuts >= 2U);

    // 阶段三：瞬态 NVS 读错误注入不得破坏既有证书槽，恢复后重读完整还原。
    verifyCleanMqtt(newMeta.hash, ca_fixture::kFarFuture);
    fake_nvs_fail_key_read("mqtt", ESP_FAIL);
    load();
    Info meta{};
    assert(info(Target::kMqtt, now, meta) == Result::kStorage && meta.state == State::kNone);
    load();
    verifyCleanMqtt(newMeta.hash, ca_fixture::kFarFuture);
}
} // namespace

/** @brief 运行 CA 主机回归。 @retval 0 全部通过。 */
int main()
{
    assert(nvs_store_init() == ESP_OK);
    load();
    testVerify();
    testStorage();
    testRotationStorage();
    testRemoteUploadExpiry();
    testSlotSnapshots();
    testExpiredSticky();
    utcCheck();
    caTimeCheck();
    testAcquirePem();
    testPowerLossTraversalAndReadErrors();
    return 0;
}
