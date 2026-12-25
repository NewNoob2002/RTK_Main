// 主机测试 ADR-0032 产品族注册表、按 PN 主型号选 Profile、DEV/PRODUCTION 档位门控、
// 各族编译期资源限制与新族启动步骤顺序。单线程测试进程，无平台硬件、非 ISR。
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "app/BootSteps.hpp"
#include "board/BoardProfile.hpp"
#include "board/PartNumber.hpp"
#include "board/ResourceCheck.hpp"
#include "board/products/P2V141.hpp"
#include "board/products/S20.hpp"
#include "board/products/TestBoard.hpp"

namespace {

using namespace app::board;

int s_failures = 0;

/**
 * @brief 累计并打印失败表达式
 * @param ok: 检查结果
 * @param expression: 失败时打印的文字
 * @note 单线程测试，非 ISR。
 */
void check(bool ok, const char *expression) noexcept
{
    if (!ok) {
        std::printf("FAIL %s\n", expression);
        ++s_failures;
    }
}

#define CHECK(condition) check((condition), #condition)

/**
 * @brief 将 ASCII 文本拷贝到 16 B 定长 PN 字段（不足补 0）
 * @param text: 原始 PN 字符串
 * @retval 定长 16 B PN 缓冲
 * @note 单线程测试辅助函数，非 ISR。
 */
[[nodiscard]] std::array<uint8_t, pn::kFieldBytes> makePnField(std::string_view text) noexcept
{
    std::array<uint8_t, pn::kFieldBytes> field{};
    const size_t count = text.size() < field.size() ? text.size() : field.size();
    for (size_t i = 0U; i < count; ++i) {
        field[i] = static_cast<uint8_t>(text[i]);
    }
    return field;
}

/**
 * @brief 核对三个产品族的编译期资源限制定义与典型冲突判定
 * @note 单线程测试，非 ISR。
 */
void checkFamilyLimits() noexcept
{
    constexpr auto kP2Limits = resource::familyLimits(ProductFamily::kP24m);
    constexpr auto kEsp4mLimits = resource::familyLimits(ProductFamily::kEsp324m);
    constexpr auto kEsp8mLimits = resource::familyLimits(ProductFamily::kEsp328m);

    static_assert(kP2Limits.package == resource::ChipPackage::kD0wd && !kP2Limits.psram);
    static_assert(kEsp4mLimits.package == resource::ChipPackage::kU4wdh && !kEsp4mLimits.psram);
    static_assert(kEsp8mLimits.package == resource::ChipPackage::kD0wd && kEsp8mLimits.psram);

    // P2 在 p2-4m 下合法，但在 esp32-4m（U4WDH Flash 占 GPIO16/17）与 esp32-8m（PSRAM 占 GPIO16/17）下冲突。
    static_assert(resource::check(products::kP2V141, kP2Limits).issue == resource::Issue::kNone);
    static_assert(resource::check(products::kP2V141, kEsp4mLimits).issue ==
                  resource::Issue::kPinFlash);
    static_assert(resource::check(products::kP2V141, kEsp8mLimits).issue ==
                  resource::Issue::kPinPsram);

    // S20 的 GNSS 用 GPIO9/10：U4WDH 可用，D0WD 上是 Flash 引脚，因此只能属于 esp32-4m。
    static_assert(resource::accepted<resource::check(products::kS20, kEsp4mLimits)>());
    static_assert(resource::check(products::kS20, kP2Limits).issue == resource::Issue::kPinFlash);

    // 无外设测试板在所有产品族限制下均无冲突。
    static_assert(resource::accepted<resource::check(products::kTestBoard, kP2Limits)>());
    static_assert(resource::accepted<resource::check(products::kTestBoard, kEsp4mLimits)>());
    static_assert(resource::accepted<resource::check(products::kTestBoard, kEsp8mLimits)>());

    CHECK(resource::familyLimits(kProductFamily).package ==
          (kProductFamily == ProductFamily::kEsp324m ? resource::ChipPackage::kU4wdh
                                                     : resource::ChipPackage::kD0wd));
    CHECK(resource::familyLimits(kProductFamily).psram ==
          (kProductFamily == ProductFamily::kEsp328m));
}

/**
 * @brief 验证无效与未登记的 PN 返回 nullptr，已登记主型号只在所属产品族匹配
 * @note 单线程测试，非 ISR。
 */
void checkInvalidAndUnknownPn() noexcept
{
    const auto emptyPn = pn::parse(makePnField(""));
    const auto badPn = pn::parse(makePnField("12345"));
    const auto p2Pn = pn::parse(makePnField("1221160300132"));
    const auto s20Pn = pn::parse(makePnField("1121170900050"));
    const auto unknownModelPn = pn::parse(makePnField("1121179900000"));

    CHECK(emptyPn.state == pn::ParseState::kEmpty);
    CHECK(badPn.state == pn::ParseState::kMalformed);
    CHECK(matchByPn(emptyPn, true) == nullptr);
    CHECK(matchByPn(emptyPn, false) == nullptr);
    CHECK(matchByPn(badPn, true) == nullptr);
    CHECK(matchByPn(badPn, false) == nullptr);
    // 主型号 03 只在 p2-4m 登记，量产档同样接受；其他族拒绝，避免驱动冲突引脚。
    const Profile *p2 = kProductFamily == ProductFamily::kP24m ? byId(BoardId::kP2V141) : nullptr;
    CHECK(matchByPn(p2Pn, true) == p2);
    CHECK(matchByPn(p2Pn, false) == p2);
    // 主型号 09 只在 esp32-4m 登记；其他族的 GPIO9/10 是 Flash 引脚，必须拒绝。
    const Profile *s20 = kProductFamily == ProductFamily::kEsp324m ? byId(BoardId::kS20) : nullptr;
    CHECK(matchByPn(s20Pn, true) == s20);
    CHECK(matchByPn(s20Pn, false) == s20);
    CHECK(matchByPn(unknownModelPn, true) == nullptr);
}

/**
 * @brief 验证当前产品族的注册表与主型号 00 的 DEV/PRODUCTION 档位门控
 * @note 单线程测试，非 ISR。
 */
void checkRegistryAndTestBoard() noexcept
{
    const auto testBoardPn = pn::parse(makePnField("0000000000000"));
    CHECK(testBoardPn.state == pn::ParseState::kValid &&
          testBoardPn.mainModel == pn::main_model::kTestBoard);

    const auto all = profiles();
    if constexpr (kProductFamily == ProductFamily::kP24m) {
        CHECK(all.size() == 1U);
        CHECK(byId(BoardId::kP2V141) != nullptr);
        CHECK(byId(BoardId::kTestBoard) == nullptr);
        // P2 族只登记主型号 03，测试板 00 不匹配。
        CHECK(matchByPn(testBoardPn, true) == nullptr);
        CHECK(matchByPn(testBoardPn) == nullptr);
    } else if constexpr (kProductFamily == ProductFamily::kEsp324m) {
        CHECK(all.size() == 1U);
        const Profile *s20 = byId(BoardId::kS20);
        CHECK(s20 != nullptr);
        if (s20 != nullptr) {
            CHECK(s20->gnss.uart == 2 && s20->gnss.rxGpio == 9 && s20->gnss.txGpio == 10);
            CHECK(s20->gnss.receiverPort == 2U && s20->gnss.powerGpio == -1);
            CHECK(s20->can.txGpio == 22 && s20->can.rxGpio == 21);
            CHECK(hasFeature(*s20, Feature::kCan) && !hasFeature(*s20, Feature::kDualAntenna));
            CHECK(s20->safeOutputs.empty());
            CHECK(s20->powerHold.kind == HoldKind::kNone);
        }
        // CAN 版与 RS232 版共用同一 Profile，量产档也接受。
        for (const std::string_view text : {"1121170900050", "1121170900030"}) {
            const auto part = pn::parse(makePnField(text));
            CHECK(part.state == pn::ParseState::kValid);
            CHECK(matchByPn(part, true) == s20 && matchByPn(part, false) == s20);
        }
        CHECK(byId(BoardId::kP2V141) == nullptr);
        CHECK(byId(BoardId::kTestBoard) == nullptr);
        CHECK(matchByPn(testBoardPn, true) == nullptr);
        CHECK(matchByPn(testBoardPn) == nullptr);
    } else {
        CHECK(all.size() == 1U);
        CHECK(byId(BoardId::kP2V141) == nullptr);
        const Profile *tb = byId(BoardId::kTestBoard);
        CHECK(tb != nullptr);
        if (tb != nullptr) {
            CHECK(tb->features == 0U);
            CHECK(tb->safeOutputs.empty());
            CHECK(tb->gnss.uart == -1 && tb->cellular.uart == -1 && tb->oled.i2cPort == -1);
            CHECK(tb->powerHold.kind == HoldKind::kNone);
        }
        // 显式参数：DEV 接受 00，PRODUCTION 拒绝 00。
        CHECK(matchByPn(testBoardPn, true) == tb);
        CHECK(matchByPn(testBoardPn, false) == nullptr);
        // 默认参数遵循当前构建档位（DEV 接受，PRODUCTION/NONE 拒绝）。
        if constexpr (kAllowDevBoards) {
            CHECK(matchByPn(testBoardPn) == tb);
        } else {
            CHECK(matchByPn(testBoardPn) == nullptr);
        }
    }
}

/**
 * @brief 验证各产品族在不同 PN 状态与有无 SN 时的首次配置判定
 * @note 单线程测试，非 ISR。
 */
void checkProvisionDecision() noexcept
{
    for (const auto family :
         {ProductFamily::kP24m, ProductFamily::kEsp324m, ProductFamily::kEsp328m}) {
        CHECK(decideProvision(family, PnCheck::kMatched, false) == Provision::kReady);
        CHECK(decideProvision(family, PnCheck::kMatched, true) == Provision::kReady);
        for (const auto bad : {PnCheck::kEmpty, PnCheck::kMalformed, PnCheck::kUnsupported}) {
            // 无 SN 的板子视为新板；只有已出货的 P2（有 SN）照常启动。
            CHECK(decideProvision(family, bad, false) == Provision::kFirstConfig);
            CHECK(
                decideProvision(family, bad, true) ==
                (family == ProductFamily::kP24m ? Provision::kWarnOnly : Provision::kFirstConfig));
        }
    }
    // 存储读取失败不能让已出货的 P2 失去蓝牙。
    CHECK(decideProvision(ProductFamily::kP24m, PnCheck::kReadError, false) ==
          Provision::kWarnOnly);
    CHECK(decideProvision(ProductFamily::kEsp328m, PnCheck::kReadError, true) ==
          Provision::kFirstConfig);
}

/** @brief 启动步骤表检查用的空步骤替身；单线程测试，非 ISR。 */
app::BootResult dummyStep(app::BootCtx & /*ctx*/) noexcept
{
    return app::BootResult::kOk;
}

/**
 * @brief 核对当前产品族的启动步骤顺序（新族 earlyConfig 先于 identify，P2 保持原顺序）
 * @note 单线程测试，非 ISR。
 */
void checkBootStepOrder() noexcept
{
#define BOOT_STEP(name, fn, policy) app::BootStep{#name, &dummyStep, app::OnFail::policy},
    constexpr std::array kSteps{
#include "app/BootStepList.inc"
    };
#undef BOOT_STEP
    CHECK(kSteps.size() == 17U);
    if constexpr (kProductFamily != ProductFamily::kP24m) {
        CHECK(std::string_view{kSteps[0].name} == "earlyConfig");
        CHECK(kSteps[0].onFail == app::OnFail::kDegrade);
        CHECK(std::string_view{kSteps[1].name} == "identify");
        CHECK(kSteps[1].onFail == app::OnFail::kContinue);
        CHECK(std::string_view{kSteps[2].name} == "power");
        CHECK(std::string_view{kSteps[3].name} == "banner");
    } else {
        CHECK(std::string_view{kSteps[0].name} == "identify");
        CHECK(kSteps[0].onFail == app::OnFail::kContinue);
        CHECK(std::string_view{kSteps[1].name} == "power");
        CHECK(std::string_view{kSteps[2].name} == "banner");
        CHECK(std::string_view{kSteps[3].name} == "earlyConfig");
        CHECK(kSteps[3].onFail == app::OnFail::kDegrade);
    }
}

} // namespace

/**
 * @brief 运行产品族、PN 选型与启动顺序用例
 * @retval EXIT_SUCCESS 全部用例通过
 * @retval EXIT_FAILURE 存在失败用例
 * @note 单线程主机测试，非 ISR。
 */
int main()
{
    checkFamilyLimits();
    checkInvalidAndUnknownPn();
    checkRegistryAndTestBoard();
    checkProvisionDecision();
    checkBootStepOrder();
    return s_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
