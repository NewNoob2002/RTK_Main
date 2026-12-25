// NMEA 2000 控制台命令：状态查询、PGN 周期设置与片上 TWAI 回环自测（ADR-0032）。
// 仅控制台 REPL 任务调用，非 ISR。
#include "modules/n2k/N2kModule.hpp"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <span>
#include <string_view>

#include "AppConfig.hpp"
#include "AppContext.hpp"
#include "board/BoardProfile.hpp"
#include "board/ResourceCheck.hpp"
#include "board/TwaiBus.hpp"
#include "cli/Out.hpp"
#include "def/N2kDef.hpp"
#include "n2k/Types.hpp"
#include "support/ConsoleSupport.hpp"

namespace app {
namespace {

constexpr int kDefaultSelfTestGpio = 22;
constexpr int kPgnArgc = 3;
constexpr int kSelftestSingleArgc = 2;
constexpr int kSelftestPairArgc = 3;
constexpr uint32_t kMaxEsp32Gpio = 39U;
constexpr uint32_t kByteMask = 0xFFU;
constexpr int kDecimalBase = 10;
// 合成 NMEA 2000 PGN 129025（优先级 2，DP=1，PF=0xF8，PS=0x01，SA=22 → 0x09F80116）。
constexpr uint32_t kSelfTestCanId = 0x09F80116U;
constexpr std::array<uint8_t, 8U> kSelfTestPayload{
    0x12U, 0x34U, 0x56U, 0x78U, 0x9AU, 0xBCU, 0xDEU, 0xF0U,
};

/**
 * @brief 解析非负十进制整数
 * @param text: 输入字符串
 * @param[out] out: 输出值
 * @retval true 解析成功
 * @retval false 非法或溢出
 * @note 控制台辅助函数，非 ISR。
 */
[[nodiscard]] bool parseU32(const char *text, uint32_t &out) noexcept
{
    if (text == nullptr) {
        return false;
    }
    const std::string_view view{text};
    if (view.empty() || view.front() == '-') {
        return false;
    }
    char *end = nullptr;
    const unsigned long value = std::strtoul(text, &end, kDecimalBase);
    if (end == text || *end != '\0' || value > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

/**
 * @brief 输出 NMEA 2000 总线状态、统计与各 PGN 周期/计数
 * @param argc: 参数个数
 * @retval 0 成功
 * @retval 非零 参数错误
 * @note 控制台 REPL 任务调用，非 ISR。
 */
int cmdN2kStatus(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: n2k status");
    }
    const N2kStatus st = appContext().data.n2kStatus.read();
    cli::outPrintf("n2k=%s bus=%s tx_gpio=%d rx_gpio=%d addr=%u uid=%lu avail=0x%02x\n",
                   st.active ? "active" : "inactive", board::twaiStateName(st.bus.state),
                   static_cast<int>(st.txGpio), static_cast<int>(st.rxGpio),
                   static_cast<unsigned>(st.stack.sourceAddress),
                   static_cast<unsigned long>(st.uniqueNumber),
                   static_cast<unsigned>(st.stack.availableMask));
    cli::outPrintf(
        "frames tx=%lu rx=%lu tx_fail=%lu twai_ok=%lu twai_err=%lu rx_drop=%lu "
        "bus_err=%lu bus_off=%lu recover=%lu\n",
        static_cast<unsigned long>(st.stack.txFrames),
        static_cast<unsigned long>(st.stack.rxFrames), static_cast<unsigned long>(st.stack.txFail),
        static_cast<unsigned long>(st.bus.txOk), static_cast<unsigned long>(st.bus.txErr),
        static_cast<unsigned long>(st.bus.rxDrop), static_cast<unsigned long>(st.bus.busErrors),
        static_cast<unsigned long>(st.bus.busOffCount),
        static_cast<unsigned long>(st.bus.recoverAttempts));
    for (size_t i = 0U; i < n2k::kPgnCount; ++i) {
        // i 处于 0..kPgnCount-1，转换安全。
        const auto pgn = static_cast<n2k::Pgn>(i);
        const bool avail = (st.stack.availableMask & n2k::pgnBit(pgn)) != 0U;
        cli::outPrintf("  pgn %s period_ms=%u avail=%u sent=%lu\n", n2k::pgnName(pgn),
                       static_cast<unsigned>(st.config.periodMs[i]), avail ? 1U : 0U,
                       static_cast<unsigned long>(st.stack.pgnSent[i]));
    }
    return 0;
}

/**
 * @brief 调整单条 PGN 的发送周期（0 关闭，50..60000 ms）
 * @param argc: 参数个数（须为 3）
 * @param argv: argv[1]=PGN 编号或别名，argv[2]=周期毫秒数
 * @retval 0 已生效
 * @retval 非零 参数非法或 N2K 未运行
 * @note 控制台 REPL 任务调用，同步等待 kLink 执行。
 */
int cmdN2kPgn(void * /*ctx*/, int argc,
              char **argv) noexcept // NOLINT(misc-const-correctness): cli::Verb 固定签名
{
    if (argc != kPgnArgc || argv == nullptr) {
        return cli::fail("usage: n2k pgn <pgn|name> <0|50..60000>");
    }
    const std::span<char *const> args(argv, static_cast<size_t>(argc));
    const auto pgnOpt = n2k::pgnFromText(args[1]);
    uint32_t periodRaw = 0U;
    if (!pgnOpt.has_value() || !parseU32(args[2], periodRaw) || periodRaw > n2k::kMaxPeriodMs) {
        return cli::fail("invalid pgn or period");
    }
    // 已校验 periodRaw <= kMaxPeriodMs (60000)，转 uint16_t 安全。
    const auto period = static_cast<uint16_t>(periodRaw);
    if (!n2k::PgnConfig::isValidPeriod(period)) {
        return cli::fail("period must be 0 or %u..%u ms", static_cast<unsigned>(n2k::kMinPeriodMs),
                         static_cast<unsigned>(n2k::kMaxPeriodMs));
    }
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kN2k);
    cmd.verb = verb(N2kVerb::kSetPeriod);
    cmd.argLen = kN2kSetPeriodArgLen;
    // Pgn 底层为 uint8_t，转换安全。
    cmd.args[0] = static_cast<uint8_t>(*pgnOpt);
    // 16 位周期低字节，掩码 kByteMask 保证范围在 uint8_t 内。
    cmd.args[1] = static_cast<uint8_t>(period & kByteMask);
    // 16 位周期高字节，右移 8 位范围在 uint8_t 内。
    cmd.args[2] = static_cast<uint8_t>((period >> 8U) & kByteMask);
    if (!submit(cmd, "n2k pgn")) {
        return 1;
    }
    cli::outPrintf("OK pgn=%s period_ms=%u\n", n2k::pgnName(*pgnOpt),
                   static_cast<unsigned>(period));
    return 0;
}

/**
 * @brief 执行 TWAI 硬件自测回环（发送合成 PGN 129025 扩展帧并校验回环）
 * @param argc: 1 使用板型默认（有收发器）或无收发器单脚 GPIO22；2 单脚回环；3 指定 tx rx
 * @param argv: 可选自定义引脚号（无外部收发器时须 tx == rx，经 GPIO 矩阵回环）
 * @retval 0 自测通过
 * @retval 非零 参数错误、总线已占用或回环失败
 * @note 控制台 REPL 任务调用，非 ISR。
 */
int cmdN2kSelftest(void * /*ctx*/, int argc,
                   char **argv) noexcept // NOLINT(misc-const-correctness): cli::Verb 固定签名
{
    if (argc != 1 && argc != kSelftestSingleArgc && argc != kSelftestPairArgc) {
        return cli::fail("usage: n2k selftest [gpio | tx_gpio rx_gpio]");
    }
    if (appContext().n2k.active()) {
        return cli::fail("n2k bus is already active");
    }
    const board::Profile &profile = board::current();
    const bool hasBoardCan = profile.can.txGpio >= 0 && profile.can.rxGpio >= 0;
    int txGpio = hasBoardCan ? profile.can.txGpio : kDefaultSelfTestGpio;
    int rxGpio = hasBoardCan ? profile.can.rxGpio : kDefaultSelfTestGpio;
    if (argc == kSelftestSingleArgc || argc == kSelftestPairArgc) {
        if (argv == nullptr) {
            return cli::fail("invalid gpio");
        }
        const std::span<char *const> args(argv, static_cast<size_t>(argc));
        uint32_t txVal = 0U;
        uint32_t rxVal = 0U;
        const char *rxArg = argc == kSelftestPairArgc ? args[2] : args[1];
        if (!parseU32(args[1], txVal) || !parseU32(rxArg, rxVal) || txVal > kMaxEsp32Gpio ||
            rxVal > kMaxEsp32Gpio) {
            return cli::fail("invalid gpio");
        }
        txGpio = static_cast<int>(txVal);
        rxGpio = static_cast<int>(rxVal);
    }
    // 借用板级单脚检查拦截 Flash/PSRAM/只输入脚，同时允许无收发器场景下 tx == rx 单脚回环。
    const auto limits = board::resource::familyLimits(board::kProductFamily);
    if (board::resource::checkPin(txGpio, true, limits).issue != board::resource::Issue::kNone ||
        board::resource::checkPin(rxGpio, false, limits).issue != board::resource::Issue::kNone) {
        return cli::fail("unsafe gpio for current family (tx=%d rx=%d)", txGpio, rxGpio);
    }

    n2k::CanFrame tx{};
    tx.id = kSelfTestCanId;
    // kSelfTestPayload 长度固定为 8，转 uint8_t 无损。
    tx.len = static_cast<uint8_t>(kSelfTestPayload.size());
    tx.data = kSelfTestPayload;
    n2k::CanFrame rx{};
    if (!board::TwaiBus::runLoopbackSelfTest(txGpio, rxGpio, tx, rx)) {
        return cli::fail("twai loopback self-test failed (tx=%d rx=%d)", txGpio, rxGpio);
    }
    cli::outPrintf("OK twai loopback PASS tx=%d rx=%d id=0x%08lx len=%u\n", txGpio, rxGpio,
                   static_cast<unsigned long>(rx.id), static_cast<unsigned>(rx.len));
    return 0;
}

constexpr std::array kN2kVerbs{
    cli::Verb{"status", nullptr, "show NMEA 2000 bus, address and PGN stats", &cmdN2kStatus},
    cli::Verb{"pgn", "<pgn|name> <period_ms>", "set PGN period (0=off, 50..60000 ms)", &cmdN2kPgn},
    cli::Verb{"selftest", "[gpio | tx_gpio rx_gpio]", "run TWAI loopback self-test",
              &cmdN2kSelftest},
};

/**
 * @brief 分派 n2k 顶层控制台命令
 * @param ctx: 控制台上下文
 * @param argc: 参数个数
 * @param argv: 参数数组
 * @retval 0 成功；非零失败
 * @note 控制台 REPL 任务调用，非 ISR。
 */
int cmdN2k(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(kN2kVerbs, ctx, argc, argv, "status");
}

} // namespace

std::span<const cli::Cmd> n2kCmds() noexcept
{
    static constexpr std::array kCommands{
        cli::Cmd{"n2k", "n2k <status|pgn|selftest>: NMEA 2000 CAN status and test",
                 "<status|pgn|selftest>", &cmdN2k, nullptr},
    };
    return kCommands;
}

std::span<const cli::Verb> n2kVerbs() noexcept
{
    return kN2kVerbs;
}

} // namespace app
