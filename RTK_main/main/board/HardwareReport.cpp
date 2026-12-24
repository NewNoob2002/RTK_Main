// PN 与实际硬件比对及统一组件状态判定实现（ADR-0032 §2、§5；ADR-0022 §2.7）。
// 只用于上报，不参与组件启停。纯函数，无平台依赖、不分配堆，线程/ISR 安全。
#include "board/HardwareReport.hpp"

#include <cstdint>

namespace app::board {
namespace {

constexpr uint8_t kGnssK803 = 13U;
constexpr uint8_t kGnssK823 = 14U;
constexpr uint8_t kGnssZedF9p = 15U;
constexpr uint8_t kGnssUm980 = 16U;
constexpr uint8_t kGnssUm982 = 17U;
constexpr uint8_t kGnssUm981 = 18U;
constexpr uint8_t kGnssCm680 = 19U;
constexpr uint8_t kGnssUm960 = 20U;

constexpr uint8_t kCellularNone = 0U;
constexpr uint8_t kCellularInstalled = 1U;
constexpr uint8_t kCellularNotBuiltMin = 2U;

constexpr uint8_t kDisplayOled = 2U;

enum class GnssCodeKind : uint8_t {
    kMatchedModel,
    kKnownNoDriver,
    kUndefined,
};

struct GnssCodeMapping {
    GnssCodeKind kind = GnssCodeKind::kUndefined;
    gnss::Model model = gnss::Model::kUnknown;
};

/**
 * @brief 将结论位枚举按位或到 flags 掩码
 * @param flags: 当前结论掩码
 * @param flag: 待置位的结论位
 * @note 纯函数，线程/ISR 安全。
 */
constexpr void setFlag(uint8_t &flags, PnFlag flag) noexcept
{
    // PnFlag 底层类型为 uint8_t，按位或无损。
    flags = static_cast<uint8_t>(flags | static_cast<uint8_t>(flag));
}

/**
 * @brief 将 PN 中的 GNSS 板卡代码映射到固件型号枚举
 * @param code: PN[4..5] 两位十进制值
 * @retval 映射分类与对应型号（14/20 为已定义但固件无对应型号，其余未定义）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr GnssCodeMapping mapGnssCode(uint8_t code) noexcept
{
    switch (code) {
    case kGnssK803:
        return {.kind = GnssCodeKind::kMatchedModel, .model = gnss::Model::kK803};
    case kGnssZedF9p:
        return {.kind = GnssCodeKind::kMatchedModel, .model = gnss::Model::kZedF9p};
    case kGnssUm980:
        return {.kind = GnssCodeKind::kMatchedModel, .model = gnss::Model::kUm980};
    case kGnssUm982:
        return {.kind = GnssCodeKind::kMatchedModel, .model = gnss::Model::kUm982};
    case kGnssUm981:
        return {.kind = GnssCodeKind::kMatchedModel, .model = gnss::Model::kUm981};
    case kGnssCm680:
        return {.kind = GnssCodeKind::kMatchedModel, .model = gnss::Model::kCm680};
    case kGnssK823:
    case kGnssUm960:
        return {.kind = GnssCodeKind::kKnownNoDriver};
    default:
        return {.kind = GnssCodeKind::kUndefined};
    }
}

/**
 * @brief 判断主型号是否与板型不符
 * @param boardId: 识别到的板型
 * @param mainModel: PN[6..7] 主型号代码
 * @retval true 板型已知且与主型号不符
 * @retval false 相符或板型未知不比对
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr bool isProductMismatch(BoardId boardId, uint8_t mainModel) noexcept
{
    switch (boardId) {
    case BoardId::kP2V141:
        return mainModel != pn::main_model::kP2;
    case BoardId::kE1DevKit:
        return mainModel != pn::main_model::kE1 && mainModel != pn::main_model::kE1Esp32;
    case BoardId::kTestBoard:
        return mainModel != pn::main_model::kTestBoard;
    case BoardId::kUnknown:
    default:
        return false;
    }
}

/**
 * @brief 比对合法 PN 与板型、实物观测并填充结论位
 * @param part: 已确认合法的 PN 解析结果
 * @param profile: 板级配置
 * @param observed: 实物观测
 * @param built: 编译期组件编入标志
 * @param flags: 输出结论掩码（已含 kReported）
 * @note 纯函数，线程/ISR 安全。
 */
constexpr void evaluateFlags(const pn::PartNumber &part, const Profile &profile,
                             const Observed &observed, BuildOptions built, uint8_t &flags) noexcept
{
    if (isProductMismatch(profile.id, part.mainModel)) {
        setFlag(flags, PnFlag::kProductMismatch);
    }

    const GnssCodeMapping gnssMap = mapGnssCode(part.gnssBoard);
    // 主型号 00 的测试板以 GNSS 代码 00 表示未安装接收机。
    const bool testWithoutGnss = profile.id == BoardId::kTestBoard && part.gnssBoard == 0U;
    if (gnssMap.kind == GnssCodeKind::kUndefined && !testWithoutGnss) {
        setFlag(flags, PnFlag::kUnsupported);
    } else if (gnssMap.kind == GnssCodeKind::kMatchedModel &&
               observed.gnssModel != gnss::Model::kUnknown && observed.gnssModel != gnssMap.model) {
        setFlag(flags, PnFlag::kGnssMismatch);
    }

    const bool hasCellular = hasFeature(profile, Feature::kCellular);
    if ((part.cellular == kCellularInstalled && !hasCellular) ||
        (part.cellular != kCellularInstalled && observed.cellular == Presence::kPresent)) {
        setFlag(flags, PnFlag::kCellularMismatch);
    }

    const bool hasOled = hasFeature(profile, Feature::kOled);
    if ((part.display == kDisplayOled && !hasOled) ||
        (part.display != kDisplayOled && observed.oled == Presence::kPresent)) {
        setFlag(flags, PnFlag::kDisplayMismatch);
    }

    if (part.tilt != 0U || part.radio != 0U || part.cellular > kCellularInstalled ||
        part.display > kDisplayOled || (!built.cellular && part.cellular == kCellularInstalled) ||
        (!built.oled && part.display == kDisplayOled)) {
        setFlag(flags, PnFlag::kUnsupported);
    }
}

/**
 * @brief 判定 4G 组件统一状态
 * @param valid: PN 是否合法
 * @param code: PN[10] 4G 代码
 * @param hasBoardFeature: 板型是否支持 4G
 * @param present: 4G 实物观测
 * @param built: 固件是否编入 4G 模块
 * @retval 组件状态（自上而下先匹配先用）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr ComponentState cellularState(bool valid, uint8_t code, bool hasBoardFeature,
                                                     Presence present, bool built) noexcept
{
    if (!built) {
        return ComponentState::kNotBuilt;
    }
    if (valid && code >= kCellularNotBuiltMin && present != Presence::kPresent) {
        return ComponentState::kNotBuilt;
    }
    if (!hasBoardFeature) {
        return ComponentState::kNotInstalled;
    }
    if (present == Presence::kPresent) {
        return ComponentState::kRunning;
    }
    if (valid && code == kCellularNone) {
        return ComponentState::kNotInstalled;
    }
    return present == Presence::kAbsent ? ComponentState::kFault : ComponentState::kRunning;
}

/**
 * @brief 判定 OLED 组件统一状态
 * @param valid: PN 是否合法
 * @param code: PN[12] 显示代码
 * @param hasBoardFeature: 板型是否支持 OLED
 * @param present: OLED 实物观测
 * @param built: 固件是否编入 OLED 模块
 * @retval 组件状态（自上而下先匹配先用；显示位非 2 视为标明未装）
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr ComponentState oledState(bool valid, uint8_t code, bool hasBoardFeature,
                                                 Presence present, bool built) noexcept
{
    if (!built) {
        return ComponentState::kNotBuilt;
    }
    if (!hasBoardFeature) {
        return ComponentState::kNotInstalled;
    }
    if (present == Presence::kPresent) {
        return ComponentState::kRunning;
    }
    if (valid && code != kDisplayOled) {
        return ComponentState::kNotInstalled;
    }
    return present == Presence::kAbsent ? ComponentState::kFault : ComponentState::kRunning;
}

/**
 * @brief 判定电台或倾斜组件统一状态
 * @param valid: PN 是否合法
 * @param code: 对应选配代码
 * @param hasBoardFeature: 板型是否包含对应特性位
 * @retval 组件状态
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr ComponentState evaluateOptionalState(bool valid, uint8_t code,
                                                             bool hasBoardFeature) noexcept
{
    if (valid) {
        return code == 0U ? ComponentState::kNotInstalled : ComponentState::kNotBuilt;
    }
    return hasBoardFeature ? ComponentState::kNotBuilt : ComponentState::kNotInstalled;
}

} // namespace

const char *componentStateName(ComponentState state) noexcept
{
    switch (state) {
    case ComponentState::kNotBuilt:
        return "not_built";
    case ComponentState::kNotInstalled:
        return "not_installed";
    case ComponentState::kFault:
        return "fault";
    case ComponentState::kRunning:
        return "running";
    default:
        return "unknown";
    }
}

HardwareReport evaluate(const pn::PartNumber &part, const Profile &profile,
                        const Observed &observed, BuildOptions built) noexcept
{
    // PnFlag 底层类型为 uint8_t，转换无损。
    auto flags = static_cast<uint8_t>(PnFlag::kReported);
    if (part.state == pn::ParseState::kEmpty) {
        setFlag(flags, PnFlag::kEmpty);
    } else if (part.state == pn::ParseState::kMalformed) {
        setFlag(flags, PnFlag::kMalformed);
    } else {
        evaluateFlags(part, profile, observed, built, flags);
    }

    const bool valid = part.state == pn::ParseState::kValid;
    return HardwareReport{
        .flags = flags,
        .cellular = cellularState(valid, part.cellular, hasFeature(profile, Feature::kCellular),
                                  observed.cellular, built.cellular),
        .oled = oledState(valid, part.display, hasFeature(profile, Feature::kOled), observed.oled,
                          built.oled),
        .radio = evaluateOptionalState(valid, part.radio, hasFeature(profile, Feature::kRadio)),
        .tilt = evaluateOptionalState(valid, part.tilt, hasFeature(profile, Feature::kImu)),
    };
}

} // namespace app::board
