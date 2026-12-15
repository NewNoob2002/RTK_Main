// 用真实启动迁移、Registry 和 C6 双副本接口 对照旧 EEPROM 样本及 NVS 故障路径。
// 单进程单线程，每个 CTest 场景从空 NVS 开始。
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <source_location>
#include <span>
#include <string_view>

#include "FakeNvs.h"
#include "NvsStoreBoot.h"
#include "fw/Log.hpp"
#include "modules/storage/CfgRecords.hpp"
#include "modules/storage/LegacyMigration.hpp"

// 下列偏移、宽度与期望字节独立引用 ADR，避免复制被测常量造成漏检。
// NOLINTBEGIN(readability-magic-numbers)
namespace {

using app::store::migrateLegacyEeprom;
using Blob = std::array<uint8_t, 2280>;
using Pn = std::array<uint8_t, NVS_STORE_PN_BYTES>;

unsigned s_scratch_calls = 0;
unsigned s_summary_logs = 0;
bool s_scratch_fails = false;

/** @brief 始终检查期望并报告调用位置，Release 构建同样执行。 */
void check(bool passed, std::source_location where = std::source_location::current())
{
    if (!passed) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): 主机失败诊断保留源行号。
        std::fprintf(stderr, "%s:%u: check failed\n", where.file_name(), where.line());
        std::abort();
    }
}

/** @brief 提供测试用启动缓冲，可模拟分配失败。 */
esp_err_t withScratch(nvs_store_recover_fn read)
{
    ++s_scratch_calls;
    if (s_scratch_fails) {
        return read(nullptr, 0U);
    }
    std::array<uint8_t, NVS_STORE_EEPROM_MAX> buffer{};
    return read(buffer.data(), buffer.size());
}

/** @brief 调用固件实际迁移入口，模拟 cfg 和系统实例的初始化流程。 */
void boot()
{
    nvs_store_set_boot_scratch(&withScratch);
    nvs_store_set_boot_migration(&migrateLegacyEeprom);
    check(nvs_store_init() == ESP_OK);
}

/** @brief 以只读或读写方式打开测试所需命名空间。 */
nvs_handle_t open(const char *partition, const char *ns, nvs_open_mode_t mode)
{
    nvs_handle_t handle = 0U;
    check(nvs_open_from_partition(partition, ns, mode, &handle) == ESP_OK);
    return handle;
}

/** @brief 放入旧 EEPROM blob，保持 NVS 实例可供启动读取。 */
void seed(std::span<const uint8_t> blob)
{
    check(nvs_store_init() == ESP_OK);
    const auto handle = open(NVS_STORE_SYSTEM_PARTITION, "eeprom", NVS_READWRITE);
    check(nvs_set_blob(handle, "eeprom", blob.data(), blob.size()) == ESP_OK);
    check(nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
}

/** @brief 加载任务随附的真机原始 blob。 */
Blob loadGolden(const char *path)
{
    Blob blob{};
    auto *file = std::fopen(path, "rb");
    check(file != nullptr);
    check(std::fread(blob.data(), 1U, blob.size(), file) == blob.size());
    check(std::fgetc(file) == EOF);
    check(std::fclose(file) == 0);
    return blob;
}

/** @brief 检查 cfg 的指定键不存在。 */
void expectMissing(const char *ns, const char *key)
{
    nvs_handle_t handle = 0U;
    auto err = nvs_store_open_cfg(ns, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        err = nvs_find_key(handle, key, nullptr);
        nvs_close(handle);
    }
    check(err == ESP_ERR_NVS_NOT_FOUND);
}

/** @brief 检查迁移结束标记的完整值。 */
void expectDone(std::string_view expected)
{
    const auto handle = open(NVS_STORE_CFG_PARTITION, "mig", NVS_READONLY);
    std::array<char, 8> value{};
    size_t len = value.size();
    check(nvs_get_str(handle, "done", value.data(), &len) == ESP_OK);
    check(len == expected.size() + 1U && value.data() == expected);
    nvs_close(handle);
}

/** @brief 检查一份已提交的定长 blob 值。 */
void expectBlob(const char *partition, const char *ns, const char *key,
                std::span<const uint8_t> expected)
{
    const auto handle = open(partition, ns, NVS_READONLY);
    std::array<uint8_t, NVS_STORE_EEPROM_MAX> value{};
    size_t len = value.size();
    check(nvs_get_blob(handle, key, value.data(), &len) == ESP_OK);
    check(std::ranges::equal(expected, std::span{value}.first(len)));
    nvs_close(handle);
}

/** @brief 检查一次成功迁移的来源长度和三项计数。 */
void expectStats(uint16_t sourceLen, std::array<uint8_t, 3> expected)
{
    const auto handle = open(NVS_STORE_CFG_PARTITION, "mig", NVS_READONLY);
    uint16_t len = 0U;
    check(nvs_get_u16(handle, "src_len", &len) == ESP_OK && len == sourceLen);
    nvs_close(handle);
    expectBlob(NVS_STORE_CFG_PARTITION, "mig", "stats", expected);
}

/** @brief 分别读两个底层 NVS 实例，确认身份完全相同。 */
void expectIdentity(std::string_view sn, const Pn &pn)
{
    for (const bool system : {false, true}) {
        const char *partition = system ? NVS_STORE_SYSTEM_PARTITION : NVS_STORE_CFG_PARTITION;
        const char *ns = system ? NVS_STORE_BACKUP_NAMESPACE : NVS_STORE_FACTORY_NAMESPACE;
        const auto handle = open(partition, ns, NVS_READONLY);
        std::array<char, NVS_STORE_SN_MAX + 1U> value{};
        size_t len = value.size();
        check(nvs_get_str(handle, "sn", value.data(), &len) == ESP_OK);
        check(len == sn.size() + 1U && value.data() == sn);
        nvs_close(handle);
        expectBlob(partition, ns, "pn", pn);
    }
}

constexpr Pn kGoldenPn{'1', '3', '2', '2', '1', '5', '0', '3', '0', '1', '0', '3', '2'};

/** @brief 以真机样本扩展到 2560 B，确认 V3.1 长度分支及源字节保留。 */
void checkV31(const Blob &golden)
{
    std::array<uint8_t, 2560> v31{};
    v31.fill(0xFFU);
    std::ranges::copy(golden, v31.begin());
    seed(v31);
    boot();
    expectDone("v1");
    expectStats(2560U, {2U, 0U, 0U});
    expectIdentity("202061126", kGoldenPn);
    expectBlob(NVS_STORE_SYSTEM_PARTITION, "eeprom", "eeprom", v31);
}

/** @brief SN/PN 满宽时保留 16 字节，SN 的字符串终止符在目标中追加。 */
void checkBoundaries()
{
    Blob blob{};
    blob.fill(0xFFU);
    std::ranges::fill(std::span{blob}.subspan(200U, 16U), 'S');
    std::ranges::fill(std::span{blob}.subspan(216U, 16U), 'P');
    Pn pn{};
    pn.fill('P');
    seed(blob);
    boot();
    expectDone("v1");
    expectStats(2280U, {2U, 0U, 0U});
    expectIdentity("SSSSSSSSSSSSSSSS", pn);
}

/** @brief 验证非法身份与未设置的控制字符或空串计数。 */
void checkText(std::string_view scenario)
{
    Blob blob{};
    blob.fill(0xFFU);
    if (scenario == "invalid") {
        std::ranges::copy(std::string_view{"a b"}, std::span{blob}.subspan(200U).begin());
        blob[203U] = 0U;
        blob[216U] = 0x80U;
    } else {
        blob[200U] = '\n';
        blob[216U] = 0U;
    }
    seed(blob);
    boot();
    expectDone("v1");
    if (scenario == "invalid") {
        expectStats(2280U, {0U, 0U, 2U});
    } else {
        expectStats(2280U, {0U, 2U, 0U});
    }
    expectMissing(NVS_STORE_FACTORY_NAMESPACE, "sn");
    expectMissing(NVS_STORE_FACTORY_NAMESPACE, "pn");
}

/** @brief 预存出厂身份，验证原值优先。 */
void checkPreserve(const Blob &golden)
{
    seed(golden);
    constexpr Pn kNewPn{'N', 'E', 'W'};
    check(nvs_store_set_sn("NEW-SN") == ESP_OK);
    check(nvs_store_set_pn(kNewPn.data()) == ESP_OK);
    boot();
    expectDone("v1");
    expectStats(2280U, {0U, 2U, 0U});
    expectIdentity("NEW-SN", kNewPn);
}

/** @brief cfg 中存在异类型 SN 时保留原键，并继续迁移 PN。 */
void checkExistingType(const Blob &golden)
{
    seed(golden);
    auto handle = open(NVS_STORE_CFG_PARTITION, NVS_STORE_FACTORY_NAMESPACE, NVS_READWRITE);
    check(nvs_set_u8(handle, "sn", 9U) == ESP_OK);
    check(nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
    boot();
    expectDone("v1");
    expectStats(2280U, {1U, 1U, 0U});
    handle = open(NVS_STORE_CFG_PARTITION, NVS_STORE_FACTORY_NAMESPACE, NVS_READONLY);
    uint8_t value = 0U;
    check(nvs_get_u8(handle, "sn", &value) == ESP_OK && value == 9U);
    nvs_close(handle);
    expectBlob(NVS_STORE_CFG_PARTITION, NVS_STORE_FACTORY_NAMESPACE, "pn", kGoldenPn);
    expectBlob(NVS_STORE_SYSTEM_PARTITION, NVS_STORE_BACKUP_NAMESPACE, "pn", kGoldenPn);
}

/** @brief 完成标记存在时即使源仍存在也不申请缓冲或重写。 */
void expectNoRepeat()
{
    const auto writes = fake_nvs_writes();
    const auto buffers = s_scratch_calls;
    boot();
    check(fake_nvs_writes() == writes && s_scratch_calls == buffers);
}

/** @brief 校验中途写入、读回、标记提交、分配失败均可重试。 */
void checkFailure(std::string_view scenario, const Blob &golden)
{
    seed(golden);
    std::array<uint8_t, 3> expected{0U, 2U, 0U};
    if (scenario == "write_failure") {
        fake_nvs_fail_key_write("pn");
        expected = {1U, 1U, 0U};
    } else if (scenario == "readback_failure") {
        fake_nvs_corrupt_key_read("pn");
    } else if (scenario == "marker_failure") {
        fake_nvs_fail_key_commit("done");
    } else {
        s_scratch_fails = true;
        expected = {2U, 0U, 0U};
    }
    boot();
    expectMissing(NVS_STORE_MIG_NAMESPACE, "done");
    check(s_summary_logs == 0U);
    if (scenario == "write_failure") {
        std::array<char, NVS_STORE_SN_MAX + 1U> sn{};
        check(nvs_store_get_sn(sn.data(), sn.size()) == ESP_OK);
        check(std::string_view{sn.data()} == "202061126");
        expectMissing(NVS_STORE_FACTORY_NAMESPACE, "pn");
        check(nvs_store_set_sn("UPDATED") == ESP_OK);
    }
    s_scratch_fails = false;
    boot();
    expectDone("v1");
    expectStats(2280U, expected);
    check(s_summary_logs == 1U && s_scratch_calls == 2U);
    expectIdentity(scenario == "write_failure" ? "UPDATED" : "202061126", kGoldenPn);
    expectNoRepeat();
}

/** @brief 无源、不支持长度、全空源均只按其约定提交元数据。 */
void checkEmpty(std::string_view scenario)
{
    std::array<uint8_t, 2561> empty{};
    empty.fill(0xFFU);
    if (scenario == "none") {
        boot();
        expectDone("none");
    } else if (scenario == "bad_len" || scenario == "bad_len_large") {
        seed(std::span{empty}.first(scenario == "bad_len" ? 2279U : empty.size()));
        boot();
        expectDone("bad_len");
    } else {
        seed(std::span{empty}.first(2280U));
        boot();
        expectDone("v1");
        expectStats(2280U, {0U, 2U, 0U});
    }
    check(s_scratch_calls == (scenario == "unset" ? 1U : 0U));
    expectMissing(NVS_STORE_FACTORY_NAMESPACE, "sn");
    expectMissing(NVS_STORE_FACTORY_NAMESPACE, "pn");
    expectNoRepeat();
}

/** @brief 金样验证以及恢复出厂后保留迁移标记和身份的验证。 */
void checkGolden(const Blob &golden, bool reset)
{
    seed(golden);
    boot();
    expectDone("v1");
    expectStats(2280U, {2U, 0U, 0U});
    expectIdentity("202061126", kGoldenPn);
    expectBlob(NVS_STORE_SYSTEM_PARTITION, "eeprom", "eeprom", golden);
    if (reset) {
        const auto handle = open(NVS_STORE_CFG_PARTITION, "rtk", NVS_READWRITE);
        check(nvs_set_u8(handle, "pair_next", 1U) == ESP_OK);
        check(nvs_commit(handle) == ESP_OK);
        nvs_close(handle);
        const auto alarm = open(NVS_STORE_CFG_PARTITION, "alarm", NVS_READWRITE);
        constexpr std::array<uint8_t, 9> kRecord{1, 0, 9, 0, 1, 10, 0, 0, 7};
        check(nvs_set_blob(alarm, "net_lost", kRecord.data(), kRecord.size()) == ESP_OK);
        check(nvs_commit(alarm) == ESP_OK);
        nvs_close(alarm);
        const auto link = open(NVS_STORE_CFG_PARTITION, "link", NVS_READWRITE);
        constexpr auto kPolicy = app::store::PairPolicyRecord::encode({false, false});
        check(nvs_set_blob(link, "pair_pol", &kPolicy, sizeof(kPolicy)) == ESP_OK);
        check(nvs_commit(link) == ESP_OK);
        nvs_close(link);
        check(nvs_store_erase_user() == ESP_OK);
        expectMissing("link", "pair_pol");
        expectMissing("alarm", "net_lost");
        expectNoRepeat();
        expectDone("v1");
        expectIdentity("202061126", kGoldenPn);
        expectBlob(NVS_STORE_SYSTEM_PARTITION, "eeprom", "eeprom", golden);
        expectMissing("rtk", "pair_next");
    }
    expectNoRepeat();
}

constexpr auto *kCfg = NVS_STORE_CFG_PARTITION;
constexpr auto *kSystem = NVS_STORE_SYSTEM_PARTITION;
constexpr std::array<uint8_t, 8U> kHeight{0U, 0U, 0U, 0U, 0U, 0U, 0xF8U, 0x3FU};
constexpr std::array<uint8_t, 6U> kSat{12U, 1U, 0U, 1U, 1U, 1U};
constexpr std::array<uint8_t, 6U> kAlarms{1U, 2U, 3U, 4U, 5U, 6U};
constexpr std::array<uint8_t, 42U> kJson{'j', 's'};
constexpr std::array<uint8_t, 4U> kJsonExt{1U, 1U, 1U, 0U};
constexpr std::array<uint8_t, 262U> kMqtt{'m', 'q', 't', 't'};
constexpr auto kNtrip = [] {
    std::array<uint8_t, 135U> raw{'n', 't'};
    raw[64U] = 'm';    // mount
    raw[96U] = 'u';    // user
    raw[113U] = 'p';   // password
    raw[130U] = 0x99U; // port 2201
    raw[131U] = 0x08U;
    raw[132U] = 1U;  // enable
    raw[133U] = 11U; // GGA interval
    raw[134U] = 2U;  // RTCM source
    return raw;
}();
constexpr std::array<uint8_t, 1U> kMarker{0xA5U};

/** @brief 放入测试 blob 并提交。 */
void seedCfgBlob(const char *ns, const char *key, std::span<const uint8_t> value)
{
    const auto handle = open(kCfg, ns, NVS_READWRITE);
    check(nvs_set_blob(handle, key, value.data(), value.size()) == ESP_OK);
    check(nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
}

/** @brief 放入测试开关并提交。 */
void seedCfgU8(const char *ns, const char *key, uint8_t value)
{
    const auto handle = open(kCfg, ns, NVS_READWRITE);
    check(nvs_set_u8(handle, key, value) == ESP_OK);
    check(nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
}

/** @brief 检查已保存的开关。 */
void expectU8(const char *ns, const char *key, uint8_t expected)
{
    const auto handle = open(kCfg, ns, NVS_READONLY);
    uint8_t actual = 0U;
    check(nvs_get_u8(handle, key, &actual) == ESP_OK && actual == expected);
    nvs_close(handle);
}

/** @brief 放入旧布局版本。 */
void seedLayout(uint16_t version)
{
    const auto handle = open(kCfg, "mig", NVS_READWRITE);
    check(nvs_set_u16(handle, "layout", version) == ESP_OK);
    check(nvs_commit(handle) == ESP_OK);
    nvs_close(handle);
}

/** @brief 用 ADR 的字面值核对布局版本及类型。 */
void expectLayout(uint16_t expected)
{
    const auto handle = open(kCfg, "mig", NVS_READONLY);
    uint16_t actual = 0U;
    check(nvs_get_u16(handle, "layout", &actual) == ESP_OK && actual == expected);
    nvs_close(handle);
}

/** @brief 按 ADR-0029 §2（4 字节头：ver/rsv/u16 len LE）生成期望的合并 HTTP 记录。 */
auto httpBytes(std::span<const uint8_t, 42U> base, std::span<const uint8_t, 4U> ext)
{
    std::array<uint8_t, 50U> raw{1U, 0U, 50U, 0U};
    std::ranges::copy(base, std::span{raw}.subspan<4U>().begin());
    std::ranges::copy(ext, std::span{raw}.subspan<46U>().begin());
    return raw;
}

/** @brief 按 ADR-0029 §2（4 字节头：ver/rsv/u16 len LE）生成期望的合并 NTRIP 记录。 */
auto ntripBytes(uint8_t tls, bool enabled = true)
{
    std::array<uint8_t, 236U> raw{3U, 0U, 236U, 0U};
    std::ranges::copy(std::span{kNtrip}.first<113U>(), std::span{raw}.subspan<4U>().begin());
    std::ranges::copy(std::span{kNtrip}.subspan<113U, 17U>(),
                      std::span{raw}.subspan<164U>().begin());
    std::ranges::copy(std::span{kNtrip}.last<5U>(), std::span{raw}.subspan<228U>().begin());
    raw[230U] = static_cast<uint8_t>(enabled);
    raw[233U] = tls;
    raw[235U] = 1U; // ca_custom 默认严格校验。
    return raw;
}

/** @brief 验证完整迁移，含旧版本优先、合并记录中途重入及保留 rtk 下未知键。 */
void checkLayoutAll(bool reenter)
{
    boot(); // EEPROM hook 先行，无 EEPROM 时仍写 mig/done。
    if (reenter) {
        seedLayout(1U);
        const std::array<uint8_t, 8U> stale{};
        seedCfgBlob("gnss", "ant_h", stale);
        seedCfgBlob("http", "srv", httpBytes(kJson, std::array<uint8_t, 4U>{1U}));
        auto partiallyMoved = ntripBytes(0U);
        partiallyMoved[4U] = 'x';
        seedCfgBlob("ntrip", "cfg", partiallyMoved);
    } else {
        seedCfgBlob("rtk", "json_srv", kJson);
    }
    seedCfgBlob("rtk", "ant_height", kHeight);
    seedCfgU8("rtk", "ppp_enable", 1U);
    seedCfgBlob("rtk", "sat_cfg", kSat);
    seedCfgBlob("rtk", "alarm_wl", kAlarms);
    seedCfgU8("rtk", "pair_next", 1U);
    seedCfgBlob("rtk", "json_ext", kJsonExt);
    seedCfgBlob("rtk", "ntrip_v1", kNtrip);
    seedCfgU8("rtk", "ntrip_tls", 1U);
    seedCfgBlob("rtk", "mqtt_v1", kMqtt);
    seedCfgBlob("rtk", "unknown_keep", kMarker);
    seedCfgBlob("gnss", "marker", kMarker);

    app::store::migrateCfgLayout();
    expectLayout(2U);
    expectDone("none");
    expectBlob(kCfg, "gnss", "ant_h", kHeight);
    expectU8("gnss", "ppp", 1U);
    expectBlob(kCfg, "gnss", "sat_cfg", kSat);
    expectBlob(kCfg, "gnss", "marker", kMarker);
    expectBlob(kCfg, "link", "alarm_wl", kAlarms);
    expectU8("link", "pair_next", 1U);
    expectBlob(kCfg, "http", "srv", httpBytes(kJson, kJsonExt));
    expectBlob(kCfg, "ntrip", "cfg", ntripBytes(1U));
    expectBlob(kCfg, "mqtt", "cfg", kMqtt);
    for (const auto *key : {"ant_height", "ppp_enable", "sat_cfg", "alarm_wl", "pair_next",
                            "json_srv", "json_ext", "ntrip_v1", "ntrip_tls", "mqtt_v1"}) {
        expectMissing("rtk", key);
    }
    // ADR-0029 §4.3：rtk 中不认识的键不迁移也不删除，不影响版本升级。
    expectBlob(kCfg, "rtk", "unknown_keep", kMarker);
    expectMissing("ntrip", "prof1");
    expectMissing("wifi", "sta");
    const auto writes = fake_nvs_writes();
    app::store::migrateCfgLayout();
    check(fake_nvs_writes() == writes);
}

/** @brief 验证部分旧键缺失、旧 MQTT 短记录及 TLS 永久非法时停用连接并删除损坏旧键。 */
void checkLayoutPartial(std::string_view scenario)
{
    boot();
    seedCfgBlob("rtk", "ntrip_v1", kNtrip);
    if (scenario == "tls_invalid") {
        seedCfgU8("rtk", "ntrip_tls", 2U);
    } else if (scenario == "tls_wrong_type") {
        seedCfgBlob("rtk", "ntrip_tls", kMarker);
    } else {
        seedCfgBlob("ntrip", "cfg", ntripBytes(1U));
    }
    const auto smallMqtt = std::span{kMqtt}.first<166U>();
    seedCfgBlob("rtk", "mqtt_v1", smallMqtt);
    app::store::migrateCfgLayout();
    expectLayout(2U);
    expectBlob(kCfg, "ntrip", "cfg", ntripBytes(0U, scenario == "partial"));
    expectBlob(kCfg, "mqtt", "cfg", smallMqtt);
    expectMissing("rtk", "mqtt_v1");
    expectMissing("rtk", "ntrip_v1");
    expectMissing("rtk", "ntrip_tls");
    expectMissing("http", "srv");
    expectMissing("link", "pair_next");
}

/** @brief 验证暂时失败（读回不一致）保留旧键且不升级版本，下次启动重试成功后升级。 */
void checkLayoutTransientFailure()
{
    boot();
    seedCfgBlob("rtk", "ant_height", kHeight);
    seedCfgBlob("rtk", "sat_cfg", kSat);
    seedCfgU8("rtk", "ppp_enable", 1U);
    seedCfgU8("rtk", "pair_next", 1U);
    seedCfgBlob("gnss", "marker", kMarker);
    fake_nvs_corrupt_key_read("ant_h");
    app::store::migrateCfgLayout();
    // 暂时失败时 mig/layout 不升级，旧键保留待重试，其余键正常完成迁移。
    expectMissing("mig", "layout");
    expectMissing("gnss", "ant_h");
    expectBlob(kCfg, "rtk", "ant_height", kHeight);
    expectBlob(kCfg, "gnss", "sat_cfg", kSat);
    expectBlob(kCfg, "gnss", "marker", kMarker);
    expectU8("gnss", "ppp", 1U);
    expectU8("link", "pair_next", 1U);
    expectMissing("rtk", "pair_next");

    // 下次启动重试后补迁成功，删除旧键并升级版本。
    app::store::migrateCfgLayout();
    expectLayout(2U);
    expectBlob(kCfg, "gnss", "ant_h", kHeight);
    expectMissing("rtk", "ant_height");
}

/** @brief 验证永久失败（旧键长度或校验错）删除损坏旧键并升级版本，不影响其他键。 */
void checkLayoutPermanentFailure()
{
    boot();
    const std::array<uint8_t, 3U> badHeight{1U, 2U, 3U};
    seedCfgBlob("rtk", "ant_height", badHeight);
    seedCfgU8("rtk", "ppp_enable", 9U);
    seedCfgBlob("rtk", "json_srv", badHeight);
    seedCfgU8("rtk", "pair_next", 1U);
    seedCfgBlob("gnss", "marker", kMarker);

    app::store::migrateCfgLayout();
    expectLayout(2U);
    expectMissing("rtk", "ant_height");
    expectMissing("rtk", "ppp_enable");
    expectMissing("rtk", "json_srv");
    expectMissing("rtk", "pair_next");
    expectMissing("gnss", "ant_h");
    expectMissing("gnss", "ppp");
    expectMissing("http", "srv");
    expectBlob(kCfg, "gnss", "marker", kMarker);
    expectU8("link", "pair_next", 1U);
}

/** @brief 验证降级时连不能解析的新记录也原样保留。 */
void checkLayoutFuture()
{
    boot();
    seedLayout(3U);
    seedCfgBlob("rtk", "ant_height", kHeight);
    seedCfgBlob("ntrip", "cfg", kMarker);
    const auto writes = fake_nvs_writes();
    check(app::store::migrateCfgLayout() == app::store::LayoutStatus::kNewer);
    expectLayout(3U);
    expectBlob(kCfg, "rtk", "ant_height", kHeight);
    expectBlob(kCfg, "ntrip", "cfg", kMarker);
    expectMissing("gnss", "ant_h");
    check(fake_nvs_writes() == writes);
}

/** @brief 验证 ADR-0029 §4.4：低于最低版本清非 fence 用户域；当前版本坏记录仅删该键。 */
void checkLayoutRecovery(std::string_view scenario)
{
    boot();
    const std::array userSpaces{"rtk", "http", "ntrip", "gnss", "link", "mqtt", "wifi"};
    for (const auto *ns : userSpaces) {
        seedCfgBlob(ns, "marker", kMarker);
    }
    for (const auto *ns : {"fence", "ca", "fac", "mig"}) {
        seedCfgBlob(ns, "marker", kMarker);
    }
    const auto backup = open(kSystem, "facbk", NVS_READWRITE);
    check(nvs_set_blob(backup, "marker", kMarker.data(), kMarker.size()) == ESP_OK);
    check(nvs_commit(backup) == ESP_OK);
    nvs_close(backup);
    if (scenario == "old") {
        seedLayout(0U);
        app::store::migrateCfgLayout();
        expectLayout(2U);
        for (const auto *ns : userSpaces) {
            expectMissing(ns, "marker");
        }
    } else {
        seedLayout(2U);
        const char *targetNs = nullptr;
        const char *targetKey = nullptr;
        if (scenario == "corrupt_http") {
            auto raw = httpBytes(kJson, kJsonExt);
            raw[0U] = 0xFFU; // 未识别版本。
            seedCfgBlob("http", "srv", raw);
            targetNs = "http";
            targetKey = "srv";
        } else if (scenario == "bad_rsv") {
            auto raw = httpBytes(kJson, kJsonExt);
            raw[1U] = 1U; // 保留字节非零。
            seedCfgBlob("http", "srv", raw);
            targetNs = "http";
            targetKey = "srv";
        } else if (scenario == "corrupt_ntrip") {
            seedCfgU8("ntrip", "cfg", 1U); // 类型错。
            targetNs = "ntrip";
            targetKey = "cfg";
        } else {
            std::array<uint8_t, 141U> raw{2U, 0U, 141U, 0U}; // 比当前结构长。
            seedCfgBlob("ntrip", "cfg", raw);
            targetNs = "ntrip";
            targetKey = "cfg";
        }
        app::store::migrateCfgLayout();
        expectLayout(2U);
        expectMissing(targetNs, targetKey);
        // 仅删损坏单键，同命名空间与其余用户命名空间的键均保留。
        for (const auto *ns : userSpaces) {
            expectBlob(kCfg, ns, "marker", kMarker);
        }
    }
    for (const auto *ns : {"fence", "ca", "fac", "mig"}) {
        expectBlob(kCfg, ns, "marker", kMarker);
    }
    expectBlob(kSystem, "facbk", "marker", kMarker);
    expectDone("none");
    check(fake_nvs_erases(true) == 0U && fake_nvs_erases(false) == 0U);
}

/** @brief 验证短记录保留且按结构默认值补足。 */
void checkLayoutShort()
{
    boot();
    seedLayout(2U);
    auto http = httpBytes(kJson, kJsonExt);
    http[2U] = 46U;
    http[3U] = 0U;
    const auto httpShort = std::span{http}.first<46U>();
    std::array<uint8_t, 140U> ntrip{2U};
    std::ranges::copy(kNtrip, std::span{ntrip}.subspan<4U>().begin());
    ntrip[2U] = 139U;
    ntrip[3U] = 0U;
    const auto ntripShort = std::span{ntrip}.first<139U>();
    seedCfgBlob("http", "srv", httpShort);
    seedCfgBlob("ntrip", "cfg", ntripShort);
    app::store::migrateCfgLayout();
    expectBlob(kCfg, "http", "srv", httpShort);
    expectBlob(kCfg, "ntrip", "cfg", ntripShort);
    app::store::HttpRecord httpRecord{};
    app::store::NtripRecord ntripRecord{};
    check(app::store::decodeRecord(httpShort, httpRecord));
    check(httpRecord.base == kJson && httpRecord.ext == std::array<uint8_t, 4U>{1U});
    check(app::store::decodeRecord(ntripShort, ntripRecord));
    check(ntripRecord.tls == 0U && ntripRecord.fields.interval == 11U);
    const std::array<uint8_t, 4U> header{2U, 0U, 4U, 0U};
    check(app::store::decodeRecord(header, ntripRecord));
    check(ntripRecord.fields.portLo == 0x35U && ntripRecord.fields.portHi == 0x08U &&
          ntripRecord.fields.interval == 10U);
}

/** @brief 验证合并迁移遇到目标暂时读失败时不覆写唯一有效目标，待下次启动补完。 */
void checkLayoutTargetReadFailure()
{
    boot();
    constexpr std::array<uint8_t, 4U> kDefaultExt{1U, 0U, 0U, 0U};
    const auto savedHttp = httpBytes(kJson, kDefaultExt);
    seedCfgBlob("http", "srv", savedHttp);
    seedCfgBlob("rtk", "json_ext", kJsonExt);
    const auto savedNtrip = ntripBytes(0U);
    seedCfgBlob("ntrip", "cfg", savedNtrip);
    seedCfgU8("rtk", "ntrip_tls", 1U);

    fake_nvs_fail_key_read("srv", ESP_FAIL);
    check(app::store::migrateCfgLayout() == app::store::LayoutStatus::kCompatible);
    expectMissing("mig", "layout");
    expectBlob(kCfg, "http", "srv", savedHttp);
    expectBlob(kCfg, "rtk", "json_ext", kJsonExt);

    fake_nvs_fail_key_read("cfg", ESP_FAIL);
    seedCfgU8("rtk", "ntrip_tls", 1U);
    seedCfgBlob("ntrip", "cfg", savedNtrip);
    check(app::store::migrateCfgLayout() == app::store::LayoutStatus::kCompatible);
    expectMissing("mig", "layout");
    expectBlob(kCfg, "ntrip", "cfg", savedNtrip);
    expectU8("rtk", "ntrip_tls", 1U);

    check(app::store::migrateCfgLayout() == app::store::LayoutStatus::kCompatible);
    expectLayout(2U);
    const auto mergedHttp = httpBytes(kJson, kJsonExt);
    expectBlob(kCfg, "http", "srv", mergedHttp);
    expectMissing("rtk", "json_ext");
    const auto mergedNtrip = ntripBytes(1U);
    expectBlob(kCfg, "ntrip", "cfg", mergedNtrip);
    expectMissing("rtk", "ntrip_tls");
}

/** @brief 派发布局迁移场景。 */
void checkLayout(std::string_view scenario)
{
    if (scenario == "all" || scenario == "reenter") {
        checkLayoutAll(scenario == "reenter");
    } else if (scenario == "partial" || scenario.starts_with("tls_")) {
        checkLayoutPartial(scenario);
    } else if (scenario == "read_failure") {
        checkLayoutTransientFailure();
    } else if (scenario == "target_read_failure") {
        checkLayoutTargetReadFailure();
    } else if (scenario == "permanent_failure") {
        checkLayoutPermanentFailure();
    } else if (scenario == "future") {
        checkLayoutFuture();
    } else if (scenario == "short") {
        checkLayoutShort();
    } else {
        check(scenario == "old" || scenario == "corrupt_http" || scenario == "bad_rsv" ||
              scenario == "corrupt_ntrip" || scenario == "overlong");
        checkLayoutRecovery(scenario);
    }
}

} // namespace

namespace fw {

/** @brief 捕获迁移摘要，不启用主机日志设施。 */
void logLine(LogLevel, TraceCat cat, const char *fmt, ...) noexcept
{
    if (cat == TraceCat::kStore && std::string_view{fmt}.starts_with("Legacy config migrated:")) {
        ++s_summary_logs;
    }
}

} // namespace fw

/** @brief 每个场景独立运行以隔离 NVS 替身状态。 */
// NOLINTNEXTLINE(misc-const-correctness): main 的标准签名。
int main(int argc, char **argv)
{
    check(argc == 3);
    const auto args = std::span{argv, size_t{3U}};
    const std::string_view scenario{args[1U]};
    if (scenario.starts_with("layout_")) {
        checkLayout(scenario.substr(std::string_view{"layout_"}.size()));
    } else if (scenario == "none" || scenario == "unset" || scenario.starts_with("bad_len")) {
        checkEmpty(scenario);
    } else if (scenario == "boundaries") {
        checkBoundaries();
    } else if (scenario == "invalid" || scenario == "control_text") {
        checkText(scenario);
    } else {
        const auto golden = loadGolden(args[2U]);
        if (scenario == "v31") {
            checkV31(golden);
        } else if (scenario == "preserve") {
            checkPreserve(golden);
        } else if (scenario == "existing_type") {
            checkExistingType(golden);
        } else if (scenario.ends_with("_failure")) {
            checkFailure(scenario, golden);
        } else {
            check(scenario == "golden" || scenario == "freset");
            checkGolden(golden, scenario == "freset");
        }
    }
}
// NOLINTEND(readability-magic-numbers)
