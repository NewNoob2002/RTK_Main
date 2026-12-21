// 蓝牙状态、配对窗口与报警器白名单控制台。
// 仅 console REPL 任务，非 ISR。变更经 kLink 或 SPP worker 执行。

#include "modules/bt_link/BtLinkModule.hpp"
#include "def/SpeakerStatus.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>

#include "AppContext.hpp"
#include "app/ConsoleProfile.hpp"
#include "app/ConsolePrivilege.hpp"
#include "modules/system/SystemModule.hpp"
#include "SppServerPairing.h"
#include "modules/bt_link/BtPairing.hpp"
#include "rtos/EspStatus.hpp"
#include "cli/Out.hpp"
#include "support/ConsoleSupport.hpp"

namespace app {

namespace {

/**
 * @brief 显示蓝牙会话与链路状态
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int btStatus(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: bt");
    }
    const auto &data = appContext().data;
    const auto sessions = data.sessions.read();
    const auto link = data.linkStatus.read();
    const auto sys = data.systemStatus.read();

    cli::printSection("bt");
    cli::printKv("stack", "%s", sys.btReady ? "ready" : "down");
    cli::printKv("link", "%s", sys.linkRunning ? "running" : "stopped");
    cli::printKv("name", "%s", sys.deviceName.data());
    // 会话数上限为 kMaxSessions，转换为 unsigned 无损。
    cli::printKv("sessions", "%u / %u", static_cast<unsigned>(sessions.count),
                 static_cast<unsigned>(kMaxSessions));
    std::array<char, kMacStrBuf> macBuf{};
    for (size_t idx = 0U; idx < sessions.count; ++idx) {
        const SessionSnapshot &session = sessions.entries[idx];
        formatMac(session.addr, macBuf);
        cli::printKv("session", "%-6s %s (handle 0x%08" PRIx32 ")", roleName(session.role),
                     macBuf.data(), session.handle);
    }
    if (link.pairing) {
        cli::printKv("pairing", "open");
    }
    return 0;
}

/** @brief 喇叭链路状态名。 @param link: 状态。 @retval 静态字符串。 */
const char *speakerLinkName(SpeakerLink link) noexcept
{
    switch (link) {
    case SpeakerLink::kOffline:
        return "offline";
    case SpeakerLink::kOnlineV1:
        return "online-v1";
    case SpeakerLink::kOnlineV2:
        return "online-v2";
    case SpeakerLink::kNone:
    default:
        return "none";
    }
}

/** @brief 生效参数来源名。 @param src: 来源。 @retval 静态字符串。 */
const char *speakerParamsSrcName(SpeakerParamsSrc src) noexcept
{
    switch (src) {
    case SpeakerParamsSrc::kSpeaker:
        return "speaker";
    case SpeakerParamsSrc::kP2Pending:
        return "p2-pending";
    case SpeakerParamsSrc::kP2Acked:
        return "p2-acked";
    case SpeakerParamsSrc::kUnknown:
    default:
        return "unknown";
    }
}

/** @brief 打印外置报警器快照（只读）。 @param snap: 快照。 @note 控制台任务。 */
void printSpeakerStatus(const SpeakerSnapshot &snap) noexcept
{
    std::array<char, kMacStrBuf> mac{};
    formatMac(snap.mac, mac);
    cli::printSection("speaker");
    cli::printKv("link", "%s  mac=%s", speakerLinkName(snap.link), mac.data());
    // fw/serial/pn/hw 定长不保证 NUL 结尾，用精度限定长度。
    const char *prov = snap.identValid ? (snap.provisioned ? "yes" : "no") : "unknown";
    cli::printKv("ident", "proto=%u caps=0x%04X tones=%u fw=%.*s sn=%.*s pn=%.*s hw=%.*s prov=%s",
                 static_cast<unsigned>(snap.proto), static_cast<unsigned>(snap.caps),
                 static_cast<unsigned>(snap.tones), static_cast<int>(snap.fw.size()),
                 snap.fw.data(), static_cast<int>(snap.serial.size()), snap.serial.data(),
                 static_cast<int>(snap.pn.size()), snap.pn.data(), static_cast<int>(snap.hw.size()),
                 snap.hw.data(), prov);
    cli::printKv("power", "battery=%u state=%u flags=0x%02X age_s=%u",
                 static_cast<unsigned>(snap.battery), static_cast<unsigned>(snap.localState),
                 static_cast<unsigned>(snap.powerFlags),
                 static_cast<unsigned>(speaker_status::heartbeatAgeS(snap, rtos::nowMs())));
    cli::printKv("output", "level=%u sound=%u params=%s", static_cast<unsigned>(snap.level),
                 static_cast<unsigned>(snap.sound), speakerParamsSrcName(snap.paramsSrc));
}

/**
 * @brief 显示报警状态与最近心跳
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdAlarm(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (!requireBluetooth()) {
        return cli::kCmdFail;
    }
    if (argc != 1) {
        return cli::fail("usage: alarm");
    }
    const auto &data = appContext().data;
    const auto alarm = data.alarmState.read();
    const auto heartbeat = data.heartbeat.read();

    cli::printSection("alarm");
    // 报警状态/级别均为 uint8_t，转换为 unsigned 无损。
    cli::printKv("state", "%u", static_cast<unsigned>(alarm.state));
    cli::printKv("level", "%u", static_cast<unsigned>(alarm.level));
    cli::printKv("override", "%s", alarm.override ? "yes" : "no");
    if (heartbeat.present) {
        cli::printKv("heartbeat", "seq %u, battery %u%%, state %u",
                     static_cast<unsigned>(heartbeat.value.seq),
                     static_cast<unsigned>(heartbeat.value.batteryPct),
                     static_cast<unsigned>(heartbeat.value.localState));
    } else {
        cli::printKv("heartbeat", "none");
    }
    printSpeakerStatus(data.speakerStatus.read());
    return 0;
}

/**
 * @brief 向链路执行器投递配对窗口变更。
 * @param seconds: 开窗秒数，0 关闭。
 * @param confirm: 是否逐个确认。
 * @retval 0 成功；其他已输出 ERR。
 */
int setPairing(uint32_t seconds, bool confirm = false) noexcept
{
    const auto cmd = makePairingCommand(seconds, confirm);
    if (!submit(cmd, "pair")) {
        return cli::kCmdFail;
    }
    if (seconds == 0U) {
        cli::outPrintf("pairing window closed\n");
    } else {
        cli::outPrintf("pairing window open for %u s%s\n", static_cast<unsigned>(seconds),
                       confirm ? " (confirm)" : "");
    }
    return 0;
}

/**
 * @brief 读取策略，开发档还可修改两个开关。
 * @param args: policy 后的参数。
 * @retval 0 成功，其他已输出错误。
 * @note 控制台任务，写 NVS 可阻塞，非 ISR。
 */
int pairPolicy(std::span<char *const> args) noexcept
{
    if (consoleHasAdminPrivilege()) {
        constexpr size_t kSetArgs = 3U;
        if (args.size() == kSetArgs && std::string_view{args.front()} == "set") {
            const std::string_view confirm{args[1]};
            const std::string_view bypass{args[2]};
            if ((confirm != "0" && confirm != "1") || (bypass != "0" && bypass != "1")) {
                return cli::fail("usage: bt pair policy set <0|1> <0|1>");
            }
            if (!appContext().storage.savePairPolicy({confirm == "1", bypass == "1"})) {
                return cli::fail("cannot save pairing policy");
            }
            args = {};
        }
    }
    if (!args.empty() && (args.size() != 1U || std::string_view{args.front()} != "status")) {
        return cli::fail("usage: bt pair policy [status]");
    }
    const auto policy = appContext().data.pairPolicy.read();
    cli::outPrintf("phone_0x44_confirm=%d factory_bypass=%d factory_unlocked=%d\n",
                   policy.phone0x44Confirm, policy.factoryBypass, factoryUnlocked());
    return 0;
}

/** @brief 显示当前配对窗口和确认模式。 @retval 0 成功。 @note 控制台任务，非 ISR。 */
int showPairWindow() noexcept
{
    const auto window = appContext().bt_link.pairStatus(rtos::nowMs());
    if (window.remainingMs == 0U) {
        cli::outPrintf("pairing window closed\n");
    } else {
        const auto seconds = (window.remainingMs + kPairMsPerSecond - 1U) / kPairMsPerSecond;
        cli::outPrintf("pairing window open, %u s remaining%s\n", static_cast<unsigned>(seconds),
                       window.confirm ? " (confirm)" : "");
    }
    return 0;
}

/**
 * @brief 显示窗口状态，或解析开窗、关闭和回答配对请求。
 * @param argc: 参数数。
 * @param argv: 参数数组。
 * @retval 0 成功；其他已输出 ERR。
 */
int cmdPair(void *, int argc, char **argv) noexcept
{
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    const auto tail = args.subspan(1U);
    if (!tail.empty() && std::string_view{tail.front()} == "policy") {
        return pairPolicy(tail.subspan(1U));
    }
    if (!consoleHasAdminPrivilege() || kConsoleProfile == ConsoleProfile::kProduction) {
        return cli::fail("usage: bt pair policy [status%s]",
                         consoleHasAdminPrivilege() ? "|set <0|1> <0|1>" : "");
    }
    if (!requireBluetooth()) {
        return cli::kCmdFail;
    }
    if (tail.empty()) {
        return showPairWindow();
    }
    const std::string_view verb{tail.front()};
    if (verb == "open") {
        auto options = tail.subspan(1U);
        const bool confirm = !options.empty() && std::string_view{options.back()} == "confirm";
        if (confirm) {
            options = options.first(options.size() - 1U);
        }
        uint32_t seconds = core::kPairWindowMs / kPairMsPerSecond;
        if (options.size() > 1U || (!options.empty() && !cli::parseU32(options.front(), seconds)) ||
            seconds < kPairMinSeconds || seconds > kPairMaxSeconds) {
            return cli::fail("usage: bt pair open [10..600] [confirm]");
        }
        return setPairing(seconds, confirm);
    }
    if (tail.size() == 1U && verb == "close") {
        return setPairing(0U);
    }
    if (tail.size() == 1U && (verb == "accept" || verb == "reject")) {
        return spp_server_pair_decide(verb == "accept") ? 0 : cli::fail("no pending pair request");
    }
    return cli::fail(
        "usage: bt pair [open [s] [confirm]|close|accept|reject|policy [status|set <0|1> <0|1>]]");
}

/** @brief 添加报警器信任地址。 @param argc: 参数数。 @param argv: 参数。 @retval 0 成功。 */
int cmdTrust(void *, int argc, char **argv) noexcept
{
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    return args.size() == 2U ? editTrustedAlarm(true, args.back())
                             : cli::fail("usage: bt trust <MAC>");
}

/** @brief 删除报警器信任地址。 @param argc: 参数数。 @param argv: 参数。 @retval 0 成功。 */
int cmdUntrust(void *, int argc, char **argv) noexcept
{
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    return args.size() == 2U ? editTrustedAlarm(false, args.back())
                             : cli::fail("usage: bt untrust <MAC>");
}

constexpr int kSpeakerArgs = 5;
constexpr size_t kSpeakerField = 3U;
/** @brief 修改单项提示参数。 @param args: 完整参数。 @retval 0 成功。 @note DEV 控制台，可阻塞。 */
int setSpeaker(std::span<char *const> args) noexcept
{
    const std::string_view key{args[kSpeakerField]};
    uint32_t value{};
    if (!cli::parseU32(args[4], value) || value > UINT16_MAX) {
        return cli::fail("invalid value");
    }
    if (key != "mute_s" && value > UINT8_MAX) {
        return cli::fail("invalid byte");
    }
    if (key == "lost_tone" && value >= 4U && value != UINT8_MAX) {
        return cli::fail("unknown field or invalid tone");
    }
    if (key == "level1" || key == "level2" || key == "level3") {
        if (value >= 4U) {
            return cli::fail("unknown field or invalid tone");
        }
        fw::Command cmd{.target = id(ModuleKind::kStorage),
                        .verb = verb(StorageVerb::kSetSpeakerTone),
                        .argLen = 2U};
        cmd.args[0] = static_cast<uint8_t>(key.back() - '1'); // 已匹配 level1..3，范围 0..2。
        cmd.args[1] = static_cast<uint8_t>(value);            // 已限制为 0..3。
        fw::CommandResult result{};
        return submitRaw(cmd, result) && fw::isOk(result.status)
                   ? 0
                   : cli::fail("invalid value or save failed");
    }
    constexpr uint32_t kTimeoutMs = 3000U;
    for (const auto &spec : settings::keyTable()) {
        if (settings::cfgMeta(spec.id).group != settings::CfgGroup::kSpk ||
            spec.name.size() != key.size() + 4U || !spec.name.ends_with(key)) {
            continue;
        }
        constexpr size_t kU16TextBytes = 6U;
        std::array<char, kU16TextBytes> text{};
        const int len = std::snprintf(text.data(), text.size(), "%u", static_cast<unsigned>(value));
        fw::CommandResult result{};
        settings::Error error{};
        return len > 0 && static_cast<size_t>(len) < text.size() &&
                       submitSetting(spec.name, text.data(), false, kTimeoutMs, result, error)
                   ? 0
                   : cli::fail("invalid value or save failed");
    }
    return cli::fail("unknown field or invalid tone");
}
/** @brief 查询提示参数或下发试响。 @param argc: 参数数。 @param argv: 参数。 @retval 0 成功。 @note 控制台任务，写 NVS 可阻塞。 */
int cmdSpeaker(void *, int argc, char **argv) noexcept
{
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    const auto &data = appContext().data;
    const auto snap = data.speakerStatus.read();
    // 显示生效值：P2 未显式设置时为喇叭回读值（alarm_protocol.md §4.5）。
    const auto cfg =
        speaker_status::effectiveParams(data.speakerParamsExplicit.load(std::memory_order_acquire),
                                        data.speakerParams.read(), snap);
    const bool tone = args.size() >= 2U && std::string_view{args[1]} == "tone";
    if (tone && (argc == 2 || (argc == kSpeakerField && std::string_view{args[2]} == "show"))) {
        cli::outPrintf(
            "volume=%u level1=%u level2=%u level3=%u mute_s=%u lost_tone=%u delay_s=%u lost_volume=%u led=%u vibrate=%u source=%s\n",
            cfg.volume, cfg.tones[0], cfg.tones[1], cfg.tones[2], cfg.mute_s, cfg.lost_tone,
            cfg.delay_s, cfg.lost_volume, cfg.led, cfg.vibrate,
            speakerParamsSrcName(snap.paramsSrc));
        return 0;
    }
    if (consoleHasAdminPrivilege()) {
        if (kConsoleProfile == ConsoleProfile::kDev && argc == kSpeakerArgs &&
            std::string_view{args[1]} == "test") {
            uint32_t index{}, volume{}, seconds{};
            if (!cli::parseU32(args[2], index) || index >= 4U ||
                !cli::parseU32(args[kSpeakerField], volume) || volume > UINT8_MAX ||
                !cli::parseU32(args[4], seconds) || seconds > SPK_MAX_SECONDS) {
                return cli::fail("invalid test");
            }
            const spk_test_t test{
                static_cast<uint8_t>(index),     // 音型范围 0..3。
                static_cast<uint8_t>(volume),    // 已校验音型小于 4、音量不超过 255。
                static_cast<uint16_t>(seconds)}; // 已校验秒数不超过 60。
            fw::Command cmd{};
            cmd.target = id(ModuleKind::kBtLink);
            cmd.verb = verb(LinkVerb::kSpeakerTest);
            if (spk_encode_test(&test, cmd.args.data(), cmd.args.size()) == 0U) {
                return cli::fail("invalid volume");
            }
            cmd.argLen = SPK_TEST_LEN;
            fw::CommandResult result{};
            return submitRaw(cmd, result) && report("speaker", result) ? 0 : cli::kCmdFail;
        }
        if (tone && argc == kSpeakerArgs && std::string_view{args[2]} == "set") {
            return setSpeaker(args);
        }
        return cli::fail(
            kConsoleProfile == ConsoleProfile::kDev
                ? "usage: bt alarm test <tone> <vol|255> <s> | tone [show|set <field> <value>]"
                : "usage: bt alarm tone [show|set <field> <value>]");
    }
    return cli::fail("usage: bt alarm tone [show]");
}
constexpr std::array<cli::Verb, 5U> kBtVerbs{{
    {"alarm", "test|tone", "speaker settings", cmdSpeaker},
    {"status", nullptr, "show BT stack and sessions", btStatus},
    {"pair", "[open [s] [confirm]|close|accept|reject|policy [status|set <0|1> <0|1>]]",
     "manage pairing authorization", cmdPair},
    {"trust", "<MAC>", "add alarm to whitelist", cmdTrust},
    {"untrust", "<MAC>", "remove alarm from whitelist", cmdUntrust},
}};

constexpr std::array kPolicyVerbs{
    cli::Verb{"alarm", "tone [show]", "show speaker settings", cmdSpeaker},
    cli::Verb{"pair", "policy [status]", "show pairing policy", cmdPair}};
constexpr std::array kProductionBtVerbs{
    cli::Verb{"alarm", "tone [show|set <field> <value>]", "speaker settings", cmdSpeaker},
    cli::Verb{"pair", "policy [status|set <0|1> <0|1>]", "manage pairing policy", cmdPair},
};

/** @brief 分派蓝牙动词。 @param ctx: 控制台上下文。 @param argc: 参数数。 @param argv: 参数。 @retval 0 成功。 */
int cmdBt(void *ctx, int argc, char **argv) noexcept
{
    if (!consoleHasAdminPrivilege()) {
        return cli::dispatch(kPolicyVerbs, ctx, argc, argv, nullptr);
    }
    if constexpr (kConsoleProfile == ConsoleProfile::kProduction) {
        return cli::dispatch(kProductionBtVerbs, ctx, argc, argv, "alarm");
    }
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    if ((args.size() < 2U ||
         (std::string_view{args[1]} != "pair" && std::string_view{args[1]} != "alarm")) &&
        !requireBluetooth()) {
        return cli::kCmdFail;
    }
    return cli::dispatch(kBtVerbs, ctx, argc, argv, "status");
}

constexpr std::array<cli::Cmd, 2U> kLinkCmds{{
    {"bt", "bt [status|pair|trust|untrust]: Bluetooth and pairing", "[verb]", cmdBt, nullptr,
     false},
    {"alarm", "alarm: alarm state and latest heartbeat", nullptr, cmdAlarm, nullptr, false},
}};

} // namespace

int openDefaultPairing() noexcept
{
    return setPairing(core::kPairWindowMs / kPairMsPerSecond);
}

int editTrustedAlarm(bool add, const char *macText) noexcept
{
    std::array<uint8_t, cli::kMacLen> mac{};
    if (!cli::parseMac(macText, mac)) {
        return cli::fail("bad MAC");
    }
    static_assert(cli::kMacLen == core::kAddrLen);
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kBtLink);
    cmd.verb = verb(add ? LinkVerb::kWhitelistAdd : LinkVerb::kWhitelistDel);
    std::ranges::copy(mac, cmd.args.begin());
    cmd.argLen = core::kAddrLen;
    fw::CommandResult result{};
    if (!submitRaw(cmd, result)) {
        return cli::kCmdFail;
    }
    switch (result.status) {
    case fw::Result::kInvalidState:
        return cli::fail("already in whitelist");
    case fw::Result::kNotFound:
        return cli::fail("not in whitelist");
    case fw::Result::kNoSpace:
        return cli::fail("whitelist full (%u)", static_cast<unsigned>(kMaxAlarms));
    default:
        return report("whitelist", result) ? 0 : cli::kCmdFail;
    }
}

std::span<const cli::Verb> btVerbs() noexcept
{
    if constexpr (kConsoleProfile == ConsoleProfile::kProduction) {
        return kProductionBtVerbs;
    }
#if defined(CONFIG_RTK_WS_CONSOLE)
    return kBtVerbs;
#else
    if (!consoleHasAdminPrivilege()) {
        return kPolicyVerbs;
    }
    return kBtVerbs;
#endif
}

std::span<const cli::Cmd> linkCmds() noexcept
{
    return kLinkCmds;
}

} // namespace app
