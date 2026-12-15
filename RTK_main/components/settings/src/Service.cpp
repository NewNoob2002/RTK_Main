// 统一设置服务实现（ADR-0018 §2.3）：查键→权限→取值域→编码→异步 post，以及快照读与域查询。
// 任意任务可调用（依赖后端锁与执行器 post/poll/cancel 线程安全）；不阻塞、不分配堆，非 ISR。
#include "settings/Service.hpp"
#include "settings/CfgKeys.hpp"

#include <array>

namespace settings {
namespace {

/** @brief 严格解析非负十进制整数（不允许符号、前导零或空白）。 @param text: 文本输入。 @param[out] out: 输出值。 @retval 是否合法。 */
bool parseStrictUnsigned(std::string_view text, int32_t &out) noexcept
{
    constexpr uint32_t kDecimalBase = 10U;
    constexpr uint32_t kMaxPeriodMs = 127000U;
    if (text.empty() || ((text.size() > 1U) && (text[0] == '0'))) {
        return false;
    }
    uint32_t acc = 0U;
    for (const char ch : text) {
        if ((ch < '0') || (ch > '9')) {
            return false;
        }
        acc = (acc * kDecimalBase) + static_cast<uint32_t>(ch - '0');
        if (acc > kMaxPeriodMs) {
            return false;
        }
    }
    // 已限制 acc <= 127000，转有符号 int32_t 无损。
    out = static_cast<int32_t>(acc);
    return true;
}

/** @brief GNSS 尚未探测完成时，按静态合法范围校验 rate 或单条输出周期（SV3 P2-1/P2-2）。 @param spec: 键定义。 @param value: 文本值。 @param[out] out: 规范值。 @retval kOk 通过；kBadValue 非法；kUnsupported 非此类键。 */
Error validateGnssPreProbe(const KeySpec &spec, std::string_view value,
                           CanonicalValue &out) noexcept
{
    if (spec.id == KeyId::kGnssRate) {
        constexpr std::array<int32_t, 5U> kStaticRates{1, 2, 5, 10, 20};
        Domain fallback{.kind = KeyKind::kEnum, .supported = true};
        for (size_t i = 0U; i < kStaticRates.size(); ++i) {
            fallback.enumValues[i] = kStaticRates[i];
        }
        fallback.enumCount = static_cast<uint8_t>(kStaticRates.size());
        return validateValue(spec, fallback, value, out);
    }
    if ((spec.id >= KeyId::kGnssOutGga) && (spec.id <= KeyId::kGnssOutRmc)) {
        int32_t periodMs = 0;
        int8_t iv = 0;
        if (!parseStrictUnsigned(value, periodMs) || !periodMsToInterval(periodMs, iv)) {
            return Error::kBadValue;
        }
        out.kind = CanonicalKind::kInt;
        out.number = periodMs;
        return Error::kOk;
    }
    return Error::kUnsupported;
}

// 本地手机帧可在同一条 MQTT 记录内同时改上报周期和身份，存储边界与远程组不同。
enum class Record : uint8_t { kNone, kApn, kMqtt, kNtrip, kNetLost, kSpk, kGnss };
/** @brief 判断实际持久化记录。 @param id: 注册编号。 @retval 不支持组写返回 kNone。 */
constexpr Record recordFor(KeyId id) noexcept
{
    if (id == KeyId::kGnssRate || id == KeyId::kGnssGgaGateMinSats) {
        return Record::kGnss;
    }
    if (id >= kNetLostEnable && id <= kNetLostMask) {
        return Record::kNetLost;
    }
    if (id >= kSpkVolume && id <= kSpkVibrate) {
        return Record::kSpk;
    }
    if (!cellularKey(id)) {
        return Record::kNone;
    }
    if (id <= KeyId::kNetPass || id == KeyId::kNetAuth) {
        return Record::kApn;
    }
    if (id >= KeyId::kMqttEnable && id <= kMqttUser) {
        return Record::kMqtt;
    }
    return Record::kNtrip;
}

/** @brief 校验组写字段。 @param service: 域查询服务。 @param spec: 注册项。 @param field: 字段。 @param caller: 调用方。 @param[out] value: 数值键规范值。 @retval 校验结果。 */
Error validateField(const Service &service, const KeySpec &spec, const FieldWrite &field,
                    Caller caller, CanonicalValue &value) noexcept
{
    const bool navToggle = field.id == KeyId::kNetEnable && caller == Caller::kPhone;
    if (!navToggle && (spec.access & callerBit(caller)) == 0U) {
        return Error::kLocked;
    }
    Domain dom{};
    if (!service.domain(field.id, dom) || !dom.supported) {
        return Error::kUnsupported;
    }

    if (spec.type == KeyKind::kText) {
        return validRegisteredText(spec, field.value) ? Error::kOk : Error::kBadValue;
    }
    return validateValue(spec, dom, field.value, value);
}

} // namespace

/** @brief 读取接收机能力。 @retval 后端快照或空能力。 @note 任意任务，非 ISR。 */
GnssCaps Service::readGnssCaps() const noexcept
{
    if (backend_.gnssCaps == nullptr) {
        return GnssCaps{};
    }
    return backend_.gnssCaps(backend_.ctx);
}

/** @brief 查询 GNSS 是否可用。 @retval 是否启用。 @note 任意任务，非 ISR。 */
bool Service::isGnssEnabled() const noexcept
{
    return (backend_.gnssEnabled != nullptr) && backend_.gnssEnabled(backend_.ctx);
}

Error Service::set(std::string_view key, std::string_view value, Caller caller, Ticket &out,
                   bool factoryUnlocked) noexcept
{
    out = Ticket{};
    if (backend_.setGnssOutput != nullptr && key.starts_with(kGnssOutputPrefix)) {
        key.remove_prefix(kGnssOutputPrefix.size());
        return backend_.setGnssOutput(backend_.ctx, key, value, caller, out);
    }
    const KeySpec *const spec = findKey(key);
    if (spec == nullptr) {
        return Error::kUnknownKey;
    }
    const uint8_t bit = callerBit(caller);
    if ((bit == 0U) || ((spec->access & bit) == 0U)) {
        return Error::kLocked;
    }
    if (((spec->access & access::kNeedsUnlock) != 0U) && !factoryUnlocked) {
        return Error::kLocked;
    }
    if (spec->owner == Owner::kNet) {
        const FieldWrite field{spec->id, value};
        return setNetGroup(std::span{&field, 1U}, caller, out);
    }
    const GnssCaps caps = readGnssCaps();
    const bool gnssEnabled = isGnssEnabled();
    Domain dom{};
    if (spec->domain == nullptr) {
        return Error::kUnsupported;
    }
    spec->domain(caps, gnssEnabled, dom);
    CanonicalValue canonical{};
    if (dom.supported) {
        const Error valErr = validateValue(*spec, dom, value, canonical);
        if (valErr != Error::kOk) {
            return valErr;
        }
    } else if (gnssEnabled && !caps.valid) {
        // 接收机尚未探测完成前，gnss.rate / gnss.out.* 仅按静态合法范围放行，与旧版预存 NVS 行为一致。
        const Error preErr = validateGnssPreProbe(*spec, value, canonical);
        if (preErr != Error::kOk) {
            return preErr;
        }
    } else {
        return Error::kUnsupported;
    }
    if (spec->encode == nullptr) {
        return Error::kUnsupported;
    }
    fw::Command cmd{};
    if (!spec->encode(canonical, cmd)) {
        return Error::kFailed;
    }
    if (backend_.post == nullptr) {
        return Error::kFailed;
    }
    return fromResult(backend_.post(backend_.ctx, spec->owner, cmd, caller, out));
}

PollState Service::poll(const Ticket &t, fw::CommandResult &out) const noexcept
{
    if (backend_.poll == nullptr || t.seq == 0U || t.slot == kInvalidSlot) {
        return PollState::kInvalid;
    }
    return backend_.poll(backend_.ctx, t, out);
}

void Service::cancel(const Ticket &t) const noexcept
{
    if (backend_.cancel == nullptr || t.seq == 0U || t.slot == kInvalidSlot) {
        return;
    }
    backend_.cancel(backend_.ctx, t);
}

bool Service::get(std::string_view key, Value &out) const noexcept
{
    if (backend_.getGnssOutput != nullptr && key.starts_with(kGnssOutputPrefix)) {
        key.remove_prefix(kGnssOutputPrefix.size());
        return backend_.getGnssOutput(backend_.ctx, key, out);
    }
    const KeySpec *const spec = findKey(key);
    if (spec == nullptr) {
        return false;
    }
    return get(spec->id, out);
}

/** @brief 读指定键的值。 @param id: 注册编号。 @param[out] out: 值。 @retval 是否成功。 @note 任意任务，非 ISR。 */
bool Service::get(KeyId id, Value &out) const noexcept
{
    const KeySpec *const spec = keyAt(id);
    if (spec == nullptr || !spec->readable || backend_.get == nullptr ||
        (backend_.getGnssOutput != nullptr && isLegacyGnssOutput(id))) {
        return false;
    }
    return backend_.get(backend_.ctx, id, out);
}

bool Service::domain(std::string_view key, Domain &out) const noexcept
{
    if (backend_.domainGnssOutput != nullptr && key.starts_with(kGnssOutputPrefix)) {
        key.remove_prefix(kGnssOutputPrefix.size());
        return backend_.domainGnssOutput(backend_.ctx, key, out);
    }
    const KeySpec *const spec = findKey(key);
    if (spec == nullptr) {
        out = Domain{};
        return false;
    }
    return domain(spec->id, out);
}

/** @brief 查询指定键的取值域。 @param id: 注册编号。 @param[out] out: 取值域。 @retval 是否存在定义。 @note 任意任务，非 ISR。 */
bool Service::domain(KeyId id, Domain &out) const noexcept
{
    const KeySpec *const spec = keyAt(id);
    if (spec == nullptr || spec->domain == nullptr ||
        (backend_.domainGnssOutput != nullptr && isLegacyGnssOutput(id))) {
        out = Domain{};
        return false;
    }
    spec->domain(readGnssCaps(), isGnssEnabled(), out);
    if (backend_.hasCellular != nullptr && cellularKey(id) && !backend_.hasCellular(backend_.ctx)) {
        out.supported = false;
    }
    return true;
}

Error Service::setNetGroup(std::span<const FieldWrite> fields, Caller caller, Ticket &out) noexcept
{
    out = {};
    if (fields.empty()) {
        return Error::kUnsupported;
    }
    const auto record = recordFor(fields.front().id);
    const bool alarm = record == Record::kNetLost || record == Record::kSpk;
    if (record == Record::kNone) {
        return Error::kUnknownKey;
    }
    fw::Command cmd{};
    for (const auto &field : fields) {
        const KeySpec *spec = keyAt(field.id);
        if (spec == nullptr || recordFor(field.id) != record) {
            return Error::kUnknownKey;
        }
        CanonicalValue value{};
        const auto error = validateField(*this, *spec, field, caller, value);
        if (error != Error::kOk) {
            return error;
        }
        if (alarm && !spec->encode(value, cmd)) {
            return Error::kBadValue;
        }
        if (caller == Caller::kMqtt &&
            cfgMeta(field.id).group != cfgMeta(fields.front().id).group) {
            return Error::kBadValue;
        }
    }
    if (alarm) {
        return backend_.post == nullptr
                   ? Error::kUnsupported
                   : fromResult(backend_.post(backend_.ctx, Owner::kStorage, cmd, caller, out));
    }
    if (backend_.postNetGroup == nullptr) {
        return Error::kUnsupported;
    }
    return fromResult(backend_.postNetGroup(backend_.ctx, fields, caller, out));
}

} // namespace settings
