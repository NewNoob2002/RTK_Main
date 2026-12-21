// gnss 命令组（ADR-0010 §2.7）：gnss status|fix|sats|probe|reset|rate <hz>|send <text>。
// 仅在 console REPL 任务调用，非 ISR；只读命令读 DataCenter Slot，改状态命令经 ioExecutor::call 投递。

#include "modules/gnss/GnssModule.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>

#include "esp_err.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "AppConfig.hpp"
#include "AppContext.hpp"
#include "app/ConsolePrivilege.hpp"
#include "app/ConsoleProfile.hpp"
#include "board/BoardProfile.hpp"
#include "cli/Console.hpp"
#include "cli/Out.hpp"
#include "core/services/GnssService.hpp"
#include "data/GnssOutput.hpp"
#include "def/GnssDef.hpp"
#include "def/GnssSubDef.hpp"
#include "gnss/Controller.hpp"
#include "gnss/Types.hpp"
#include "modules/gnss/GnssCmdPack.hpp"
#include "modules/gnss/GnssCmdsPrivate.hpp"
#include "modules/gnss/GnssConsoleValue.hpp"
#include "rtos/EspStatus.hpp"
#include "support/ConsoleSupport.hpp"

namespace app {

namespace {

/** 等待变更判定的轮询间隔与上限：须长于 GnssModule 的 kApplyTimeoutMs（5 s，频率重配含基础脚本）。 */
constexpr uint32_t kApplyPollMs = 50U;
constexpr uint32_t kApplyPollRounds = 120U;
constexpr uint32_t kSettingApplyTimeoutMs = kApplyPollMs * kApplyPollRounds;
constexpr int kOutSetArgc = 3;
constexpr size_t kSettingValueBufBytes = 16U;

/**
 * @brief 把 GNSS 执行结果转成控制台诊断
 * @param res: 执行结果
 * @retval true 状态为 kOk
 * @retval false 执行失败，已打印错误
 * @note 仅 console REPL 任务；输出可阻塞，非 ISR。
 */
bool reportGnssResult(const fw::CommandResult &res) noexcept
{
    switch (res.status) {
    case fw::Result::kOk:
        return true;
    case fw::Result::kInvalidArg:
        (void)cli::fail("invalid argument");
        return false;
    case fw::Result::kInvalidState:
        (void)cli::fail("gnss not ready");
        return false;
    case fw::Result::kBusy:
        (void)cli::fail("gnss busy");
        return false;
    case fw::Result::kIoError:
        (void)cli::fail("gnss io error: %s", esp_err_to_name(res.detail));
        return false;
    default:
        (void)cli::fail("gnss error %u", static_cast<unsigned>(res.status));
        return false;
    }
}

bool submitGnss(const fw::Command &cmd) noexcept;

/**
 * @brief 读取最新 GNSS 状态并打印输出目录
 * @note 独立栈帧（noinline）：GnssStatus 副本不叠加到调用方帧上；console_repl 仅 3 KiB 栈，
 *       HIL 中 gnss out <name> <val> 曾因多份 GnssStatus 叠加在打印 RTCM 行时栈溢出。
 */
[[gnu::noinline]] void printCurrentOutputCatalog() noexcept
{
    const GnssStatus st = appContext().data.gnssStatus.read();
    printGnssOutputCatalog(st);
}

/** @brief 只取 applySeq，调用方不必持有整份 GnssStatus。 @retval 当前 applySeq。 */
[[nodiscard, gnu::noinline]] uint32_t currentApplySeq() noexcept
{
    return appContext().data.gnssStatus.read().applySeq;
}

/** @brief 只取当前接收机型号。 @retval 当前型号。 */
[[nodiscard, gnu::noinline]] gnss::Model currentGnssModel() noexcept
{
    return appContext().data.gnssStatus.read().model;
}

/**
 * @brief 判断自 beforeApplySeq 之后是否有一次输出变更被接收机拒绝并回滚
 * @param beforeApplySeq: 提交前的 applySeq
 * @retval true 已判定且为回滚
 */
[[nodiscard, gnu::noinline]] bool restoredSince(uint32_t beforeApplySeq) noexcept
{
    const GnssStatus st = appContext().data.gnssStatus.read();
    return (st.applySeq != beforeApplySeq) && (st.lastApply == GnssApply::kRestored);
}

/**
 * @brief 提交命令并等待两阶段提交判定（applySeq 前进），再按 lastApply 给 OK/ERR。 仅在 console REPL 任务调用；阻塞轮询，最长 6 s（不阻塞 kIo）。
 * @param cmd: 待处理指令
 * @retval true 提交、应用与落盘均成功
 * @retval false 未运行、提交失败、被拒、落盘失败或等待超时
 * @note 仅 console REPL 任务；提交后最多轮询 6 s，不阻塞 kIo，非 ISR。
 */
bool submitGnssAndWait(const fw::Command &cmd) noexcept
{
    const uint32_t beforeApplySeq = currentApplySeq();
    if (!submitGnss(cmd)) {
        return false;
    }
    for (uint32_t round = 0U; round < kApplyPollRounds; ++round) {
        const GnssStatus after = appContext().data.gnssStatus.read();
        if (after.applySeq != beforeApplySeq) {
            if (after.lastApply == GnssApply::kRestored) {
                (void)cli::fail("receiver rejected output change, reverted");
                return false;
            }
            if (after.lastApply != GnssApply::kOk) {
                (void)cli::fail("output applied but settings save failed");
                return false;
            }
            printGnssOutputCatalog(after);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(kApplyPollMs));
    }
    (void)cli::fail("gnss output apply timeout");
    return false;
}

/**
 * @brief 向 IO 执行器提交 GNSS 命令并打印失败原因
 * @param cmd: 待处理指令
 * @retval true 已提交且命令返回 kOk
 * @retval false 执行器不可用、提交失败或命令失败
 * @note 仅 console REPL 任务；等待执行器结果，非 ISR。
 */
bool submitGnss(const fw::Command &cmd) noexcept
{
    if (appContext().ioExecutor == nullptr) {
        (void)cli::fail("gnss not running");
        return false;
    }
    fw::CommandResult res{};
    if (!submitRawTo(*appContext().ioExecutor, ModuleKind::kGnss, "gnss not running", cmd, res)) {
        return false;
    }
    return reportGnssResult(res);
}

/**
 * @brief 提交人工 GNSS 重探命令
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdGnssProbe(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: gnss probe");
    }
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kGnss);
    cmd.verb = static_cast<uint8_t>(GnssVerb::kProbe);
    return submitGnss(cmd) ? 0 : cli::kCmdFail;
}

/**
 * @brief 提交 GNSS 控制器重启命令
 * @param argc: 命令参数个数（含动词）
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdGnssReset(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: gnss reset");
    }
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kGnss);
    cmd.verb = static_cast<uint8_t>(GnssVerb::kReset);
    return submitGnss(cmd) ? 0 : cli::kCmdFail;
}

/**
 * @brief 汇总经 settings::Service 下发 GNSS 输出/频率变更的结果并按既有格式输出
 * @param beforeApplySeq: 提交前的 applySeq
 * @param res: 执行器返回的命令结果
 * @param err: 设置服务映射后的错误码
 * @retval true 生效并已打印输出计划
 * @retval false 失败并已按既有文本打印 ERR
 * @note 仅 console REPL 任务，非 ISR。
 */
bool reportGnssSettingApply(uint32_t beforeApplySeq, const fw::CommandResult &res,
                            settings::Error err) noexcept
{
    if (err == settings::Error::kOk) {
        printCurrentOutputCatalog();
        return true;
    }
    if (err == settings::Error::kTimeout) {
        static_cast<void>(cli::fail("gnss output apply timeout"));
        return false;
    }
    if (err == settings::Error::kBusy) {
        static_cast<void>(cli::fail("gnss busy"));
        return false;
    }
    if (err == settings::Error::kBadValue) {
        static_cast<void>(cli::fail("invalid argument"));
        return false;
    }
    if (err == settings::Error::kUnsupported) {
        static_cast<void>(cli::fail(
            appContext().data.gnssCaps.read().enabled ? "gnss not ready" : "gnss not running"));
        return false;
    }
    if (restoredSince(beforeApplySeq)) {
        static_cast<void>(cli::fail("receiver rejected output change, reverted"));
        return false;
    }
    if (res.status != fw::Result::kOk) {
        return reportGnssResult(res);
    }
    static_cast<void>(cli::fail("gnss not ready"));
    return false;
}

/**
 * @brief 校验并提交 GNSS 定位频率变更
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdGnssRate(void * /*ctx*/, int argc, char **argv) noexcept
{
    if ((argc != 2) || (argv == nullptr)) {
        return cli::fail("usage: gnss rate <1|2|5|10|20>");
    }
    const std::span<char *const> args{argv, 2U};
    uint8_t hz = 0U;
    if (!cli::parseU8(args[1], hz)) {
        return cli::fail("invalid rate: %s", args[1]);
    }
    if (appContext().ioExecutor == nullptr) {
        return cli::fail("gnss not running");
    }
    const uint32_t beforeApplySeq = currentApplySeq();
    std::array<char, kSettingValueBufBytes> valBuf{};
    const int len = std::snprintf(valBuf.data(), valBuf.size(), "%u", static_cast<unsigned>(hz));
    if ((len <= 0) || (static_cast<size_t>(len) >= valBuf.size())) {
        return cli::fail("invalid rate: %s", args[1]);
    }
    fw::CommandResult res{};
    settings::Error err = settings::Error::kOk;
    static_cast<void>(submitSetting("gnss.rate",
                                    std::string_view{valBuf.data(), static_cast<size_t>(len)},
                                    false, kSettingApplyTimeoutMs, res, err));
    return reportGnssSettingApply(beforeApplySeq, res, err) ? 0 : cli::kCmdFail;
}

/**
 * @brief 拼接并提交原始 GNSS 命令文本
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 */
int cmdGnssSend(void * /*ctx*/, int argc, char **argv) noexcept
{
    if ((argc < 2) || (argv == nullptr)) {
        return cli::fail("usage: gnss send <text>");
    }
    // argc 已验证为正；转换为 size_t 不改变数值。
    const std::span<char *const> args{argv, static_cast<size_t>(argc)};
    fw::Command cmd{};
    cmd.target = id(ModuleKind::kGnss);
    cmd.verb = static_cast<uint8_t>(GnssVerb::kSend);
    size_t pos = 0U;
    for (size_t i = 1U; i < args.size(); ++i) {
        const size_t partLen = std::strlen(args[i]);
        const size_t need = (i > 1) ? (partLen + 1U) : partLen;
        if (need > (cmd.args.size() - pos)) {
            return cli::fail("command too long (max %u)", static_cast<unsigned>(cmd.args.size()));
        }
        if (i > 1) {
            cmd.args[pos] = static_cast<uint8_t>(' ');
            ++pos;
        }
        std::memcpy(std::span{cmd.args}.subspan(pos, partLen).data(), args[i], partLen);
        pos += partLen;
    }
    if (pos == 0U) {
        return cli::fail("empty command");
    }
    // 按字符查看命令字节。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto *command = reinterpret_cast<const char *>(cmd.args.data());
    const std::string_view text{command, pos};
    if (detail::changesConnectedGnssBaud(text, board::gnssReceiverPort())) {
        return cli::fail("use gnss baud for the connected port");
    }
    cmd.argLen = static_cast<uint8_t>(pos);
    return submitGnss(cmd) ? 0 : cli::kCmdFail;
}

/**
 * @brief 查询或设置 GNSS 输出配置
 * @param argc: 参数个数
 * @param argv: 参数数组
 * @retval 0 表示成功
 * @note 仅 console REPL/模块任务路径，非 ISR；不分配堆。
 */
/**
 * @brief 提交全部输出恢复默认
 * @retval 0 成功；cli::kCmdFail 打包或执行失败
 * @note 独立栈帧（noinline）：fw::Command 不叠加到 cmdGnssOut 帧上。
 */
[[gnu::noinline]] int submitGnssOutDefaults() noexcept
{
    bool ok = false;
    const auto cmd = detail::packGnssOut(data::GnssOutConfig::defaults(), ok);
    return ok && submitGnssAndWait(cmd) ? 0 : cli::kCmdFail;
}

/**
 * @brief 设置单条输出周期并打印结果
 * @param nameArg: 目录中的输出名
 * @param value: 秒数、0 或 default
 * @retval 0 成功；cli::kCmdFail 参数或应用失败，已输出 ERR
 * @note 独立栈帧（noinline）；仅 console REPL 任务。
 */
[[gnu::noinline]] int setGnssOutput(const char *nameArg, const char *value) noexcept
{
    const std::string_view name{nameArg};
    constexpr size_t kKeyBytes = 32U;
    std::array<char, kKeyBytes> key{};
    const size_t len = settings::kGnssOutputPrefix.size() + name.size();
    if (len > key.size() ||
        data::findOutputName(data::outputCatalog(currentGnssModel()), name) == nullptr) {
        return cli::fail("unknown output: %s", nameArg);
    }
    auto end = std::ranges::copy(settings::kGnssOutputPrefix, key.begin()).out;
    std::ranges::copy(name, end);
    const uint32_t beforeApplySeq = currentApplySeq();
    fw::CommandResult res{};
    settings::Error err = settings::Error::kOk;
    static_cast<void>(submitSetting(std::string_view{key.data(), len}, value, false,
                                    kSettingApplyTimeoutMs, res, err));
    return reportGnssSettingApply(beforeApplySeq, res, err) ? 0 : cli::kCmdFail;
}

/**
 * @brief gnss out：显示、恢复默认或设置单条接收机输出周期
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；各分支在独立 noinline 帧中执行，控制 console_repl 栈峰值。
 */
int cmdGnssOut(void * /*ctx*/, int argc, char **argv) noexcept
{
    const std::span<char *const> args{(argv != nullptr) ? argv : nullptr,
                                      ((argv != nullptr) && (argc > 0)) ? static_cast<size_t>(argc)
                                                                        : 0U};
    if ((args.size() >= 2U) && (std::string_view{args[1]} == "rtcm")) {
        return detail::cmdGnssOutRtcm(args);
    }
    if (args.size() <= 1U || (args.size() == 2U && std::string_view{args[1]} == "show")) {
        printCurrentOutputCatalog();
        return 0;
    }
    if (args.size() == 2U && std::string_view{args[1]} == "defaults") {
        return submitGnssOutDefaults();
    }
    if (args.size() != kOutSetArgc) {
        return cli::fail("usage: gnss out [show|defaults|rtcm|<name> <seconds|0|default>]");
    }
    return setGnssOutput(args[1], args[2]);
}

/**
 * @brief 打印一次读回结论（ERR not supported / ERR busy / 文本 + lines + OK）
 * @param rb: 已发布的读回结论
 * @return 0: 打印成功（由分发器补上 OK）；其他: cli::kCmdFail
 */
int printReadback(const GnssReadback &rb) noexcept
{
    if (!rb.supported) {
        return cli::fail("not supported");
    }
    if (rb.busy) {
        return cli::fail("busy");
    }
    if (rb.len != 0U) {
        // 文本为若干 "...\n" 行，不以 '\0' 结尾，因此按长度整块写出。
        cli::outWrite(appContext().data.gnssReadbackText.data(), rb.len);
    }
    cli::outPrintf("lines=%u%s\n", static_cast<unsigned>(rb.lines),
                   rb.truncated ? " truncated" : "");
    return 0;
}

/**
 * @brief `gnss config`：读回模块当前配置并逐行打印（ADR-0012 §2.7）
 * @param argc: 参数个数（只允许 1）
 * @param argv: 参数向量
 * @return 0: 成功；其他: cli::kCmdFail（ERR 原因已打印）
 * @note 仅 console REPL 任务，阻塞等待模块结论，最长 6 s。
 */
int cmdGnssConfig(void * /*ctx*/, int argc, char **argv) noexcept
{
    const std::span<char *const> args{(argv != nullptr) ? argv : nullptr,
                                      ((argv != nullptr) && (argc > 0)) ? static_cast<size_t>(argc)
                                                                        : 0U};
    if (args.size() > 1U) {
        return cli::fail("usage: gnss config");
    }
    if (appContext().ioExecutor == nullptr) {
        return cli::fail("gnss not running");
    }
    const uint32_t before = appContext().data.gnssReadback.read().seq;
    const fw::Command cmd = detail::packGnssReadback();
    fw::CommandResult res{};
    if (!submitRawTo(*appContext().ioExecutor, ModuleKind::kGnss, "gnss not running", cmd, res)) {
        return cli::kCmdFail;
    }
    // 模块在 onCommand 里同步发布被拒结论，成功则等读回窗口收尾（≤ 5 s，这里给 6 s 余量）。
    for (uint32_t round = 0U; round < kApplyPollRounds; ++round) {
        const GnssReadback rb = appContext().data.gnssReadback.read();
        if (rb.seq != before) {
            return printReadback(rb);
        }
        vTaskDelay(pdMS_TO_TICKS(kApplyPollMs));
    }
    return cli::fail("timeout");
}

/**
 * @brief 解析 `gnss gate` 的 min_sats 十进制参数（0..40）
 * @param text: 命令行参数文本
 * @param[out] out: 成功时写入卫星数阈值
 * @retval true 合法整数且在 0..40 范围内
 * @retval false 空串、含非数字或越界
 * @note 纯解析辅助，不阻塞，非 ISR。
 */
bool parseGgaGateMinSats(std::string_view text, uint8_t &out) noexcept
{
    constexpr uint32_t kDecimalBase = 10U;
    if (text.empty()) {
        return false;
    }
    uint32_t value = 0U;
    for (const char ch : text) {
        if ((ch < '0') || (ch > '9')) {
            return false;
        }
        value = (value * kDecimalBase) + static_cast<uint32_t>(ch - '0');
        if (value > ::gnss::GgaGateConfig::kMaxMinSats) {
            return false;
        }
    }
    // 上面已限制 value <= kMaxMinSats(40)，窄化到 uint8_t 安全。
    out = static_cast<uint8_t>(value);
    return true;
}

/**
 * @brief 打印当前 GGA 质量门控配置与运行态计数
 * @note 仅 console REPL 任务，从 DataCenter 读取快照，非 ISR。
 */
void printGgaGateStatus() noexcept
{
    const auto gate = appContext().data.ggaGateStatus.read();
    cli::printSection("gnss_gate");
    cli::printKv("gga_gate", "%s", gate.enabled ? "on" : "off");
    cli::printKv("min_sats", "%u", static_cast<unsigned>(gate.minSats));
    cli::printKv("blocked", "%s", gate.blocked ? "yes" : "no");
    cli::printKv("gga_blocked", "%" PRIu32, gate.ggaBlocked);
    cli::printKv("gate_trans", "%" PRIu32, gate.gateTrans);
}

/**
 * @brief 解析 `gnss gate [on|off] [min_sats <n>]` 写命令参数
 * @param args: 命令行参数视图（长度 > 1）
 * @param[out] setEnabled: 是否修改开关
 * @param[out] enabled: 目标开关状态
 * @param[out] setMinSats: 是否修改最低卫星数
 * @param[out] minSats: 目标最低卫星数
 * @retval true 参数合法
 * @retval false 参数非法，已输出 ERR
 * @note 仅 console REPL 任务，非 ISR。
 */
bool parseGnssGateArgs(std::span<char *const> args, bool &setEnabled, bool &enabled,
                       bool &setMinSats, uint8_t &minSats) noexcept
{
    for (size_t i = 1U; i < args.size(); ++i) {
        const std::string_view tok{(args[i] != nullptr) ? args[i] : ""};
        if ((tok == "on") || (tok == "off")) {
            if (setEnabled) {
                static_cast<void>(cli::fail("usage: gnss gate [on|off] [min_sats <n>]"));
                return false;
            }
            setEnabled = true;
            enabled = (tok == "on");
        } else if (tok == "min_sats") {
            if (setMinSats || ((i + 1U) >= args.size()) || (args[i + 1U] == nullptr)) {
                static_cast<void>(cli::fail("usage: gnss gate [on|off] [min_sats <n>]"));
                return false;
            }
            ++i;
            if (!parseGgaGateMinSats(args[i], minSats)) {
                static_cast<void>(cli::fail("min_sats must be 0..40"));
                return false;
            }
            setMinSats = true;
        } else {
            static_cast<void>(cli::fail("usage: gnss gate [on|off] [min_sats <n>]"));
            return false;
        }
    }
    return true;
}

/**
 * @brief 经 settings::Service 写入单个 GGA 门控键并按既有文本报故障
 * @param key: 设置键名
 * @param val: 文本值
 * @retval true 设置成功
 * @retval false 失败，已输出 ERR
 * @note 仅 console REPL 任务，可阻塞等待结果，非 ISR。
 */
bool applyGnssGateSetting(std::string_view key, std::string_view val) noexcept
{
    fw::CommandResult res{};
    settings::Error err = settings::Error::kOk;
    if (submitSetting(key, val, false, kCommandTimeoutMs, res, err)) {
        return true;
    }
    if (err == settings::Error::kTimeout) {
        static_cast<void>(cli::fail("no response"));
    } else if (err == settings::Error::kUnsupported) {
        static_cast<void>(cli::fail("gnss not running"));
    } else if (res.status != fw::Result::kOk) {
        static_cast<void>(reportGnssResult(res));
    } else {
        static_cast<void>(cli::fail("%s", settingsErrorText(err)));
    }
    return false;
}

/**
 * @brief `gnss gate [on|off] [min_sats <n>]`：查询或配置 GGA 质量门控
 * @param argc: 参数个数（1 表示仅查询）
 * @param argv: 参数向量
 * @retval 0 成功
 * @retval cli::kCmdFail 参数非法、权限不足或模块执行失败
 * @note 仅 console REPL 任务；写操作经 settings::Service 投递到 kIo 并落盘。
 */
int cmdGnssGate(void * /*ctx*/, int argc, char **argv) noexcept
{
    const std::span<char *const> args{(argv != nullptr) ? argv : nullptr,
                                      ((argv != nullptr) && (argc > 0)) ? static_cast<size_t>(argc)
                                                                        : 0U};
    if (args.size() <= 1U) {
        printGgaGateStatus();
        return 0;
    }
    if (!consoleHasAdminPrivilege()) {
        return cli::fail("read-only in production");
    }
    bool setEnabled = false;
    bool enabled = false;
    bool setMinSats = false;
    uint8_t minSats = 0U;
    if (!parseGnssGateArgs(args, setEnabled, enabled, setMinSats, minSats)) {
        return cli::kCmdFail;
    }
    if (appContext().ioExecutor == nullptr) {
        return cli::fail("gnss not running");
    }
    const uint8_t prevMinSats = appContext().data.ggaGateStatus.read().minSats;
    if (setMinSats) {
        std::array<char, kSettingValueBufBytes> valBuf{};
        const int len =
            std::snprintf(valBuf.data(), valBuf.size(), "%u", static_cast<unsigned>(minSats));
        if ((len <= 0) || (static_cast<size_t>(len) >= valBuf.size()) ||
            !applyGnssGateSetting("gnss.gga_gate.min_sats",
                                  std::string_view{valBuf.data(), static_cast<size_t>(len)})) {
            return cli::kCmdFail;
        }
    }
    if (setEnabled && !applyGnssGateSetting("gnss.gga_gate.enabled", enabled ? "1" : "0")) {
        if (setMinSats && (prevMinSats != minSats)) {
            std::array<char, kSettingValueBufBytes> rollbackBuf{};
            const int rlen = std::snprintf(rollbackBuf.data(), rollbackBuf.size(), "%u",
                                           static_cast<unsigned>(prevMinSats));
            if ((rlen > 0) && (static_cast<size_t>(rlen) < rollbackBuf.size())) {
                fw::CommandResult rollbackRes{};
                settings::Error rollbackErr = settings::Error::kOk;
                static_cast<void>(
                    submitSetting("gnss.gga_gate.min_sats",
                                  std::string_view{rollbackBuf.data(), static_cast<size_t>(rlen)},
                                  false, kCommandTimeoutMs, rollbackRes, rollbackErr));
            }
        }
        return cli::kCmdFail;
    }
    printGgaGateStatus();
    return 0;
}

// clang-format off
constexpr std::array<cli::Verb, 15U> kGnssVerbs{{
    {"status", nullptr, "GNSS status, stats and pipe", &cmdGnssStatus},
    {"fix", nullptr, "latest position/quality fix", &cmdGnssFix},
    {"sats", nullptr, "visible satellites table", &cmdGnssSats},
    {"probe", nullptr, "re-probe without power cycle", &cmdGnssProbe},
    {"reset", nullptr, "power cycle and re-probe", &cmdGnssReset},
    {"rate", "<hz>", "set receiver positioning rate (Hz)", &cmdGnssRate},
    {"out", "[show|defaults|rtcm|<name> <seconds|0|default>]", "set/show receiver & base RTCM output rates", &cmdGnssOut},
    {"gate", "[on|off] [min_sats <n>]", "show or configure GGA quality gate", &cmdGnssGate},
    {"mode", "[rover|base|smartbase]", "show or switch work mode", &detail::cmdGnssMode},
    {"base", "[survey|fixed]", "show or configure base station parameters", &detail::cmdGnssBase},
    {"config", nullptr, "read back receiver config", &cmdGnssConfig},
    {"baud", "<bps>", "change connected port and ESP32 UART together, store in ESP32 NVS", &detail::cmdGnssBaud},
    {"save", nullptr, "manually persist the current receiver configuration", &detail::cmdGnssSave},
    {"freset", "yes", "reset receiver and GNSS settings", &detail::cmdGnssFactoryReset},
    {"send", "<text>", "configure other COM ports, then gnss save; use gnss baud for the connected port", &cmdGnssSend},
}};
// clang-format on

/**
 * @brief 分派 GNSS 子命令
 * @param argc: 命令参数个数（含动词）
 * @param argv: 命令参数数组
 * @retval 0 命令成功
 * @retval 非零 参数、状态、提交或执行失败，已输出 ERR
 * @note 仅 console REPL 任务；可等待输出或执行器，非 ISR。
 * @note 命令表项：签名由 cli::Cmd 的处理器类型固定；缺省动词 "status" 在此注入。
 */
int cmdGnss(void *ctx, int argc, char **argv) noexcept
{
    return cli::dispatch(kGnssVerbs, ctx, argc, argv, "status");
}

constexpr std::array<cli::Cmd, 1U> kGnssCmds{{
    {
        .name = "gnss",
        .help = "GNSS receiver control and telemetry",
        .hint = "[status|fix|sats|probe|reset|rate|out|config|send]",
        .handler = &cmdGnss,
        .ctx = nullptr,
    },
}};

} // namespace

std::span<const cli::Cmd> gnssCmds() noexcept
{
    return kGnssCmds;
}

std::span<const cli::Verb> gnssVerbs() noexcept
{
    return kGnssVerbs;
}

} // namespace app
