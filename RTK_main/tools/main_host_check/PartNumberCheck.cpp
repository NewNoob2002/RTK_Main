// 主机测试 ADR-0032 PN 解析、硬件比对与统一组件状态规则。
// 单线程测试进程，无平台硬件、非 ISR。
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "board/BoardProfile.hpp"
#include "board/HardwareReport.hpp"
#include "board/PartNumber.hpp"
#include "board/products/TestBoard.hpp"

namespace {

using app::board::BoardId;
using app::board::BuildOptions;
using app::board::byId;
using app::board::ComponentState;
using app::board::componentStateName;
using app::board::evaluate;
using app::board::HardwareReport;
using app::board::hasFlag;
using app::board::needsWarning;
using app::board::Observed;
using app::board::PnFlag;
using app::board::Presence;
using app::board::Profile;
using app::board::pn::kFieldBytes;
using app::board::pn::parse;
using app::board::pn::ParseState;
using app::board::pn::PartNumber;

int s_failures = 0;

/**
 * @brief 累计并打印失败表达式
 * @param ok: 检查结果
 * @param expression: 失败时打印的文字
 * @note 单线程测试，非 ISR。
 */
void expect(bool ok, const char *expression) noexcept
{
    if (!ok) {
        std::printf("FAIL %s\n", expression);
        ++s_failures;
    }
}

#define EXPECT(condition) expect((condition), #condition)

/**
 * @brief 将字符串装入 16 B 定长 PN 缓冲，不足补 0
 * @param text: 原始 ASCII 文本（最长 16 B）
 * @retval 补 0 后的定长字段
 * @note 单线程测试，非 ISR。
 */
std::array<uint8_t, kFieldBytes> makeField(std::string_view text) noexcept
{
    std::array<uint8_t, kFieldBytes> field{};
    const size_t n = text.size() < kFieldBytes ? text.size() : kFieldBytes;
    for (size_t i = 0U; i < n; ++i) {
        field[i] = static_cast<uint8_t>(text[i]);
    }
    return field;
}

/**
 * @brief 解析 ASCII 字符串形式的 PN
 * @param text: 原始 PN 文本
 * @retval 解析结果
 * @note 单线程测试，非 ISR。
 */
PartNumber parseText(std::string_view text) noexcept
{
    const auto field = makeField(text);
    return parse(field);
}

/**
 * @brief 验证 PN 解析：空、12 位、14 位、含字母、末尾非 0、全 0xFF、示例 1221160211131
 * @note 单线程测试，非 ISR。
 */
void checkParse() noexcept
{
    // 空：全 0 与首字节为 0（后跟非 0 也按空处理）。
    EXPECT(parse(std::array<uint8_t, kFieldBytes>{}) == PartNumber{.state = ParseState::kEmpty});
    {
        std::array<uint8_t, kFieldBytes> headZero{};
        headZero[1U] = static_cast<uint8_t>('1');
        EXPECT(parse(headZero) == PartNumber{.state = ParseState::kEmpty});
    }

    // 格式错误：12 位、14 位、含字母、末尾非 0、全 0xFF。
    EXPECT(parseText("122116021113") == PartNumber{.state = ParseState::kMalformed});
    EXPECT(parseText("12211602111310") == PartNumber{.state = ParseState::kMalformed});
    EXPECT(parseText("122116021113A") == PartNumber{.state = ParseState::kMalformed});
    {
        auto tailDirty = makeField("1221160211131");
        tailDirty[15U] = 1U;
        EXPECT(parse(tailDirty) == PartNumber{.state = ParseState::kMalformed});
    }
    {
        std::array<uint8_t, kFieldBytes> allFf{};
        allFf.fill(0xFFU);
        EXPECT(parse(allFf) == PartNumber{.state = ParseState::kMalformed});
    }

    // 合法示例：1221160211131。
    const PartNumber expected{
        .state = ParseState::kValid,
        .category = 12U,
        .series = 21U,
        .gnssBoard = 16U,
        .mainModel = 2U,
        .tilt = 1U,
        .radio = 1U,
        .cellular = 1U,
        .comm = 3U,
        .display = 1U,
    };
    EXPECT(parseText("1221160211131") == expected);
}

/**
 * @brief 验证 componentStateName、空与格式错误报告行为
 * @param p2: P2 板级配置
 * @param e1: E1 板级配置
 * @note 单线程测试，非 ISR。
 */
void checkNamesAndInvalidReports(const Profile &p2, const Profile &e1) noexcept
{
    EXPECT(std::strcmp(componentStateName(ComponentState::kNotBuilt), "not_built") == 0);
    EXPECT(std::strcmp(componentStateName(ComponentState::kNotInstalled), "not_installed") == 0);
    EXPECT(std::strcmp(componentStateName(ComponentState::kFault), "fault") == 0);
    EXPECT(std::strcmp(componentStateName(ComponentState::kRunning), "running") == 0);
    constexpr uint8_t kOutOfRangeState = 99U;
    EXPECT(std::strcmp(componentStateName(static_cast<ComponentState>(kOutOfRangeState)),
                       "unknown") == 0);

    // PN 为空：只置 kReported | kEmpty，不告警；电台/倾斜按板型特性位判定。
    const HardwareReport emptyP2 =
        evaluate(PartNumber{.state = ParseState::kEmpty}, p2, Observed{});
    EXPECT(hasFlag(emptyP2, PnFlag::kReported));
    EXPECT(hasFlag(emptyP2, PnFlag::kEmpty));
    EXPECT(emptyP2.flags ==
           (static_cast<uint8_t>(PnFlag::kReported) | static_cast<uint8_t>(PnFlag::kEmpty)));
    EXPECT(!needsWarning(emptyP2));
    EXPECT(emptyP2.radio == ComponentState::kNotInstalled);
    EXPECT(emptyP2.tilt == ComponentState::kNotBuilt);

    const HardwareReport emptyE1 =
        evaluate(PartNumber{.state = ParseState::kEmpty}, e1, Observed{});
    EXPECT(emptyE1.radio == ComponentState::kNotBuilt);
    EXPECT(emptyE1.tilt == ComponentState::kNotInstalled);

    // PN 格式错误：只置 kReported | kMalformed，告警。
    const HardwareReport badP2 =
        evaluate(PartNumber{.state = ParseState::kMalformed}, p2, Observed{});
    EXPECT(badP2.flags ==
           (static_cast<uint8_t>(PnFlag::kReported) | static_cast<uint8_t>(PnFlag::kMalformed)));
    EXPECT(needsWarning(badP2));
    EXPECT(badP2.radio == ComponentState::kNotInstalled);
    EXPECT(badP2.tilt == ComponentState::kNotBuilt);
}

/**
 * @brief 验证主型号比对规则（正例与反例）
 * @param p2: P2 板级配置
 * @param e1: E1 板级配置
 * @note 单线程测试，非 ISR。
 */
void checkProductRule(const Profile &p2, const Profile &e1) noexcept
{
    const PartNumber p2Match = parseText("1221160300112");
    const PartNumber p2Bad = parseText("1221160200112");
    const PartNumber e1Match7 = parseText("1221160700010");
    const PartNumber e1Match8 = parseText("1221160800010");
    const PartNumber e1Bad = parseText("1221160300010");
    const Observed p2Obs{.gnssModel = gnss::Model::kUm980,
                         .cellular = Presence::kPresent,
                         .oled = Presence::kPresent};
    const Observed e1Obs{.gnssModel = gnss::Model::kUm980};

    const HardwareReport rP2Ok = evaluate(p2Match, p2, p2Obs);
    EXPECT(!hasFlag(rP2Ok, PnFlag::kProductMismatch));
    EXPECT(!needsWarning(rP2Ok));
    EXPECT(rP2Ok.flags == static_cast<uint8_t>(PnFlag::kReported));

    EXPECT(hasFlag(evaluate(p2Bad, p2, p2Obs), PnFlag::kProductMismatch));
    EXPECT(needsWarning(evaluate(p2Bad, p2, p2Obs)));
    EXPECT(!hasFlag(evaluate(e1Match7, e1, e1Obs), PnFlag::kProductMismatch));
    EXPECT(!hasFlag(evaluate(e1Match8, e1, e1Obs), PnFlag::kProductMismatch));
    EXPECT(hasFlag(evaluate(e1Bad, e1, e1Obs), PnFlag::kProductMismatch));

    // 板型未知时不比对主型号。
    const Profile unknown{};
    EXPECT(!hasFlag(evaluate(p2Bad, unknown, Observed{}), PnFlag::kProductMismatch));
}

/**
 * @brief 验证 GNSS 代码映射、已知无驱动代码（14/20）与未定义代码
 * @param p2: P2 板级配置
 * @note 单线程测试，非 ISR。
 */
void checkGnssRule(const Profile &p2) noexcept
{
    struct GnssCase {
        const char *pn;
        gnss::Model model;
    };
    constexpr std::array<GnssCase, 6U> kCases{{
        {"1221130300112", gnss::Model::kK803},
        {"1221150300112", gnss::Model::kZedF9p},
        {"1221160300112", gnss::Model::kUm980},
        {"1221170300112", gnss::Model::kUm982},
        {"1221180300112", gnss::Model::kUm981},
        {"1221190300112", gnss::Model::kCm680},
    }};
    for (const GnssCase &tc : kCases) {
        const PartNumber part = parseText(tc.pn);
        const gnss::Model other =
            tc.model == gnss::Model::kUm980 ? gnss::Model::kK803 : gnss::Model::kUm980;
        const HardwareReport ok = evaluate(part, p2, Observed{.gnssModel = tc.model});
        EXPECT(!hasFlag(ok, PnFlag::kGnssMismatch));
        EXPECT(!hasFlag(ok, PnFlag::kUnsupported));

        const HardwareReport unk = evaluate(part, p2, Observed{.gnssModel = gnss::Model::kUnknown});
        EXPECT(!hasFlag(unk, PnFlag::kGnssMismatch));

        const HardwareReport bad = evaluate(part, p2, Observed{.gnssModel = other});
        EXPECT(hasFlag(bad, PnFlag::kGnssMismatch));
        EXPECT(!hasFlag(bad, PnFlag::kUnsupported));
    }

    // 14（K823）与 20（UM960）：不比对，也不置 kUnsupported。
    const HardwareReport k823 =
        evaluate(parseText("1221140300112"), p2, Observed{.gnssModel = gnss::Model::kUm980});
    EXPECT(!hasFlag(k823, PnFlag::kGnssMismatch));
    EXPECT(!hasFlag(k823, PnFlag::kUnsupported));

    const HardwareReport um960 =
        evaluate(parseText("1221200300112"), p2, Observed{.gnssModel = gnss::Model::kK803});
    EXPECT(!hasFlag(um960, PnFlag::kGnssMismatch));
    EXPECT(!hasFlag(um960, PnFlag::kUnsupported));

    // 未定义代码：置 kUnsupported，不置 kGnssMismatch。
    const HardwareReport undef =
        evaluate(parseText("1221990300112"), p2, Observed{.gnssModel = gnss::Model::kUm980});
    EXPECT(!hasFlag(undef, PnFlag::kGnssMismatch));
    EXPECT(hasFlag(undef, PnFlag::kUnsupported));
}

/**
 * @brief 验证 4G、OLED 与不支持选配位的比对规则（正例与反例）
 * @param p2: P2 板级配置
 * @param e1: E1 板级配置
 * @note 单线程测试，非 ISR。
 */
void checkPeripheralAndUnsupportedRules(const Profile &p2, const Profile &e1) noexcept
{
    // 4G：PN=1 在 E1 不支持 -> 置位；PN=1 在 P2 支持 -> 不置位。
    EXPECT(
        hasFlag(evaluate(parseText("1221160700110"), e1, Observed{}), PnFlag::kCellularMismatch));
    EXPECT(
        !hasFlag(evaluate(parseText("1221160300112"), p2, Observed{}), PnFlag::kCellularMismatch));
    // PN=0 或 2 观测到实物 -> 置位；未观测到 -> 不置位。
    EXPECT(
        hasFlag(evaluate(parseText("1221160300012"), p2, Observed{.cellular = Presence::kPresent}),
                PnFlag::kCellularMismatch));
    EXPECT(
        !hasFlag(evaluate(parseText("1221160300012"), p2, Observed{.cellular = Presence::kAbsent}),
                 PnFlag::kCellularMismatch));
    EXPECT(
        hasFlag(evaluate(parseText("1221160300212"), p2, Observed{.cellular = Presence::kPresent}),
                PnFlag::kCellularMismatch));
    EXPECT(
        !hasFlag(evaluate(parseText("1221160300212"), p2, Observed{.cellular = Presence::kAbsent}),
                 PnFlag::kCellularMismatch));

    // 未定义代码同样不等于“已装 EC600”，观测到实物即不符。
    EXPECT(
        hasFlag(evaluate(parseText("1221160300912"), p2, Observed{.cellular = Presence::kPresent}),
                PnFlag::kCellularMismatch));

    // 显示：PN=2 在 E1 不支持 -> 置位；PN=2 在 P2 支持 -> 不置位。
    EXPECT(hasFlag(evaluate(parseText("1221160700012"), e1, Observed{}), PnFlag::kDisplayMismatch));
    EXPECT(
        !hasFlag(evaluate(parseText("1221160300112"), p2, Observed{}), PnFlag::kDisplayMismatch));
    // PN!=2 观测到 OLED -> 置位；未观测到 -> 不置位。
    EXPECT(hasFlag(evaluate(parseText("1221160300111"), p2, Observed{.oled = Presence::kPresent}),
                   PnFlag::kDisplayMismatch));
    EXPECT(!hasFlag(evaluate(parseText("1221160300111"), p2, Observed{.oled = Presence::kAbsent}),
                    PnFlag::kDisplayMismatch));

    // kUnsupported：倾斜/电台非 0、4G > 1、显示 > 2。
    EXPECT(hasFlag(evaluate(parseText("1221160310112"), p2, Observed{}), PnFlag::kUnsupported));
    EXPECT(hasFlag(evaluate(parseText("1221160301112"), p2, Observed{}), PnFlag::kUnsupported));
    EXPECT(hasFlag(evaluate(parseText("1221160300212"), p2, Observed{}), PnFlag::kUnsupported));
    EXPECT(hasFlag(evaluate(parseText("1221160300113"), p2, Observed{}), PnFlag::kUnsupported));
    EXPECT(!hasFlag(evaluate(parseText("1221160300112"), p2, Observed{}), PnFlag::kUnsupported));
}

/**
 * @brief 验证 4G、OLED、电台、倾斜组件状态优先级规则
 * @param p2: P2 板级配置
 * @param e1: E1 板级配置
 * @note 单线程测试，非 ISR。
 */
void checkComponentStates(const Profile &p2, const Profile &e1) noexcept
{
    // 4G 优先级：PN 合法且 >=2 且未观测 -> kNotBuilt（即便板型不支持 4G 也优先）。
    EXPECT(evaluate(parseText("1221160700210"), e1, Observed{.cellular = Presence::kAbsent})
               .cellular == ComponentState::kNotBuilt);
    EXPECT(evaluate(parseText("1221160300212"), p2, Observed{.cellular = Presence::kUnknown})
               .cellular == ComponentState::kNotBuilt);
    // PN=2 但实物 kPresent -> kRunning（在 P2 上）。
    EXPECT(evaluate(parseText("1221160300212"), p2, Observed{.cellular = Presence::kPresent})
               .cellular == ComponentState::kRunning);
    // 板型不支持（且非 PN>=2）-> kNotInstalled。
    EXPECT(evaluate(parseText("1221160700110"), e1, Observed{.cellular = Presence::kPresent})
               .cellular == ComponentState::kNotInstalled);
    // 板型支持且 kPresent -> kRunning（即便 PN=0）。
    EXPECT(evaluate(parseText("1221160300012"), p2, Observed{.cellular = Presence::kPresent})
               .cellular == ComponentState::kRunning);
    // PN 合法且标明未装（0）且未 kPresent -> kNotInstalled（即便 kAbsent）。
    EXPECT(evaluate(parseText("1221160300012"), p2, Observed{.cellular = Presence::kAbsent})
               .cellular == ComponentState::kNotInstalled);
    // 应装而 kAbsent -> kFault；kUnknown -> kRunning。
    EXPECT(evaluate(parseText("1221160300112"), p2, Observed{.cellular = Presence::kAbsent})
               .cellular == ComponentState::kFault);
    EXPECT(evaluate(parseText("1221160300112"), p2, Observed{.cellular = Presence::kUnknown})
               .cellular == ComponentState::kRunning);

    // OLED 优先级：无 kNotBuilt；板型不支持 -> kNotInstalled。
    EXPECT(evaluate(parseText("1221160700012"), e1, Observed{.oled = Presence::kPresent}).oled ==
           ComponentState::kNotInstalled);
    // 板型支持且 kPresent -> kRunning（即便 PN!=2）。
    EXPECT(evaluate(parseText("1221160300111"), p2, Observed{.oled = Presence::kPresent}).oled ==
           ComponentState::kRunning);
    // PN 合法且显示位非 2（0/1/3）且未 kPresent -> kNotInstalled。
    EXPECT(evaluate(parseText("1221160300110"), p2, Observed{.oled = Presence::kAbsent}).oled ==
           ComponentState::kNotInstalled);
    EXPECT(evaluate(parseText("1221160300111"), p2, Observed{.oled = Presence::kAbsent}).oled ==
           ComponentState::kNotInstalled);
    EXPECT(evaluate(parseText("1221160300113"), p2, Observed{.oled = Presence::kAbsent}).oled ==
           ComponentState::kNotInstalled);
    // PN 显示位为 2 且 kAbsent -> kFault；kUnknown -> kRunning。
    EXPECT(evaluate(parseText("1221160300112"), p2, Observed{.oled = Presence::kAbsent}).oled ==
           ComponentState::kFault);
    EXPECT(evaluate(parseText("1221160300112"), p2, Observed{.oled = Presence::kUnknown}).oled ==
           ComponentState::kRunning);

    // 电台与倾斜（PN 合法）：0 -> kNotInstalled，非 0 -> kNotBuilt。
    const HardwareReport optZero = evaluate(parseText("1221160300112"), p2, Observed{});
    EXPECT(optZero.radio == ComponentState::kNotInstalled);
    EXPECT(optZero.tilt == ComponentState::kNotInstalled);
    const HardwareReport optNonZero = evaluate(parseText("1221160312112"), p2, Observed{});
    EXPECT(optNonZero.radio == ComponentState::kNotBuilt);
    EXPECT(optNonZero.tilt == ComponentState::kNotBuilt);
}

/**
 * @brief 验证编译期关闭 4G / OLED 时组件状态上报 kNotBuilt，PN 标明已装时置 kUnsupported
 * @param p2: P2 板级配置
 * @param e1: E1 板级配置
 * @note 单线程测试，非 ISR。
 */
void checkNotBuiltOptions(const Profile &p2, const Profile &e1) noexcept
{
    constexpr BuildOptions kNoCell{.cellular = false, .oled = true};
    constexpr BuildOptions kNoOled{.cellular = true, .oled = false};
    constexpr BuildOptions kNeither{.cellular = false, .oled = false};

    const Observed allPresent{.gnssModel = gnss::Model::kUm980,
                              .cellular = Presence::kPresent,
                              .oled = Presence::kPresent};

    // 4G 未编入：空/畸形/未装/已装 PN 均报 kNotBuilt；PN 标明已装(1) 时置 kUnsupported，未装(0) 不置。
    const HardwareReport noCellEmpty =
        evaluate(PartNumber{.state = ParseState::kEmpty}, p2, Observed{}, kNoCell);
    EXPECT(noCellEmpty.cellular == ComponentState::kNotBuilt);
    EXPECT(!hasFlag(noCellEmpty, PnFlag::kUnsupported));
    EXPECT(!needsWarning(noCellEmpty));

    const HardwareReport noCellP2Installed =
        evaluate(parseText("1221160300112"), p2, allPresent, kNoCell);
    EXPECT(noCellP2Installed.cellular == ComponentState::kNotBuilt);
    EXPECT(noCellP2Installed.oled == ComponentState::kRunning);
    EXPECT(hasFlag(noCellP2Installed, PnFlag::kUnsupported));
    EXPECT(!hasFlag(noCellP2Installed, PnFlag::kCellularMismatch));
    EXPECT(needsWarning(noCellP2Installed));

    const HardwareReport noCellP2Absent =
        evaluate(parseText("1221160300012"), p2, Observed{.oled = Presence::kPresent}, kNoCell);
    EXPECT(noCellP2Absent.cellular == ComponentState::kNotBuilt);
    EXPECT(!hasFlag(noCellP2Absent, PnFlag::kUnsupported));
    EXPECT(!needsWarning(noCellP2Absent));

    const HardwareReport noCellE1Absent =
        evaluate(parseText("1221160700010"), e1, Observed{}, kNoCell);
    EXPECT(noCellE1Absent.cellular == ComponentState::kNotBuilt);
    EXPECT(!hasFlag(noCellE1Absent, PnFlag::kUnsupported));

    // OLED 未编入：空/未装/LED/OLED PN 均报 kNotBuilt；PN 标明 OLED(2) 时置 kUnsupported，0/1 不置。
    const HardwareReport noOledEmpty =
        evaluate(PartNumber{.state = ParseState::kEmpty}, p2, Observed{}, kNoOled);
    EXPECT(noOledEmpty.oled == ComponentState::kNotBuilt);
    EXPECT(!hasFlag(noOledEmpty, PnFlag::kUnsupported));

    const HardwareReport noOledP2Installed =
        evaluate(parseText("1221160300112"), p2, allPresent, kNoOled);
    EXPECT(noOledP2Installed.oled == ComponentState::kNotBuilt);
    EXPECT(noOledP2Installed.cellular == ComponentState::kRunning);
    EXPECT(hasFlag(noOledP2Installed, PnFlag::kUnsupported));
    EXPECT(!hasFlag(noOledP2Installed, PnFlag::kDisplayMismatch));
    EXPECT(needsWarning(noOledP2Installed));

    const HardwareReport noOledP2Led =
        evaluate(parseText("1221160300111"), p2, Observed{.cellular = Presence::kPresent}, kNoOled);
    EXPECT(noOledP2Led.oled == ComponentState::kNotBuilt);
    EXPECT(!hasFlag(noOledP2Led, PnFlag::kUnsupported));
    EXPECT(!needsWarning(noOledP2Led));

    // 4G 与 OLED 均未编入：两项均 kNotBuilt，PN 均标未装时不告警。
    const HardwareReport neitherNone =
        evaluate(parseText("1221160700010"), e1, Observed{}, kNeither);
    EXPECT(neitherNone.cellular == ComponentState::kNotBuilt);
    EXPECT(neitherNone.oled == ComponentState::kNotBuilt);
    EXPECT(!hasFlag(neitherNone, PnFlag::kUnsupported));
    EXPECT(!needsWarning(neitherNone));

    const HardwareReport neitherInstalled =
        evaluate(parseText("1221160300112"), p2, Observed{}, kNeither);
    EXPECT(neitherInstalled.cellular == ComponentState::kNotBuilt);
    EXPECT(neitherInstalled.oled == ComponentState::kNotBuilt);
    EXPECT(hasFlag(neitherInstalled, PnFlag::kUnsupported));
}

} // namespace

/**
 * @brief 运行 PN 解析与硬件报告规则测试
 * @retval EXIT_SUCCESS 用例全通过
 * @retval EXIT_FAILURE 存在失败用例
 * @note 单线程主机测试，非 ISR。
 */
int main()
{
    const auto testBoard =
        evaluate(parseText("0000000000000"), app::board::products::kTestBoard, Observed{});
    EXPECT(!needsWarning(testBoard));
    EXPECT(testBoard.cellular == ComponentState::kNotInstalled);
    EXPECT(testBoard.oled == ComponentState::kNotInstalled);
    const Profile *p2 = byId(BoardId::kP2V141);
    const Profile *e1 = byId(BoardId::kE1DevKit);
    EXPECT(p2 != nullptr && e1 != nullptr);
    if (p2 != nullptr && e1 != nullptr) {
        checkParse();
        checkNamesAndInvalidReports(*p2, *e1);
        checkProductRule(*p2, *e1);
        checkGnssRule(*p2);
        checkPeripheralAndUnsupportedRules(*p2, *e1);
        checkComponentStates(*p2, *e1);
        checkNotBuiltOptions(*p2, *e1);
    }
    return s_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
