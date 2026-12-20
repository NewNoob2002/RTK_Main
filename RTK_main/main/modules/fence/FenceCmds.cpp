// 围栏控制台命令与帮助。
// REPL 单任务调用；同步等候 kLink 返回小快照或记录，再输出。
#include "modules/fence/FenceModule.hpp"

#include <array>
#include <cinttypes>
#include <cstdlib>
#include <cstring>

#include "app/ConsoleProfile.hpp"
#include "app/ConsolePrivilege.hpp"
#include "AppContext.hpp"
#include "cli/Out.hpp"
#include "modules/fence/FenceFault.hpp"
#include "modules/fence/FenceWire.hpp"
#if RTK_GNSS_ENABLED
#include "modules/gnss/GnssBaseConfig.hpp"
#endif

namespace app {
namespace {
using namespace fence;

using Args = std::span<char *const>;
constexpr int kDecimal = 10;

/** @brief 把 REPL 参数包成定长视图。 @param argc: 参数数。 @param argv: 参数数组。 @retval 参数视图。 */
Args argsOf(int argc, char **argv) noexcept
{
    return {argv, static_cast<size_t>(argc)};
}

/** @brief 解析非负十进制字节。 @param text: 参数。 @param limit: 最大允许值。 @param out: 输出。 @retval 合法时为真。 */
bool parseByte(const char *text, uint8_t limit, uint8_t &out) noexcept
{
    char *end{};
    if (*text < '0' || *text > '9') {
        return false;
    }
    const auto value = std::strtoul(text, &end, kDecimal);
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
    constexpr int64_t kMaxLatE9 = 90'000'000'000LL;
    constexpr int64_t kMaxLonE9 = 180'000'000'000LL;
    if (!parseScaledDecimal(lat, kE9Digits, latE9) || !parseScaledDecimal(lon, kE9Digits, lonE9) ||
        latE9 < -kMaxLatE9 || latE9 > kMaxLatE9 || lonE9 < -kMaxLonE9 || lonE9 > kMaxLonE9) {
        return false;
    }
    return quantize(double(latE9) * kE9ToDeg, double(lonE9) * kE9ToDeg, out);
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

/** @brief 输出一个顶点。 @param point: 定点坐标。 */
void printPoint(const Point &point) noexcept
{
#if RTK_GNSS_ENABLED
    std::array<char, 16> lat{};
    std::array<char, 16> lon{};
    cli::outPrintf("%s,%s\n", formatScaledInt(point.lat, kE7Digits, lat),
                   formatScaledInt(point.lon, kE7Digits, lon));
#else
    cli::outPrintf("%.7f,%.7f\n", double(point.lat) * kE7ToDeg, double(point.lon) * kE7ToDeg);
#endif
}

/** @brief 输出记录头。 @param slot: 槽号。 @param r: 记录头字节。 */
void printHead(uint8_t slot, std::span<const uint8_t> r) noexcept
{
    std::array<char, kNameBytes> name{};
    std::memcpy(name.data(), r.data(), kNameBytes);
    cli::outPrintf("slot=%u name=%.*s enabled=%u led=%u beep=%u motor=%u warn=%u type=%u\n",
                   unsigned(slot), int(kNameBytes), name.data(), unsigned(r[rec::kEnabled]),
                   unsigned(r[rec::kLed]), unsigned(r[rec::kBeep]), unsigned(r[rec::kMotor]),
                   unsigned(r[rec::kWarn]), unsigned(r[rec::kType]));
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
    const Args args = argsOf(argc, argv);
    if (args.size() != 2U || !parseByte(args[1], kSlots - 1U, query.slot)) {
        return cli::fail("usage: fence get <slot>");
    }
    // 返回 kOk 表示批次已读到 query.data，否则为失败原因。
    const auto readBatch = [&query]() noexcept {
        const auto status = appContext().fence.access(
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
                    std::memcpy(out.data.data(), record.subspan(begin).data(), size);
                }
            },
            &query);
        return fw::isOk(status) ? query.status : status;
    };
    auto status = readBatch();
    if (!fw::isOk(status)) {
        return cli::fail("%s", fw::toString(status));
    }
    const auto &r = query.data;
    printHead(query.slot, r);
    const size_t count = r[rec::kCount];
    constexpr size_t kBatch = 4U;
    for (size_t i = 0U; i < count; ++i) {
        if (i != 0U && i % kBatch == 0U) {
            query.offset = i;
            status = readBatch();
            if (!fw::isOk(status)) {
                return cli::fail("%s", fw::toString(status));
            }
        }
        Point point{};
        if (readPoint(std::span{r}.subspan(kHeadBytes), i % kBatch, point)) {
            printPoint(point);
        }
    }
    return 0;
}

/** @brief 导入测试用记录，默认启用内区报警。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int add(void *, int argc, char **argv) noexcept
{
    constexpr size_t kConsolePoints = 16U;
    // add <slot> <name> <type> 之后才是顶点。
    constexpr size_t kFixedArgs = 4U;
    constexpr size_t kTypeArg = kFixedArgs - 1U;
    uint8_t slot{};
    uint8_t type{};
    const Args args = argsOf(argc, argv);
    if (args.size() < kFixedArgs + kMinPoints || args.size() > kConsolePoints + kFixedArgs ||
        !parseByte(args[1], kSlots - 1U, slot) || !parseByte(args[kTypeArg], kTypes - 1U, type)) {
        return cli::fail("usage: fence add <slot> <name> <type> <lat,lon>... (3-16 points)");
    }
    std::array<uint8_t, kHeadBytes + kConsolePoints * kPointBytes> record{};
    std::memcpy(record.data(), args[2], std::min(kNameBytes, std::strlen(args[2])));
    record[rec::kEnabled] = record[rec::kLed] = record[rec::kBeep] = record[rec::kMotor] =
        record[rec::kWarn] = 1U;
    // 参数范围已约束，3 至 16 点，窄化安全。
    const auto count = static_cast<uint8_t>(args.size() - kFixedArgs);
    record[rec::kCount] = count;
    record[rec::kType] = type;
    for (size_t i = 0; i < count; ++i) {
        char *const arg = args[kFixedArgs + i];
        char *const comma = std::strchr(arg, ',');
        Point point{};
        if (comma == nullptr) {
            return cli::fail("expected lat,lon");
        }
        *comma = '\0';
        const bool valid = parsePoint(arg, std::next(comma), point);
        *comma = ',';
        if (!valid) {
            return cli::fail("invalid point");
        }
        const auto bytes = std::span{record}.subspan(kHeadBytes + i * kPointBytes);
        writeCoordinate(bytes.first<kCoordBytes>(), double(point.lat) * kE7ToDeg);
        writeCoordinate(bytes.subspan<kCoordBytes, kCoordBytes>(), double(point.lon) * kE7ToDeg);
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
    const Args args = argsOf(argc, argv);
    if (args.size() != 2U || !parseByte(args[1], kSlots - 1U, slot)) {
        return cli::fail("usage: fence del <slot>");
    }
    return change({Op::kDel, Src::kConsole, slot});
}

/** @brief 修改槽的启用状态。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int enable(void *, int argc, char **argv) noexcept
{
    constexpr size_t kArgs = 3U;
    FenceOp op{Op::kPatch, Src::kConsole};
    const Args args = argsOf(argc, argv);
    if (args.size() != kArgs || !parseByte(args[1], kSlots - 1U, op.slot) ||
        !parseByte(args[2], 1U, op.enabled)) {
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
        const unsigned code = logCode(entry.result);
        cli::outPrintf("t=%" PRIu32 " ts_src=%s src=%s op=%s slot=%u code=%u ver=%" PRIu32 "\n",
                       entry.t, kTime[entry.result >> kNibbleBits],
                       kWriter[static_cast<size_t>(entry.src)], kOp[static_cast<size_t>(entry.op)],
                       unsigned(entry.slot), code, entry.ver);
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
    cli::outPrintf("alarm_lat_ms=%" PRIu32 "/%" PRIu32 " crossing_lat_ms=%" PRIu32 "/%" PRIu32
                   " triggers=%" PRIu32 "\n",
                   snapshot.lastAlarmLatencyMs, snapshot.maxAlarmLatencyMs,
                   snapshot.lastCrossingLatencyMs, snapshot.maxCrossingLatencyMs,
                   snapshot.alarmTriggers);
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
    constexpr size_t kArgs = 3U;
    const Args args = argsOf(argc, argv);
    if (args.size() != kArgs || !parsePoint(args[1], args[2], query.point)) {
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

/** @brief 打印全部报警档案。 @retval 控制台结果。 */
int printProfile() noexcept
{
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
        cli::outPrintf("type=%u led=%u beep=%u motor=%u mode=%u sound=%u blink_ms=", unsigned(i),
                       mask & 1U, (mask >> 2U) & 1U, unsigned(entry.motor), unsigned(entry.mode),
                       unsigned(entry.sound));
        if (entry.blinkMs == kDefaultBlink) {
            cli::outPrintf("null\n");
        } else {
            cli::outPrintf("%u\n", unsigned(entry.blinkMs));
        }
    }
    return 0;
}

/** @brief 解析 blink_ms 文本。 @param text: 数字或 null。 @param[out] out: 周期。 @retval 合法时为真。 */
bool parseBlink(const char *text, uint16_t &out) noexcept
{
    if (std::strcmp(text, "null") == 0) {
        return true;
    }
    char *end{};
    const auto blink = std::strtoul(text, &end, kDecimal);
    if (*text < '0' || *text > '9' || *end != '\0' || blink > kBlinkMaxMs ||
        (blink != 0U && blink < kBlinkMinMs)) {
        return false;
    }
    out = static_cast<uint16_t>(blink); // 上界为 kBlinkMaxMs。
    return true;
}

/** @brief 读取或设置档案输出掩码。 @param argc: 参数数。 @param argv: 参数数组。 @retval 控制台结果。 */
int profile(void *, int argc, char **argv) noexcept
{
    // profile set <type> <mode> <sound> <blink_ms|null> <motor>
    constexpr size_t kFullArgs = 7U;
    // profile set <type> <led> <beep> <motor>
    constexpr size_t kMaskArgs = 6U;
    // 参数下标：args[0] 为 profile，其后依次为 verb、type 与三至四个取值。
    constexpr size_t kVerb = 1U;
    constexpr size_t kType = 2U;
    constexpr size_t kA3 = 3U;
    constexpr size_t kA4 = 4U;
    constexpr size_t kA5 = 5U;
    constexpr size_t kA6 = 6U;
    const Args args = argsOf(argc, argv);
    if (args.size() == 1U || (args.size() == 2U && std::strcmp(args[kVerb], "get") == 0)) {
        return printProfile();
    }
    FenceOp op{Op::kProfile, Src::kConsole};
    if (args.size() == kFullArgs && std::strcmp(args[kVerb], "set") == 0) {
        auto &entry = op.profile.emplace();
        if (!parseByte(args[kType], kTypes - 1U, op.slot) ||
            !parseByte(args[kA3], kMaxMode, entry.mode) ||
            !parseByte(args[kA4], kLimitsSounds - 1U, entry.sound) ||
            !parseByte(args[kA6], 1U, entry.motor)) {
            return cli::fail("invalid profile");
        }
        if (!parseBlink(args[kA5], entry.blinkMs)) {
            return cli::fail("invalid blink_ms");
        }
        return change(op);
    }
    uint8_t led{};
    uint8_t beep{};
    uint8_t motor{};
    if (args.size() != kMaskArgs || std::strcmp(args[kVerb], "set") != 0 ||
        !parseByte(args[kType], kTypes - 1U, op.slot) || !parseByte(args[kA3], 1U, led) ||
        !parseByte(args[kA4], 1U, beep) || !parseByte(args[kA5], 1U, motor)) {
        return cli::fail(
            "usage: fence profile [get|set <type> <led> <beep> <motor>|set <type> <mode> <sound> <blink_ms|null> <motor>]");
    }
    // 三个已校验的布尔值组成三位掩码。
    op.outputs = static_cast<uint8_t>(led | (beep << 2U) | (motor << 1U));
    return change(op);
}

/**
 * @brief DEV 断电注入：设定 kLink 在下一次匹配的围栏 NVS 写入前/后停住，或查询、解除。
 * @param argc: 参数数。 @param argv: `fault`、`fault off` 或 `fault <before|after> <pending|slot|meta>`。
 * @retval 控制台结果。 @note 只改单字节原子量，不等候 kLink；命中后设备停住，须物理断电（REQ-004 HIL）。
 */
int faultCmd(void *, int argc, char **argv) noexcept
{
    const auto args = argsOf(argc, argv);
    constexpr size_t kSetArgs = 3U;
    if (args.size() == 2U && std::strcmp(args[1], "off") == 0) {
        fault::s_armed.store(fault::kOff, std::memory_order_relaxed);
    } else if (args.size() == kSetArgs) {
        uint8_t armed = fault::kOff;
        if (!fault::parse(args[1], args[2], armed)) {
            return cli::fail("usage: fence fault [off|<before|after> <pending|slot|meta>]");
        }
        fault::s_armed.store(armed, std::memory_order_relaxed);
    } else if (args.size() != 1U) {
        return cli::fail("usage: fence fault [off|<before|after> <pending|slot|meta>]");
    }
    const char *when = nullptr;
    const char *key = nullptr;
    if (fault::describe(fault::s_armed.load(std::memory_order_relaxed), when, key)) {
        cli::outPrintf("fault armed=%s:%s\n", when, key);
    } else {
        cli::outPrintf("fault armed=off\n");
    }
    return 0;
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
    // DEV 专用，必须放最后：其他档位截掉末项。
    cli::Verb{"fault", "[off|<before|after> <pending|slot|meta>]", "DEV power-loss halt point",
              &faultCmd},
};

/** @brief 按控制台档位裁剪的子命令表。 @retval 子命令视图。 */
std::span<const cli::Verb> verbs() noexcept
{
#if defined(CONFIG_RTK_WS_CONSOLE)
    return kVerbs;
#else
    if (consoleHasAdminPrivilege()) {
        return kVerbs;
    } else {
        return std::span<const cli::Verb>{kVerbs}.first<kVerbs.size() - 1U>();
    }
#endif
}

/** @brief 分派围栏控制台命令。 @param ctx: 回调上下文。 @param argc: 参数数。 @param argv: 参数。 @retval 控制台结果。 */
int dispatch(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(verbs(), ctx, argc, argv, "status");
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
