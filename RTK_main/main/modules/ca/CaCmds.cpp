// 控制台 CA 诊断。输出可能阻塞，仅 REPL 任务调用。
#include "modules/ca/CaCmds.hpp"

#include "app/ConsoleProfile.hpp"
#include "app/ConsolePrivilege.hpp"
#include "cli/Out.hpp"
#include "modules/ca/CaStore.hpp"

namespace app::ca {
namespace {
/** @brief 输出目标证书摘要。 @param target: CA 目标。 @retval CA 查询结果。 */
Result printInfo(Target target) noexcept
{
    Info meta{};
    const auto result = info(target, time(), meta);
    if (result != Result::kOk) {
        return result;
    }
    cli::outPrintf("%s state=%s", nameOf(target), nameOf(meta.state));
    if (meta.state != State::kNone) {
        const auto hash = hexOf(meta.hash);
        const auto date = dateOf(meta.notAfter);
        cli::outPrintf(" size=%u sha256=%s not_after=%04u-%02u-%02u cn=%s",
                       static_cast<unsigned>(meta.size), hash.data(),
                       static_cast<unsigned>(date.year), static_cast<unsigned>(date.month),
                       static_cast<unsigned>(date.day), meta.cn.data());
    }
    cli::outPrintf("\n");
    return Result::kOk;
}

/** @brief 查询单个或全部目标。 @param argc: 参数个数。 @param argv: 参数数组。
 * @retval 控制台结果。 */
int cmdInfo(void *, int argc, char **argv) noexcept
{
    if (argc != 1 && argc != 2) {
        return cli::fail("usage: ca info [mqtt|ntrip|http]");
    }
    constexpr std::array kTargets{Target::kMqtt, Target::kNtrip, Target::kHttp};
    // 参数数量已校验，仅保留只读视图。
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    const auto target = args.size() == 2U ? targetOf(args[1]) : Target{};
    const auto targets =
        argc == 2 ? std::span<const Target>{&target, 1U} : std::span<const Target>{kTargets};
    for (const auto item : targets) {
        const auto result = printInfo(item);
        if (result != Result::kOk) {
            return cli::fail("ca %s", nameOf(result));
        }
    }
    cli::outPrintf("OK\n");
    return 0;
}

/** @brief 删除单个目标。 @param argc: 参数个数。 @param argv: 参数数组。
 * @retval 控制台结果。 @note 仅 DEV 的 REPL 任务，允许 NVS 写。 */
int cmdDelete(void *, int argc, char **argv) noexcept
{
    if (!consoleHasAdminPrivilege()) {
        return cli::fail("ca del: unavailable in production");
    }
    if (argc != 2) {
        return cli::fail("usage: ca del <mqtt|ntrip|http>");
    }
    const std::span<char *const, 2> args{argv, 2U};
    const auto result = erase(targetOf(args[1]));
    if (result != Result::kOk) {
        return cli::fail("ca %s", nameOf(result));
    }
    cli::outPrintf("OK\n");
    return 0;
}

/** @brief 分派 CA 控制台命令。 @param ctx: 控制台上下文。 @param argc: 参数个数。
 * @param argv: 参数数组。 @retval 控制台结果。 */
int dispatch(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(verbs(), ctx, argc, argv, "info");
}
} // namespace

std::span<const cli::Cmd> commands() noexcept
{
    static constexpr std::array kCommands{
        cli::Cmd{"ca", "certificate status", "[subcommand]", &dispatch, nullptr}};
    return kCommands;
}

std::span<const cli::Verb> verbs() noexcept
{
    static constexpr std::array kVerbs{
        cli::Verb{"info", "[mqtt|ntrip|http]", "show imported certificates", &cmdInfo},
        cli::Verb{"del", "<mqtt|ntrip|http>", "delete imported certificate", &cmdDelete}};
#if defined(CONFIG_RTK_WS_CONSOLE)
    return kVerbs;
#else
    return consoleHasAdminPrivilege() ? std::span<const cli::Verb>{kVerbs}
                                      : std::span<const cli::Verb>{kVerbs}.first<1>();
#endif
}

} // namespace app::ca
