// 围栏控制台命令与帮助。
// REPL 单任务调用；同步等候 kLink 返回小快照或记录，再输出。
#include "modules/fence/FenceModule.hpp"

#include <array>
#include <cinttypes>
#include <cstdlib>
#include <cstring>

#include "AppContext.hpp"
#include "cli/Out.hpp"
#include "modules/fence/FenceWire.hpp"
#if RTK_GNSS_ENABLED
#include "modules/gnss/GnssBaseConfig.hpp"
#endif

namespace app {
namespace {
using namespace fence;

/** @brief 解析非负十进制字节。 @param text: 参数。 @param limit: 最大允许值。 @param out: 输出。 @retval 合法时为真。 */
bool parseByte(const char *text, uint8_t limit, uint8_t &out) noexcept
{
    char *end{};
    if (text[0] < '0' || text[0] > '9') {
        return false;
    }
    const auto value = std::strtoul(text, &end, 10);
    if (*end != '\0' || value > limit) {
        return false;
    }
    // 已按 u8 范围校验。
    out = static_cast<uint8_t>(value);
    return true;
}

/** @brief 取得控制台围栏错误文本。 @param code: 业务结果。 @retval 稳定的命令行错误名。 */
const char *resultName(Code code) noexcept
{
    switch (code) {
    case Code::kVersionConflict:
        return "version_conflict";
    case Code::kInvalid:
        return "invalid";
    case Code::kFull:
        return "full";
    case Code::kNotFound:
        return "not_found";
    case Code::kBusy:
        return "busy";
    case Code::kIo:
        return "io_error";
    case Code::kOutOfRange:
        return "out_of_range";
    case Code::kDuplicateName:
        return "duplicate_name";
    case Code::kRevisionExhausted:
        return "revision_exhausted";
    default:
        return "invalid";
    }
}

/** @brief 输出业务结果或 CLI 错误。 @param op: 变更操作。 @retval 控制台结果。 */
int change(const FenceOp &op) noexcept
{
    FenceResult result{};
    const auto status = appContext().fence.submit(op, result);
    if (!fw::isOk(status)) {
        return cli::fail("%s", fw::toString(status));
    }
    if (result.code != Code::kOk) {
        return cli::fail("%s", resultName(result.code));
    }
    cli::outPrintf("slot=%u ver=%" PRIu32 " set_ver=%" PRIu32 "\n", unsigned(result.slot),
                   result.ver, result.setVer);
    return 0;
}

/** @brief 把两个文本字段转成定点和原始 double。 @param lat: 纬度文本。 @param lon: 经度文本。 @param out: 点。 @retval 合法时为真。 */
bool parsePoint(const char *lat, const char *lon, Point &out) noexcept
{
#if RTK_GNSS_ENABLED
    int64_t latE9{};
    int64_t lonE9{};
    if (!parseScaledDecimal(lat, 9U, latE9) || !parseScaledDecimal(lon, 9U, lonE9) ||
        latE9 < -90000000000LL || latE9 > 90000000000LL || lonE9 < -180000000000LL ||
        lonE9 > 180000000000LL) {
        return false;
    }
    return quantize(double(latE9) * 1e-9, double(lonE9) * 1e-9, out);
#else
    char *a{};
    char *b{};
    const double latitude = std::strtod(lat, &a);
    const double longitude = std::strtod(lon, &b);
    return a != lat && b != lon && *a == '\0' && *b == '\0' && quantize(latitude, longitude, out);
#endif
}

/** @brief 显示十槽摘要。 @param argc: 参数数。 @retval 控制台结果。 */
int list(void *, int argc, char **) noexcept
{
    struct Snapshot {
        std::array<Slot, kSlots> slots{};
        uint32_t setVer{};
    } snapshot;
    if (argc != 1) {
        return cli::fail("usage: fence list");
    }
    const auto status = appContext().fence.access(
        [](FenceModule &module, void *user) noexcept {
            // 回调与 Snapshot 在同步 access 中成对绑定。
            auto &out = *static_cast<Snapshot *>(user);
            out.slots = module.store().list();
            out.setVer = module.store().setVer();
        },
        &snapshot);
    if (!fw::isOk(status)) {
        return cli::fail("%s", fw::toString(status));
    }
    cli::outPrintf("set_ver=%" PRIu32 "\n", snapshot.setVer);
    for (size_t i = 0U; i < snapshot.slots.size(); ++i) {
        const auto &slot = snapshot.slots[i];
        if (slot.count != 0U) {
            cli::outPrintf("slot=%u name=%.*s enabled=%u points=%u ver=%" PRIu32 "\n", unsigned(i),
                           int(kNameBytes), slot.name.data(), unsigned(slot.flags & 1U),
                           unsigned(slot.count), slot.ver);
        }
    }
    return 0;
}

/** @brief 显示指定记录。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int get(void *, int argc, char **argv) noexcept
{
    struct Query {
        std::array<uint8_t, kHeadBytes + 4U * kPointBytes> data{};
        size_t offset{};
        uint32_t version{};
        uint8_t slot{};
        fw::Status status{};
    } query;
    if (argc != 2 || !parseByte(argv[1], kSlots - 1U, query.slot)) {
        return cli::fail("usage: fence get <slot>");
    }
    const auto readBatch = [&query]() noexcept {
        return appContext().fence.access(
            [](FenceModule &module, void *user) noexcept {
                // 回调与 Query 在同步 access 中成对绑定。
                auto &out = *static_cast<Query *>(user);
                std::span<uint8_t> record;
                out.status = module.get(out.slot, record);
                const auto ver = module.store().list()[out.slot].ver;
                if (out.offset == 0U) {
                    out.version = ver;
                } else if (ver != out.version) {
                    out.status = fw::Status::kBusy;
                }
                if (fw::isOk(out.status)) {
                    const size_t begin = out.offset * kPointBytes;
                    const size_t size = std::min(out.data.size(), record.size() - begin);
                    std::memcpy(out.data.data(), record.data() + begin, size);
                }
            },
            &query);
    };
    auto status = readBatch();
    if (!fw::isOk(status) || !fw::isOk(query.status)) {
        return cli::fail("%s", fw::toString(fw::isOk(status) ? query.status : status));
    }
    const auto &r = query.data;
    cli::outPrintf("slot=%u name=%.*s enabled=%u led=%u beep=%u motor=%u warn=%u type=%u\n",
                   unsigned(query.slot), int(kNameBytes), reinterpret_cast<const char *>(r.data()),
                   unsigned(r[16]), unsigned(r[17]), unsigned(r[18]), unsigned(r[19]),
                   unsigned(r[20]), unsigned(r[22]));
    const size_t count = r[21];
    constexpr size_t kBatch = 4U;
    for (size_t i = 0U; i < count; ++i) {
        if (i != 0U && i % kBatch == 0U) {
            query.offset = i;
            status = readBatch();
            if (!fw::isOk(status) || !fw::isOk(query.status)) {
                return cli::fail("%s", fw::toString(fw::isOk(status) ? query.status : status));
            }
        }
        Point point{};
        if (readPoint(std::span{r}.subspan(kHeadBytes), i % kBatch, point)) {
#if RTK_GNSS_ENABLED
            std::array<char, 16> lat{};
            std::array<char, 16> lon{};
            cli::outPrintf("%s,%s\n", formatScaledInt(point.lat, 7U, lat),
                           formatScaledInt(point.lon, 7U, lon));
#else
            cli::outPrintf("%.7f,%.7f\n", double(point.lat) * 1e-7, double(point.lon) * 1e-7);
#endif
        }
    }
    return 0;
}

/** @brief 导入测试用记录，默认启用内区报警。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int add(void *, int argc, char **argv) noexcept
{
    constexpr size_t kConsolePoints = 16U;
    uint8_t slot{};
    uint8_t type{};
    if (argc < 7 || argc > int(kConsolePoints + 4U) || !parseByte(argv[1], kSlots - 1U, slot) ||
        !parseByte(argv[3], kTypes - 1U, type)) {
        return cli::fail("usage: fence add <slot> <name> <type> <lat,lon>... (3-16 points)");
    }
    std::array<uint8_t, kHeadBytes + kConsolePoints * kPointBytes> record{};
    std::memcpy(record.data(), argv[2], std::min(kNameBytes, std::strlen(argv[2])));
    record[16] = record[17] = record[18] = record[19] = record[20] = 1U;
    // 参数范围已约束，3 至 16 点，窄化安全。
    const auto count = static_cast<uint8_t>(argc - 4);
    record[21] = count;
    record[22] = type;
    for (size_t i = 0; i < count; ++i) {
        char *const arg = argv[4U + i];
        char *const comma = std::strchr(arg, ',');
        Point point{};
        if (comma == nullptr) {
            return cli::fail("expected lat,lon");
        }
        *comma = '\0';
        const bool valid = parsePoint(arg, comma + 1, point);
        *comma = ',';
        if (!valid) {
            return cli::fail("invalid point");
        }
        auto bytes = std::span{record}.subspan(kHeadBytes + i * kPointBytes);
        writeCoordinate(bytes.first<8>(), double(point.lat) * 1e-7);
        writeCoordinate(bytes.subspan<8, 8>(), double(point.lon) * 1e-7);
    }
    return change({Op::kPut,
                   Src::kConsole,
                   slot,
                   {},
                   std::span{record}.first(kHeadBytes + count * kPointBytes)});
}

/** @brief 删除指定槽。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int del(void *, int argc, char **argv) noexcept
{
    uint8_t slot{};
    if (argc != 2 || !parseByte(argv[1], kSlots - 1U, slot)) {
        return cli::fail("usage: fence del <slot>");
    }
    return change({Op::kDel, Src::kConsole, slot});
}

/** @brief 修改槽的启用状态。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int enable(void *, int argc, char **argv) noexcept
{
    FenceOp op{Op::kPatch, Src::kConsole};
    if (argc != 3 || !parseByte(argv[1], kSlots - 1U, op.slot) ||
        !parseByte(argv[2], 1U, op.enabled)) {
        return cli::fail("usage: fence enable <slot> 0|1");
    }
    return change(op);
}

/** @brief 显示最近变更记录。 @param argc: 参数数。 @retval 控制台结果。 */
int log(void *, int argc, char **) noexcept
{
    struct Snapshot {
        std::array<LogEntry, 16> entries{};
        size_t count{};
    } snapshot;
    if (argc != 1) {
        return cli::fail("usage: fence log");
    }
    const auto result = appContext().fence.access(
        [](FenceModule &module, void *user) noexcept {
            // 回调与 Snapshot 在同步 access 中成对绑定。
            auto &out = *static_cast<Snapshot *>(user);
            out.count = module.store().log(out.entries);
        },
        &snapshot);
    if (!fw::isOk(result)) {
        return cli::fail("%s", fw::toString(result));
    }
    constexpr std::array kWriter{"boot", "bt", "mqtt", "web", "console"};
    constexpr std::array kOp{"put", "patch", "del", "profile", "reject"};
    constexpr std::array kTime{"uptime_ms", "cell_s", "host_s", "server_s", "gnss_s"};
    for (const auto &entry : std::span{snapshot.entries}.first(snapshot.count)) {
        const unsigned packed = entry.result & 0x0fU;
        const unsigned code = packed >= 10U ? packed + 22U : packed;
        cli::outPrintf("t=%" PRIu32 " ts_src=%s src=%s op=%s slot=%u code=%u ver=%" PRIu32 "\n",
                       entry.t, kTime[entry.result >> 4U], kWriter[static_cast<size_t>(entry.src)],
                       kOp[static_cast<size_t>(entry.op)], unsigned(entry.slot), code, entry.ver);
    }
    return 0;
}

/** @brief 显示定位判定快照。 @param argc: 参数数。 @retval 控制台结果。 */
int status(void *, int argc, char **) noexcept
{
    fence::Status snapshot{};
    if (argc != 1) {
        return cli::fail("usage: fence status");
    }
    const auto result = appContext().fence.access(
        [](FenceModule &module, void *user) noexcept {
            // 回调仅接收本次调用提供的定长快照。
            *static_cast<fence::Status *>(user) = module.status();
        },
        &snapshot);
    if (!fw::isOk(result)) {
        return cli::fail("%s", fw::toString(result));
    }
    const auto effective = appContext().data.alarmState.read();
    cli::outPrintf(
        "alarm_slot=%d state=%u effective=%u nvs_reads=%" PRIu32 " max_read_us=%" PRIu32 "\n",
        snapshot.alarmSlot == kNoSlot ? -1 : int(snapshot.alarmSlot), unsigned(snapshot.alarmState),
        unsigned(effective.state), snapshot.reads, snapshot.maxReadUs);
    constexpr std::array kInside{"unknown", "out", "in", "unsupported"};
    for (size_t i = 0U; i < snapshot.slots.size(); ++i) {
        cli::outPrintf("slot=%u %s\n", unsigned(i),
                       kInside[static_cast<size_t>(snapshot.slots[i])]);
    }
    return 0;
}

/** @brief 离线测试一个坐标，独立于实时报警。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int test(void *, int argc, char **argv) noexcept
{
    struct Query {
        Point point{};
        std::array<Inside, kSlots> slots{};
    } query;
    if (argc != 3 || !parsePoint(argv[1], argv[2], query.point)) {
        return cli::fail("usage: fence test <lat> <lon>");
    }
    const auto result = appContext().fence.access(
        [](FenceModule &module, void *user) noexcept {
            // 回调与 Query 在同步 access 中成对绑定。
            auto &out = *static_cast<Query *>(user);
            for (uint8_t i = 0; i < kSlots; ++i) {
                const auto &slot = module.store().list()[i];
                std::span<uint8_t> record;
                if (slot.count != 0U && fw::isOk(module.get(i, record))) {
                    out.slots[i] =
                        fence::locate(record.subspan(kHeadBytes), slot.count, slot.box, out.point);
                }
            }
        },
        &query);
    if (!fw::isOk(result)) {
        return cli::fail("%s", fw::toString(result));
    }
    constexpr std::array kInside{"unknown", "out", "in", "unsupported"};
    for (size_t i = 0U; i < query.slots.size(); ++i) {
        cli::outPrintf("slot=%u %s\n", unsigned(i), kInside[static_cast<size_t>(query.slots[i])]);
    }
    return 0;
}

/** @brief 读取或设置档案输出掩码。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int profile(void *, int argc, char **argv) noexcept
{
    if (argc == 1 || (argc == 2 && std::strcmp(argv[1], "get") == 0)) {
        Profile snapshot{};
        const auto result = appContext().fence.access(
            [](FenceModule &module, void *user) noexcept {
                // 回调仅接收本次调用提供的档案快照。
                *static_cast<Profile *>(user) = module.store().getProfile();
            },
            &snapshot);
        if (!fw::isOk(result)) {
            return cli::fail("%s", fw::toString(result));
        }
        cli::outPrintf("profile_rev=%" PRIu32 "\n", snapshot.rev);
        for (size_t i = 0; i < snapshot.entries.size(); ++i) {
            const auto &entry = snapshot.entries[i];
            const unsigned mask = entry.outputs();
            cli::outPrintf("type=%u led=%u beep=%u motor=%u mode=%u sound=%u blink_ms=",
                           unsigned(i), mask & 1U, (mask >> 2U) & 1U, unsigned(entry.motor),
                           unsigned(entry.mode), unsigned(entry.sound));
            if (entry.blinkMs == kDefaultBlink) {
                cli::outPrintf("null\n");
            } else {
                cli::outPrintf("%u\n", unsigned(entry.blinkMs));
            }
        }
        return 0;
    }
    FenceOp op{Op::kProfile, Src::kConsole};
    if (argc == 7 && std::strcmp(argv[1], "set") == 0) {
        auto &entry = op.profile.emplace();
        if (!parseByte(argv[2], kTypes - 1U, op.slot) || !parseByte(argv[3], 3U, entry.mode) ||
            !parseByte(argv[4], kLimitsSounds - 1U, entry.sound) ||
            !parseByte(argv[6], 1U, entry.motor)) {
            return cli::fail("invalid profile");
        }
        if (std::strcmp(argv[5], "null") != 0) {
            char *end{};
            const auto blink = std::strtoul(argv[5], &end, 10);
            if (argv[5][0] < '0' || argv[5][0] > '9' || *end != '\0' || blink > 2000U ||
                (blink != 0U && blink < 100U)) {
                return cli::fail("invalid blink_ms");
            }
            entry.blinkMs = static_cast<uint16_t>(blink); // 上界为 2000。
        }
        return change(op);
    }
    uint8_t led{};
    uint8_t beep{};
    uint8_t motor{};
    if (argc != 6 || std::strcmp(argv[1], "set") != 0 ||
        !parseByte(argv[2], kTypes - 1U, op.slot) || !parseByte(argv[3], 1U, led) ||
        !parseByte(argv[4], 1U, beep) || !parseByte(argv[5], 1U, motor)) {
        return cli::fail(
            "usage: fence profile [get|set <type> <led> <beep> <motor>|set <type> <mode> <sound> <blink_ms|null> <motor>]");
    }
    // 三个已校验的布尔值组成三位掩码。
    op.outputs = static_cast<uint8_t>(led | (beep << 2U) | (motor << 1U));
    return change(op);
}

constexpr std::array kVerbs{
    cli::Verb{"list", nullptr, "list populated slots", &list},
    cli::Verb{"get", "<slot>", "show a record", &get},
    cli::Verb{"add", "<slot> <name> <type> <lat,lon>...", "import vertices", &add},
    cli::Verb{"del", "<slot>", "delete a slot", &del},
    cli::Verb{"enable", "<slot> 0|1", "enable a slot", &enable},
    cli::Verb{"log", nullptr, "show recent changes", &log},
    cli::Verb{"status", nullptr, "show fix and alarm", &status},
    cli::Verb{"test", "<lat> <lon>", "evaluate a point", &test},
    cli::Verb{
        "profile",
        "[get|set <type> <led> <beep> <motor>|set <type> <mode> <sound> <blink_ms|null> <motor>]",
        "show or change profiles", &profile},
};

/** @brief 分派围栏控制台命令。 @param ctx: 回调上下文。 @param argc: 参数数。 @param argv: 参数。 @retval 控制台结果。 */
int dispatch(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(kVerbs, ctx, argc, argv, "status");
}
} // namespace

std::span<const cli::Cmd> fenceCmds() noexcept
{
    static constexpr std::array kCommands{
        cli::Cmd{"fence", "local geofences", "<subcommand>", &dispatch, nullptr}};
    return kCommands;
}

std::span<const cli::Verb> fenceVerbs() noexcept
{
    return kVerbs;
}
} // namespace app
