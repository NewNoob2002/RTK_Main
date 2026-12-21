// 为指示输出提供状态查询和 DEV 自检命令。
// 仅控制台任务执行；输出可阻塞，非 ISR，不分配堆。
#include "modules/indicator/IndicatorModule.hpp"

#include <array>
#include <charconv>
#include <cinttypes>
#include <string_view>

#include "app/ConsoleProfile.hpp"
#include "app/ConsolePrivilege.hpp"
#include "AppContext.hpp"
#include "board/BoardProfile.hpp"
#include "cli/Out.hpp"
#include "support/ConsoleSupport.hpp"
#include "modules/indicator/IndicatorEngine.hpp"

namespace app {
namespace {

using indicator::PatternId;
using indicator::Source;

constexpr std::array kPatternNames{
    "fence-enter", "fence-exit",     "precision-lost", "low-battery", "boot", "shutdown",
    "locate",      "server-warning", "net-lost",       "custom",      "test"};
constexpr std::array kOutputNames{"led", "motor", "beep"};
// PatternId 底层值从零连续排列，kCustom 索引可拓宽。
constexpr size_t kCustomPatternIndex = static_cast<size_t>(PatternId::kCustom);
static_assert(kPatternNames.size() == kCustomPatternIndex + 2U);

/**
 * @brief 显示 GPIO 电平、活动请求和调度诊断
 * @param argc: 参数个数，含动词
 * @retval 0 已输出状态
 * @retval 非零 参数错误
 * @note 控制台任务，输出可阻塞，非 ISR。
 */
int cmdStatus(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: ind status");
    }
    const auto state = indicator::snapshot();
    const auto &profile = board::current();
    const std::array pins{profile.led, profile.motor, profile.beeper};
    for (size_t i = 0U; i < pins.size(); ++i) {
        const auto mask = indicator::bit(indicator::kOutputs[i]);
        if ((state.available & mask) == 0U) {
            cli::outPrintf("%s=absent\n", kOutputNames[i]);
            continue;
        }
        const bool on = (state.on & mask) != 0U;
        cli::outPrintf("%s gpio=%d level=%u on=%u\n", kOutputNames[i], pins[i].gpio,
                       on == pins[i].activeHigh ? 1U : 0U, on ? 1U : 0U);
    }
    cli::outPrintf(
        "active=%zu capHits=%" PRIu32 " rejected=%" PRIu32 " maxTimerLateUs=%" PRIu32 " fault=%u\n",
        state.count, state.capHits, state.rejected, state.maxTimerLateUs, state.fault ? 1U : 0U);
    for (const auto &request : std::span{state.requests}.first(state.count)) {
        // 已验证的节奏编号和来源可无损拓宽，用于表索引和十进制显示。
        cli::outPrintf("source=%u pattern=%s priority=%u mask=0x%" PRIx32 "\n",
                       static_cast<unsigned>(request.source),
                       kPatternNames[static_cast<size_t>(request.pattern)],
                       unsigned{request.priority}, request.mask);
    }
    return 0;
}

/**
 * @brief 启动命令行指定的预置节奏
 * @param argc: 参数个数，含动词
 * @param argv: 参数数组
 * @retval 0 请求被接受
 * @retval 非零 参数非法或驱动拒绝请求
 * @note DEV 控制台任务，非 ISR。
 */
int cmdPlay(
    void * /*ctx*/, int argc,
    char **argv) noexcept // NOLINT(misc-const-correctness): cli::Verb 回调签名固定为 char **。
{
    if (argc != 2) {
        return cli::fail("usage: ind play <pattern>");
    }
    const std::span<char *const, 2U> args{argv, 2U};
    for (size_t i = 0U; i < kCustomPatternIndex; ++i) {
        if (std::string_view{args[1]} == kPatternNames[i]) {
            // 索引严格位于预置节奏表内，转换为枚举安全。
            const auto result = indicator::play(Source::kConsole, static_cast<PatternId>(i));
            return fw::isOk(result) ? 0 : cli::fail("ind play %s", fw::toString(result));
        }
    }
    return cli::fail("unknown indicator pattern");
}

/**
 * @brief 立即停止所有指示输出
 * @param argc: 参数个数，含动词
 * @retval 0 已停止所有请求
 * @retval 非零 参数错误
 * @note DEV 控制台任务，非 ISR。
 */
int cmdStop(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: ind stop");
    }
    indicator::stopAll();
    return 0;
}

/**
 * @brief 解析完整的十进制无符号参数
 * @param value: 待解析的文本
 * @param[out] number: 调用成功时写入解析值，失败时不使用
 * @retval true 完整且可表示
 * @retval false 格式非法或溢出
 */
bool numberArg(std::string_view value, uint32_t &number) noexcept
{
    const auto parsed = std::from_chars(value.begin(), value.end(), number);
    return parsed.ec == std::errc{} && parsed.ptr == value.end();
}

/**
 * @brief 将逗号分隔的输出名转换为掩码
 * @param names: 输出名列表，或 all
 * @retval 非零 合法输出掩码
 * @retval 0 空、未知或重复输出
 */
indicator::Mask outputMask(std::string_view names) noexcept
{
    if (names == "all") {
        return indicator::kAll;
    }
    indicator::Mask mask = 0U;
    for (;;) {
        const auto comma = names.find(',');
        const auto token = names.substr(0U, comma);
        size_t index = 0U;
        while (index < kOutputNames.size() && token != kOutputNames[index]) {
            ++index;
        }
        if (index == kOutputNames.size()) {
            return 0U;
        }
        const auto bit = indicator::bit(indicator::kOutputs[index]);
        if ((mask & bit) != 0U) {
            return 0U;
        }
        mask |= bit;
        if (comma == std::string_view::npos) {
            return mask;
        }
        names.remove_prefix(comma + 1U);
    }
}

/**
 * @brief 单次导通指定引脚
 * @param argc: 参数个数，含动词
 * @param argv: 参数数组
 * @retval 0 请求被接受
 * @retval 非零 参数非法或驱动拒绝请求
 * @note DEV 控制台任务，非 ISR。
 */
int cmdTest(
    void * /*ctx*/, int argc,
    char **argv) noexcept // NOLINT(misc-const-correctness): cli::Verb 回调签名固定为 char **。
{
    constexpr size_t kTestArgs = 3U;
    // 固定命令参数数为 3，转换为 int 无损。
    if (argc != static_cast<int>(kTestArgs)) {
        return cli::fail("usage: ind test <led|motor|beep> <ms>");
    }
    const std::span<char *const, kTestArgs> args{argv, kTestArgs};
    uint32_t ms = 0U;
    if (!numberArg(args[2], ms)) {
        return cli::fail("invalid duration");
    }
    const auto status = indicator::test(outputMask(args[1]), ms);
    return fw::isOk(status) ? 0 : cli::fail("ind test %s", fw::toString(status));
}

/**
 * @brief 校验并试听有限时长的自定义组节奏
 * @param argc: 参数个数，含动词
 * @param argv: 参数数组
 * @retval 0 请求被接受
 * @retval 非零 参数非法或驱动拒绝请求
 * @note DEV 控制台任务，非 ISR。
 */
int cmdCustom(
    void * /*ctx*/, int argc,
    char **argv) noexcept // NOLINT(misc-const-correctness): cli::Verb 回调签名固定为 char **。
{
    using namespace indicator;
    constexpr std::array kMaxArgs{uint32_t{kMaxPulseMs}, uint32_t{kMaxPulseMs}, uint32_t{kMaxBurst},
                                  uint32_t{kMaxGapMs}, kMaxDurationMs};
    std::array<uint32_t, kMaxArgs.size()> values{};
    constexpr size_t kPrefixArgs = 2U; // custom 和 outputs
    constexpr size_t kCustomArgs = kPrefixArgs + kMaxArgs.size();
    // 固定命令参数数为 7，转换为 int 无损。
    if (argc != static_cast<int>(kCustomArgs)) {
        return cli::fail("usage: ind custom <outputs> <on> <off> <burst> <gap> <dur>");
    }
    const std::span<char *const, kCustomArgs> args{argv, kCustomArgs};
    const Mask mask = outputMask(args[1]);
    if (mask == 0U) {
        return cli::fail("outputs: comma-separated led,motor,beep or all");
    }
    for (size_t i = 0U; i < values.size(); ++i) {
        if (!numberArg(args[i + kPrefixArgs], values[i]) || values[i] > kMaxArgs[i]) {
            return cli::fail("indicator timing out of range");
        }
    }
    const auto [onMs, offMs, burst, gapMs, durationMs] = values;
    if (durationMs == 0U) {
        return cli::fail("custom requires a finite duration");
    }
    // 上面已限制每个值的最大范围，窄化安全。
    const TrackSpec track{static_cast<uint16_t>(onMs), static_cast<uint16_t>(offMs),
                          static_cast<uint16_t>(gapMs), static_cast<uint8_t>(burst), true};
    const PatternSpec spec = applyMask(
        {track, track, track, durationMs, kDiagnosticPriority}, (mask & bit(Output::kLed)) != 0U,
        (mask & bit(Output::kBeep)) != 0U, (mask & bit(Output::kMotor)) != 0U);
    const auto error = validate(spec);
    if (error != PatternError::kOk) {
        // 输出对应 PatternError 枚举值，底层值可无损拓宽。
        return cli::fail("invalid indicator pattern (%u)", static_cast<unsigned>(error));
    }
    const auto status = play(Source::kConsole, spec);
    return fw::isOk(status) ? 0 : cli::fail("ind custom %s", fw::toString(status));
}

/** @brief 以一条设置事务提交断网告警。 @param enable: 开关。 @param seconds: 阈值秒。 @param beep: 蜂鸣。 @param mask: 监测位。 @param withMask: 是否指定监测位。 @retval 控制台状态。 @note 控制台任务，可阻塞。 */
int submitNetLost(uint32_t enable, uint32_t seconds, uint32_t beep, uint32_t mask,
                  bool withMask) noexcept
{
    // 保留旧命令对前导零的兼容。省略 mask 时由执行器保留提交时的当前值。
    constexpr uint32_t kTimeoutMs = 3000U;
    std::array<char, 4U> digits{};
    const auto encoded = std::to_chars(digits.begin(), digits.end(), seconds);
    if (encoded.ec != std::errc{}) {
        return cli::fail("netlost save failed");
    }
    const char maskDigit = static_cast<char>('0' + mask); // 1..7。
    const std::array fields{
        settings::FieldWrite{settings::kNetLostEnable, enable ? "1" : "0"},
        settings::FieldWrite{settings::kNetLostThreshold,
                             std::string_view{digits.begin(), encoded.ptr}},
        settings::FieldWrite{settings::kNetLostBeep, beep ? "1" : "0"},
        settings::FieldWrite{settings::kNetLostMask, std::string_view{&maskDigit, 1U}}};
    settings::Ticket ticket{};
    fw::CommandResult result{};
    settings::Error error{};
    const auto selected = std::span{fields}.first(withMask ? fields.size() : fields.size() - 1U);
    return appContext().settings.setNetGroup(selected, settings::Caller::kConsole, ticket) ==
                       settings::Error::kOk &&
                   waitSetting(ticket, kTimeoutMs, result, error)
               ? 0
               : cli::fail("netlost save failed");
}

/**
 * @brief 查询或保存断网告警设置。
 * @param argc: 含动词的参数数。
 * @param argv: 控制台分词。
 * @retval 0 查询或保存成功，非零为参数或存储错误。
 * @note 仅控制台任务，保存可阻塞，生产档只读。
 */
int cmdNetLost(void * /*ctx*/, int argc, char **argv) noexcept
{
    using store::NetLostConfig;
    constexpr int kSetArgs = 5;
    constexpr int kWithMask = 6;
    constexpr size_t kThresholdArg = 3U;
    if (argc < 1 || argc > kWithMask) {
        return cli::fail("invalid netlost arguments");
    }
    // argc 已限制为 1..6。
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    const auto cfg = appContext().data.netLostConfig.read();
    if (argc == 1 || (argc == 2 && std::string_view{args[1]} == "status")) {
        cli::outPrintf("enable=%d threshold_s=%d beep=%d mask=%d\n", cfg.enable, cfg.thresholdS,
                       cfg.beep, cfg.monitorMask);
        return 0;
    }
    if (consoleHasAdminPrivilege()) {
        if (argc >= kSetArgs && std::string_view{args[1]} == "set") {
            uint32_t enable{}, seconds{}, beep{}, mask = cfg.monitorMask;
            if (!numberArg(args[2], enable) || !numberArg(args[kThresholdArg], seconds) ||
                !numberArg(args[4], beep) ||
                (argc == kWithMask && !numberArg(args[kSetArgs], mask)) || enable > 1U ||
                beep > 1U || seconds < NetLostConfig::kMinSeconds ||
                seconds > NetLostConfig::kMaxSeconds || mask < 1U ||
                mask > NetLostConfig::kAllLinks) {
                return cli::fail("expected enable 0|1, threshold 10..3600, beep 0|1, mask 1..7");
            }
            return submitNetLost(enable, seconds, beep, mask, argc == kWithMask);
        }
    }
    return cli::fail("usage: ind netlost status");
}

/**
 * @brief 按档位的动词表分派指示命令
 * @param ctx: 控制台上下文
 * @param argc: 参数个数
 * @param argv: 参数数组
 * @retval 0 执行成功
 * @retval 非零 命令失败
 * @note 控制台任务，输出可阻塞，非 ISR。
 */
int cmdIndicator(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(indicatorVerbs(), ctx, argc, argv, "status");
}

} // namespace

std::span<const cli::Cmd> indicatorCmds() noexcept
{
    static constexpr std::array kCommands{cli::Cmd{"ind", "indicator output status",
                                                   kConsoleProfile == ConsoleProfile::kDev
                                                       ? "[status|netlost|play|stop|test|custom]"
                                                       : "[status|netlost]",
                                                   &cmdIndicator, nullptr}};
    return kCommands;
}

std::span<const cli::Verb> indicatorVerbs() noexcept
{
    constexpr cli::Verb kStatus{"status", nullptr, "show output levels and active requests",
                                &cmdStatus};
    constexpr cli::Verb kNetLost{"netlost",
                                 kConsoleProfile == ConsoleProfile::kDev
                                     ? "[status|set <enable> <threshold_s> <beep> [mask]]"
                                     : "[status|set <enable> <threshold_s> <beep> [mask]]",
                                 "network loss alarm", &cmdNetLost};
    if (kConsoleProfile == ConsoleProfile::kProduction) {
        static constexpr std::array kProduction{kStatus, kNetLost};
        return kProduction;
    }
    if (consoleHasAdminPrivilege()) {
        static constexpr std::array kDev{
            kStatus,
            kNetLost,
            cli::Verb{
                "play", "<pattern>",
                "fence-enter, fence-exit, precision-lost, low-battery, server-warning, net-lost, boot, shutdown, locate",
                &cmdPlay},
            cli::Verb{"stop", nullptr, "stop all indicator outputs", &cmdStop},
            cli::Verb{"test", "<led|motor|beep> <ms>", "turn on one output once", &cmdTest},
            cli::Verb{"custom", "<outputs> <on> <off> <burst> <gap> <dur>",
                      "audition a finite custom pattern", &cmdCustom},
        };
        return kDev;
    } else {
        static constexpr std::array kProduction{kStatus, kNetLost};
        return kProduction;
    }
}

} // namespace app
