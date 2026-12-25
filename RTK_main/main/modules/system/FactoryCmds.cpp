// 隐藏工厂命令：SN、白名单、配对窗口与报警覆盖（ADR-0009 §2.10）。
// 仅 console REPL 任务，非 ISR；状态变更经执行器投递，可阻塞。
// 除 status/unlock/lock 外须解锁；标志仅在内存中，重启或 lock 恢复锁定；本文件不分配堆。

#include "modules/system/SystemModule.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "sdkconfig.h"

#include "AppContext.hpp"
#include "app/ConsoleProfile.hpp"
#include "app/ConsolePrivilege.hpp"
#include "cli/Out.hpp"
#include "modules/bt_link/BtPairing.hpp"
#include "modules/system/FactoryReset.hpp"
#include "modules/storage/StorageModule.hpp"
#include "modules/storage/StorePins.hpp"
#include "support/ConsoleSupport.hpp"
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE)
#include "modules/web/WebModule.hpp"
#endif

namespace app {

namespace {

constexpr uint8_t kAlarmStateMax = 2U;
constexpr uint8_t kAlarmLevelMax = 3U;
constexpr size_t kTwoArgs = 2U;
constexpr size_t kThreeArgs = 3U;

constinit std::atomic<bool> s_unlocked{false}; // console 写，SPP worker 同步读取。

/**
 * @brief 受保护动词的统一入口检查；锁定时给出原因并返回 false。
 * @retval true 工厂入口已解锁
 * @retval false 尚未解锁，已打印错误
 * @note 仅 console REPL 任务，非 ISR；输出可阻塞。
 */
bool requireUnlocked() noexcept
{
    if (!s_unlocked.load(std::memory_order_relaxed) && !consoleIsMaintSession()) {
        static_cast<void>(cli::fail("locked (factory unlock <key>)"));
        return false;
    }
    return true;
}

/**
 * @brief 显示工厂入口的解锁状态与当前身份
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdStatus(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: factory status");
    }
    cli::printSection("factory");
    cli::printKv("access", "%s",
                 (s_unlocked.load(std::memory_order_relaxed) || consoleIsMaintSession())
                     ? "unlocked"
                     : "locked");
    return 0;
}

/**
 * @brief 校验口令并解锁工厂入口
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdUnlock(void * /*ctx*/, int argc, char **argv) noexcept
{
    if ((argc != static_cast<int>(kTwoArgs)) || (argv == nullptr)) {
        return cli::fail("usage: factory unlock <key>");
    }
    const std::span<char *const> args(argv, kTwoArgs);
    if (std::strcmp(args[1], CONFIG_RTK_FACTORY_KEY) != 0) {
        s_unlocked = false;
        return cli::fail("bad key");
    }
    s_unlocked = true;
    cli::outPrintf("factory commands unlocked until reboot or 'factory lock'\n");
    return 0;
}

/**
 * @brief 锁定工厂入口
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdLock(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: factory lock");
    }
    s_unlocked = false;
    return 0;
}

/**
 * @brief 提交一个工厂设置键并输出失败原因
 * @param key: 设置键名
 * @param value: 文本值
 * @retval true 已保存
 * @retval false 提交或写入失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待执行器与 NVS，非 ISR。
 */
bool submitFactory(const char *key, std::string_view value) noexcept
{
    fw::CommandResult result{};
    settings::Error err = settings::Error::kOk;
    if (submitSetting(key, value, factoryUnlocked(), kCommandTimeoutMs, result, err)) {
        return true;
    }
    if (err == settings::Error::kTimeout) {
        static_cast<void>(cli::fail("no response"));
    } else if (err == settings::Error::kUnsupported) {
        static_cast<void>(cli::fail("settings unavailable"));
    } else if (err == settings::Error::kLocked) {
        static_cast<void>(cli::fail("locked (factory unlock <key>)"));
    } else if (result.status != fw::Result::kOk) {
        static_cast<void>(report(key, result));
    } else {
        static_cast<void>(cli::fail("invalid argument"));
    }
    return false;
}

/**
 * @brief 查询或保存设备序列号
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdSn(void * /*ctx*/, int argc, char **argv) noexcept
{
    if (!requireUnlocked()) {
        return cli::kCmdFail;
    }
    if ((argc != static_cast<int>(kTwoArgs)) || (argv == nullptr)) {
        return cli::fail("usage: factory sn <value>");
    }
    const std::span<char *const> args(argv, kTwoArgs);
    const std::string_view sn{args[1]};
    constexpr uint8_t kMinVisibleAscii = 0x21U;
    constexpr uint8_t kMaxVisibleAscii = 0x7EU;
    bool validSn = !sn.empty() && (sn.size() <= NVS_STORE_SN_MAX);
    for (const char raw : sn) {
        const auto ch = static_cast<uint8_t>(raw);
        if ((ch < kMinVisibleAscii) || (ch > kMaxVisibleAscii)) {
            validSn = false;
            break;
        }
    }
    if (!validSn) {
        return cli::fail("bad sn (1-%u bytes)", static_cast<unsigned>(NVS_STORE_SN_MAX));
    }
    if (!submitFactory("factory.sn", sn)) {
        return cli::kCmdFail;
    }
    cli::outPrintf("sn saved; reboot to apply\n");
    return 0;
}

/**
 * @brief 保存或清除产品编码（PN）
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdPn(void * /*ctx*/, int argc, char **argv) noexcept
{
    if (!requireUnlocked()) {
        return cli::kCmdFail;
    }
    if ((argc != static_cast<int>(kTwoArgs)) || (argv == nullptr)) {
        return cli::fail("usage: factory pn <13 digits|clear>");
    }
    const std::string_view arg{std::span<char *const>(argv, kTwoArgs)[1]};
    if (!submitFactory("factory.pn", arg == "clear" ? std::string_view{} : arg)) {
        return cli::kCmdFail;
    }
    cli::outPrintf("pn saved; see 'status sys' for the hardware check\n");
    return 0;
}

/**
 * @brief 校验并提交硬件版本
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval cli::kCmdFail 参数非法、未解锁或提交失败
 * @note 仅控制台任务调用，非 ISR。
 */
int cmdHw(void * /*ctx*/, int argc, char **argv) noexcept
{
    if (!requireUnlocked()) {
        return cli::kCmdFail;
    }
    if ((argc != static_cast<int>(kTwoArgs)) || (argv == nullptr)) {
        return cli::fail("usage: factory hw <version|clear>");
    }
    const std::string_view arg{std::span<char *const>(argv, kTwoArgs)[1]};
    if (!submitFactory("factory.hw_rev", arg == "clear" ? std::string_view{} : arg)) {
        return cli::kCmdFail;
    }
    cli::outPrintf("hardware version saved, reboot to apply\n");
    return 0;
}

/** @brief 显示最近保存的覆盖记录和本次启动的套用状态。 @param app: 应用上下文。 @return 命令返回值。 */
int showPins(const AppContext &app) noexcept
{
    using namespace board::pins;
    const auto *defaults = app.pinDefaults;
    const auto saved = validated(defaults);
    cli::outPrintf("state=%s applied=%s\n", stateName(saved.state),
                   app.pinsApplied ? "true" : "false");
    for (size_t i = 0U; defaults != nullptr && i < kMaxItems; ++i) {
        if (!supported(*defaults, i)) {
            continue;
        }
        const auto function = static_cast<uint8_t>(i + 1U); // 编号最大为 kMaxItems。
        const int pin = saved.items[i] == kAbsent ? gpio(*defaults, i) : saved.items[i] - 1;
        cli::outPrintf("%u %s default=%d saved=%d\n", static_cast<unsigned>(function),
                       functionName(function), gpio(*defaults, i), pin);
    }
    return 0;
}

/** @brief 查看、写入或清除出厂引脚覆盖。 @param argc: 参数数。 @param argv: 参数。 @return 控制台命令结果。 */
int cmdPins(void *, int argc, char **argv) noexcept
{
    if (!requireUnlocked()) {
        return cli::kCmdFail;
    }
    const auto &app = appContext();
    if (argc == 1) {
        return showPins(app);
    }
    if (argc < 2 || argc > 4 || argv == nullptr) {
        return cli::fail("usage: factory pins [set <f=gpio,...> [confirm]|clear]");
    }
    const auto args = std::span{argv, static_cast<size_t>(argc)};
    const std::string_view verbText{args[1]};
    const bool clear = verbText == "clear" && argc == 2;
    const bool confirm = argc == 4 && std::string_view{args[3]} == "confirm";
    if (!clear && (verbText != "set" || (args.size() != kThreeArgs && !confirm))) {
        return cli::fail("usage: factory pins [set <f=gpio,...> [confirm]|clear]");
    }
    board::pins::Items items{};
    const auto parsed = board::pins::parse(clear ? std::string_view{} : args[2], items);
    if (parsed.error != board::pins::Error::kNone) {
        return cli::fail("%s", board::pins::errorName(parsed.error));
    }
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kStorage);
    cmd.verb = verb(StorageVerb::kSetPins);
    static_assert(board::pins::kMaxItems + 1U <= fw::kCommandArgBytes);
    cmd.argLen = board::pins::kMaxItems + 1U;
    std::ranges::copy(items, cmd.args.begin());
    cmd.args[items.size()] = confirm ? 1U : 0U;
    fw::CommandResult reply{};
    auto *executor = app.linkExecutor;
    if (executor == nullptr || !executor->running() || !executor->moduleOk(cmd.target)) {
        return cli::fail("storage not running");
    }
    if (!fw::isOk(executor->call(cmd, reply, kCommandTimeoutMs))) {
        return cli::fail("no response from storage");
    }
    if (!fw::isOk(reply.status)) {
        const auto result = store::unpackPinStatus(reply.detail);
        if (result.error == board::pins::Error::kNone) {
            return report("factory pins", reply);
        }
        return cli::fail("%s %s GPIO%d", board::pins::errorName(result.error),
                         board::pins::functionName(result.function), result.gpio);
    }
    cli::outPrintf("pins saved; reboot to apply\n");
    return 0;
}

/**
 * @brief 校验地址并提交白名单增删命令
 * @param add: true 添加；false 删除
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval cli::kCmdFail 参数非法、未解锁或提交失败
 * @note 仅 console REPL 任务，可等待执行器/NVS，非 ISR。
 */
int wlEdit(bool add, int argc, char **argv) noexcept
{
    const char *const op = add ? "wl-add" : "wl-del";
    if (!requireBluetooth() || !requireUnlocked()) {
        return cli::kCmdFail;
    }
    if ((argc != static_cast<int>(kTwoArgs)) || (argv == nullptr)) {
        return cli::fail("usage: factory %s <MAC>", op);
    }
    const std::span<char *const> args(argv, kTwoArgs);
    return editTrustedAlarm(add, args[1]);
}

/**
 * @brief 提交白名单添加命令
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 * @note 命令表项：签名由 cli::Cmd 固定；添加/删除白名单由同一个 wlEdit 的常量参数区分。
 */
int cmdWlAdd(void * /*ctx*/, int argc, char **argv) noexcept
{
    return wlEdit(true, argc, argv);
}

/**
 * @brief 提交白名单删除命令
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdWlDel(void * /*ctx*/, int argc, char **argv) noexcept
{
    return wlEdit(false, argc, argv);
}

/**
 * @brief 提交白名单清空命令
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdWlClear(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (!requireBluetooth() || !requireUnlocked()) {
        return cli::kCmdFail;
    }
    if (argc != 1) {
        return cli::fail("usage: factory wl-clear");
    }
    fw::Command command{};
    command.target = id(ModuleKind::kBtLink);
    command.verb = verb(LinkVerb::kWhitelistClear);
    return submit(command, "wl-clear") ? 0 : cli::kCmdFail;
}

/**
 * @brief 查询或设置配对窗口
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdPair(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (!requireBluetooth() || !requireUnlocked()) {
        return cli::kCmdFail;
    }
    if (argc != 1) {
        return cli::fail("usage: factory pair");
    }
    return openDefaultPairing();
}

/**
 * @brief 提交报警状态设置命令
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdAlarmSet(void * /*ctx*/, int argc, char **argv) noexcept
{
    if (!requireBluetooth() || !requireUnlocked()) {
        return cli::kCmdFail;
    }
    if ((argc != static_cast<int>(kThreeArgs)) || (argv == nullptr)) {
        return cli::fail("usage: factory alarm-set <state 0-2> <level 0-3>");
    }
    const std::span<char *const> args(argv, kThreeArgs);
    uint8_t state = 0U;
    if (!cli::parseU8(args[1], state) || (state > kAlarmStateMax)) {
        return cli::fail("state 0-2");
    }
    uint8_t level = 0U;
    if (!cli::parseU8(args[2], level) || (level > kAlarmLevelMax)) {
        return cli::fail("level 0-3");
    }
    fw::Command command{};
    command.target = id(ModuleKind::kBtLink);
    command.verb = verb(LinkVerb::kAlarmSet);
    command.args[0] = state;
    command.args[1] = level;
    command.argLen = 2U;
    return submit(command, "alarm-set") ? 0 : cli::kCmdFail;
}

/**
 * @brief 提交报警清除命令
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdAlarmClear(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (!requireBluetooth() || !requireUnlocked()) {
        return cli::kCmdFail;
    }
    if (argc != 1) {
        return cli::fail("usage: factory alarm-clear");
    }
    fw::Command command{};
    command.target = id(ModuleKind::kBtLink);
    command.verb = verb(LinkVerb::kAlarmClear);
    return submit(command, "alarm-clear") ? 0 : cli::kCmdFail;
}

/** @brief 执行已解锁且显式确认的全分区重置。 @param argc: 参数数。 @param argv: 参数。 @retval 0 成功。 */
int cmdErase(void *, int argc, char **argv) noexcept
{
    return requireUnlocked() ? confirmFactoryReset(argc, argv, true) : cli::kCmdFail;
}

/** @brief 恢复 Web 默认凭据并吊销旧 Web 会话。 @param argc 参数数。 @param argv 参数。
 * @retval 0 成功；否则输出错误。 */
int cmdWebReset(void *, int argc, char **) noexcept
{
    if (!requireUnlocked()) {
        return cli::kCmdFail;
    }
    if (argc != 1) {
        return cli::fail("usage: factory web-reset");
    }
#if defined(CONFIG_RTK_WIFI_CONFIG_ENABLE)
    const auto result = appContext().web.resetAuthBlocking(2000U);
    if (result != ESP_OK) {
        return cli::fail("web reset failed: %s", esp_err_to_name(result));
    }
    cli::outPrintf("Web password reset to default\n");
    return 0;
#else
    return cli::fail("wifi config disabled");
#endif
}

constexpr std::array<cli::Verb, 15U> kFactoryVerbs{{
    {"status", nullptr, "show lock state", cmdStatus},
    {"erase", "yes", "erase user and factory NVS, then restart", cmdErase},
    {"unlock", "<key>", "unlock factory commands until reboot", cmdUnlock},
    {"lock", nullptr, "lock factory commands", cmdLock},
    {"sn", "<value>", "write device SN (1-16 chars, reboot to apply)", cmdSn},
    {"pn", "<13 digits|clear>", "write product part number", cmdPn},
    {"wl-add", "<MAC>", "add alarm MAC to whitelist", cmdWlAdd},
    {"wl-del", "<MAC>", "remove alarm MAC from whitelist", cmdWlDel},
    {"wl-clear", nullptr, "clear alarm whitelist", cmdWlClear},
    {"pair", nullptr, "open the alarm pairing window", cmdPair},
    {"alarm-set", "<state> <level>", "force alarm state (0-2) and level (0-3)", cmdAlarmSet},
    {"alarm-clear", nullptr, "clear forced alarm state", cmdAlarmClear},
    {"web-reset", nullptr, "restore default Web password", cmdWebReset},
    {"hw", "<version|clear>", "write hardware version", cmdHw},
    {"pins", "[set <f=gpio,...> [confirm]|clear]", "show or write pin overrides", cmdPins},
}};
constexpr std::array kProductionFactoryVerbs{kFactoryVerbs[0], kFactoryVerbs[4], kFactoryVerbs[11],
                                             kFactoryVerbs[1]};

/**
 * @brief 分派工厂设置子命令
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 * @note 命令表项：签名由 cli::Cmd 的处理器类型固定；默认动词 "status" 在此注入。
 */
int cmdFactory(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(factoryVerbs(), ctx, argc, argv, "status");
}

constexpr std::array<cli::Cmd, 1U> kFactoryCmds{{
    {"factory", "factory <verb>: production settings (hidden, needs unlock)", "<verb>", cmdFactory,
     nullptr, true},
}};

} // namespace

std::span<const cli::Cmd> factoryCmds() noexcept
{
    return kFactoryCmds;
}

std::span<const cli::Verb> factoryVerbs() noexcept
{
    if constexpr (kConsoleProfile == ConsoleProfile::kProduction) {
        return kProductionFactoryVerbs;
    }
    return kFactoryVerbs;
}

bool factoryUnlocked() noexcept
{
    return s_unlocked.load(std::memory_order_relaxed) || consoleIsMaintSession();
}

} // namespace app
