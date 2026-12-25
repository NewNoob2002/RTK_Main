#include "board/PinOverride.hpp"

#include <algorithm>
#include <charconv>

#include "app/BootGuard.hpp"
#include "proto/Frame.hpp"

namespace app::board::pins {
namespace {

constexpr uint8_t kVersion = 1U;
constexpr size_t kCountOffset = 3U;
constexpr size_t kHeader = kCountOffset + 1U;
constexpr size_t kCrcBytes = sizeof(uint32_t);
constexpr uint8_t kGpioLimit = 39U;
constexpr std::array kStrapping{0, 2, 5, 12, 15};
constexpr std::array kNames{"gnss.rx",    "gnss.tx",  "gnss.power", "cell.rx",    "cell.tx",
                            "cell.power", "oled.sda", "oled.scl",   "oled.power", "can.tx",
                            "can.rx",     "led",      "motor",      "beeper"};
static_assert(kNames.size() == kMaxItems);

/** @brief 按持久化编号定位字段。 @param profile: 板级配置。 @return 有序字段指针。 */
template <typename P> constexpr auto fields(P &profile) noexcept
{
    return std::array{
        &profile.gnss.rxGpio,     &profile.gnss.txGpio,     &profile.gnss.powerGpio,
        &profile.cellular.rxGpio, &profile.cellular.txGpio, &profile.cellular.pwrenGpio,
        &profile.oled.sdaGpio,    &profile.oled.sclGpio,    &profile.oled.powerGpio,
        &profile.can.txGpio,      &profile.can.rxGpio,      &profile.led.gpio,
        &profile.motor.gpio,      &profile.beeper.gpio};
}

/** @brief 读取无符号十进制整数。 @param text: 字段。 @param[out] value: 数值。 @return 整个字段合法时为 true。 */
bool number(std::string_view text, unsigned &value) noexcept
{
    if (text.empty()) {
        return false;
    }
    const auto parsed = std::from_chars(text.begin(), text.end(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.end();
}

/** @brief 转换资源冲突类型。 @param issue: 查验结果。 @return 协议错误码。 */
Error toError(resource::Issue issue) noexcept
{
    switch (issue) {
    case resource::Issue::kNone:
        return Error::kNone;
    case resource::Issue::kPinRange:
        return Error::kBadValue;
    case resource::Issue::kPinFlash:
        return Error::kFlash;
    case resource::Issue::kPinPsram:
        return Error::kPsram;
    case resource::Issue::kPinInputOnly:
        return Error::kInputOnly;
    default:
        return Error::kConflict;
    }
}

/** @brief 将合成配置中的资源冲突归因到覆盖项。 @param profile: 合成配置。 @param items: 覆盖项。 @param limits: 实际封装。 @return 有冲突的项或成功。 */
Status checkProfile(const Profile &profile, const Items &items,
                    const resource::Limits &limits) noexcept
{
    const auto found = resource::check(profile, limits);
    const auto targets = fields(profile);
    for (size_t i = 0U; found.gpio >= 0 && i < items.size(); ++i) {
        if (items[i] != kAbsent && *targets[i] == found.gpio) {
            // 功能编号不超过 kMaxItems。
            return {toError(found.issue), static_cast<uint8_t>(i + 1U), found.gpio};
        }
    }
    return {toError(found.issue), 0U, found.gpio};
}

} // namespace

Status parse(std::string_view text, Items &items) noexcept
{
    items = {};
    if (text.size() > kMaxText) {
        return {Error::kBadValue};
    }
    while (!text.empty()) {
        const size_t comma = text.find(',');
        const auto entry = text.substr(0U, comma);
        const size_t equal = entry.find('=');
        if (equal == std::string_view::npos) {
            return {Error::kBadValue};
        }
        auto value = entry;
        value.remove_prefix(equal + 1U); // find 已确认分隔符位于当前条目内。
        unsigned function = 0U;
        unsigned pin = 0U;
        if (!number(entry.substr(0U, equal), function) || function == 0U || function > kMaxItems ||
            !number(value, pin) || pin > kGpioLimit || items[function - 1U] != kAbsent) {
            return {Error::kBadValue};
        }
        // 上面的范围限制保证加一后可用一个字节表示。
        items[function - 1U] = static_cast<uint8_t>(pin + 1U);
        if (comma == std::string_view::npos) {
            break;
        }
        text.remove_prefix(comma + 1U);
        if (text.empty()) {
            return {Error::kBadValue};
        }
    }
    return {};
}

int gpio(const Profile &profile, size_t index) noexcept
{
    return *fields(profile)[index];
}

bool supported(const Profile &profile, size_t index) noexcept
{
    if constexpr (kAllowDevBoards) {
        constexpr size_t kFirstIndicator = 11U;
        if (profile.id == BoardId::kTestBoard && index >= kFirstIndicator) {
            return true;
        }
    }
    return gpio(profile, index) >= 0;
}

const char *functionName(uint8_t function) noexcept
{
    return function > 0U && function <= kNames.size() ? kNames[function - 1U] : "-";
}

const char *errorName(Error error) noexcept
{
    constexpr std::array kErrors{"",
                                 "bad_value",
                                 "pin_flash",
                                 "pin_psram",
                                 "pin_input_only",
                                 "pin_conflict",
                                 "pin_strapping",
                                 "pin_unsupported",
                                 "failed",
                                 "busy"};
    return kErrors[static_cast<size_t>(error)];
}

const char *stateName(State state) noexcept
{
    constexpr std::array kStates{"none", "pending", "active", "disabled", "invalid"};
    return kStates[static_cast<size_t>(state)];
}

Status compose(const Profile &defaults, Items &items, const resource::Limits &limits, bool confirm,
               Profile &out) noexcept
{
    out = defaults;
    const auto targets = fields(out);
    constexpr size_t kGnssRx = 0U;
    constexpr size_t kCellRx = 3U;
    constexpr size_t kCanRx = 10U;
    constexpr size_t kFirstIndicator = 11U;
    constexpr std::array kIndicators{Feature::kLeds, Feature::kMotor, Feature::kBeeper};
    for (size_t i = 0U; i < items.size(); ++i) {
        if (items[i] == kAbsent) {
            continue;
        }
        // 索引上限等于契约的功能数，可无损转换。
        const auto function = static_cast<uint8_t>(i + 1U);
        const int pin = items[i] - 1;
        const int base = *targets[i];
        if (!supported(defaults, i) || limits.package == resource::ChipPackage::kUnknown) {
            return {Error::kUnsupported, function, pin};
        }
        const bool output = i != kGnssRx && i != kCellRx && i != kCanRx;
        const auto found = resource::checkPin(pin, output, limits);
        if (found.issue != resource::Issue::kNone) {
            return {toError(found.issue), function, pin};
        }
        if (pin == base) {
            items[i] = kAbsent;
            continue;
        }
        if (std::ranges::find(defaults.safeOutputs, pin, &SafeOutput::gpio) !=
            defaults.safeOutputs.end()) {
            return {Error::kConflict, function, pin};
        }
        if (!confirm && std::ranges::find(kStrapping, pin) != kStrapping.end()) {
            return {Error::kStrapping, function, pin};
        }
        if constexpr (kAllowDevBoards) {
            if (base < 0 && i >= kFirstIndicator) {
                // Feature 的底层类型为 uint16_t。
                out.features |= static_cast<uint16_t>(kIndicators[i - kFirstIndicator]);
            }
        }
        *targets[i] = pin;
    }
    return checkProfile(out, items, limits);
}

size_t encode(const Record &record, Bytes &out) noexcept
{
    const auto bytes = std::span{out};
    bytes[0] = kVersion;
    bytes[1] = static_cast<uint8_t>(record.state); // State 的底层类型为 uint8_t。
    bytes[2] = record.attempts;
    bytes[kCountOffset] = 0U;
    size_t offset = kHeader;
    for (size_t i = 0U; i < record.items.size(); ++i) {
        if (record.items[i] != kAbsent) {
            bytes[offset++] = static_cast<uint8_t>(i + 1U); // 功能编号不超过 kMaxItems。
            bytes[offset++] = static_cast<uint8_t>(record.items[i] - 1U); // 非空值减一还原 GPIO。
            ++bytes[kCountOffset];
        }
    }
    const uint32_t crc = proto::crc32(bytes.first(offset));
    for (size_t i = 0U; i < kCrcBytes; ++i) {
        bytes[offset++] = static_cast<uint8_t>(crc >> (i * 8U)); // 取最低有效字节。
    }
    return offset;
}

std::optional<Record> decode(std::span<const uint8_t> bytes) noexcept
{
    if (bytes.size() < kHeader + kCrcBytes) {
        return std::nullopt;
    }
    const size_t end = bytes.size() - kCrcBytes;
    uint32_t crc = 0U;
    for (size_t i = 0U; i < kCrcBytes; ++i) {
        crc |= uint32_t{bytes[end + i]} << (i * 8U);
    }
    if (crc != proto::crc32(bytes.first(end))) {
        return std::nullopt;
    }
    if (bytes[0] > kVersion) {
        // 有效校验和表明这是较新格式，不能从旧备份恢复已被替换的引脚。
        return Record{.state = State::kInvalid};
    }
    constexpr auto kLastState = static_cast<uint8_t>(State::kInvalid); // 枚举底层为 uint8_t。
    if (bytes[0] != kVersion || bytes[1] > kLastState || bytes[kCountOffset] > kMaxItems ||
        bytes.size() != kHeader + bytes[kCountOffset] * 2U + kCrcBytes) {
        return std::nullopt;
    }
    const auto state = static_cast<State>(bytes[1]);
    const bool empty = state == State::kNone || state == State::kInvalid;
    if (empty != (bytes[kCountOffset] == 0U) || bytes[2] > boot_guard::kSafeThreshold ||
        (state != State::kPending && bytes[2] != 0U)) {
        return std::nullopt;
    }
    Record record{.state = state, .attempts = bytes[2]};
    for (size_t i = kHeader; i < end; i += 2U) {
        const uint8_t function = bytes[i];
        const uint8_t pin = bytes[i + 1U];
        if (function == 0U || function > kMaxItems || pin > kGpioLimit ||
            record.items[function - 1U] != kAbsent) {
            return std::nullopt;
        }
        record.items[function - 1U] = static_cast<uint8_t>(pin + 1U); // GPIO 范围为 0–39。
    }
    return record;
}

BootAction bootAction(const Record &record, uint8_t previous, bool blocked) noexcept
{
    if (requiresSetup(record.state)) {
        return BootAction::kFirstConfig;
    }
    if (record.state == State::kPending &&
        std::min(previous, record.attempts) >= boot_guard::kSafeThreshold) {
        return BootAction::kDisable;
    }
    if (blocked || record.state == State::kNone) {
        return BootAction::kSkip;
    }
    return record.state == State::kPending ? BootAction::kTrial : BootAction::kApply;
}

} // namespace app::board::pins
