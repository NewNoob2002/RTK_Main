// GNSS App 数据通路辅助实现（ADR-0011）：最新帧缓存、GnssOutConfig 编解码、输出计划、订阅统计。
// 线程安全：GnssLatestCache 与 GnssAppSubState 使用注入锁；其余为纯函数。ISR 安全：否（带锁路径不可入 ISR）。

#include "data/GnssOutput.hpp"

#include <algorithm>
#include <bit>
#include <cstdio>

#include "demux/Crc.hpp"
#include <cstring>

namespace app::data {

namespace {

constexpr std::array<const char *, kGnssAppMsgCount> kTypeNames = {
    "GGA", "SATSINFOA", "HEADINGA", "GST", "RMC", "GSA",
};

constexpr std::array<uint16_t, kGnssAppMsgCount> kTypeMsgIds = {
    0x0004U, 0x0005U, 0x001FU, 0x0021U, 0x0022U, 0x0023U,
};

constexpr uint32_t kOneSecondMs = 1000U;
constexpr unsigned kIdBits = 12U;
constexpr uint32_t kIdMask = (1U << kIdBits) - 1U;
constexpr size_t kHeaderBytes = 2U;
constexpr size_t kWordBytes = 4U;

/** @brief 读取紧凑字的小端编码。 @param in: 至少四个字节。 @retval 无符号 32 位值。 */
uint32_t readWord(std::span<const uint8_t> in) noexcept
{
    uint32_t value = 0U;
    for (size_t i = 0U; i < kWordBytes; ++i) {
        value |= static_cast<uint32_t>(in[i]) << (8U * i);
    }
    return value;
}

/** @brief 写入紧凑字的小端编码。 @param[out] out: 至少四个字节。 @param value: 待写入值。 */
void writeWord(std::span<uint8_t> out, uint32_t value) noexcept
{
    for (size_t i = 0U; i < kWordBytes; ++i) {
        out[i] = static_cast<uint8_t>(value >> (8U * i)); // 取当前低字节。
    }
}

/** @brief 把 ASCII 小写字母转成大写。 @param ch: 输入字符。 @retval 大写 ASCII 字母或原字符。 */
char upperAscii(char ch) noexcept
{
    return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : ch;
}

/** @brief 获取导航历元周期。 @param rateHz: 定位频率。 @retval 毫秒。 */
uint32_t epochMs(uint8_t rateHz) noexcept
{
    return kOneSecondMs / std::max(rateHz, uint8_t{1U});
}

constexpr auto kSatsInfoSlot = static_cast<uint8_t>(gnss::OutputMsg::kSatsInfo);
constexpr auto kNavSatSlot = static_cast<uint8_t>(gnss::OutputMsg::kNavSat);
static_assert(kGnssLatestOffsets[kSatsInfoSlot] == kGnssLatestOffsets[kNavSatSlot]);

} // namespace

const char *gnssTypeName(size_t typeIdx) noexcept
{
    if (typeIdx >= kTypeNames.size()) {
        return "?";
    }
    return kTypeNames[typeIdx];
}

std::optional<uint8_t> gnssTypeFromMsgId(uint16_t msgId) noexcept
{
    for (size_t i = 0; i < kTypeMsgIds.size(); ++i) {
        if (kTypeMsgIds[i] == msgId) {
            return static_cast<uint8_t>(i);
        }
    }
    return std::nullopt;
}

std::optional<uint32_t> GnssOutConfig::period(uint16_t id) const noexcept
{
    if (id != 0U) {
        for (const uint32_t entry : entries_) {
            if ((entry & kIdMask) == id) {
                return entry >> kIdBits;
            }
        }
    }
    return std::nullopt;
}

fw::Result GnssOutConfig::set(uint16_t id, uint32_t periodMs) noexcept
{
    if (id == 0U || id > kIdMask ||
        (periodMs != kUseOutputDefault && periodMs > kMaxOutputPeriodMs)) {
        return fw::Result::kInvalidArg;
    }
    const auto match = std::ranges::find_if(
        entries_, [id](uint32_t entry) { return entry == 0U || (entry & kIdMask) == id; });
    if (match == entries_.end()) {
        return periodMs == kUseOutputDefault ? fw::Result::kOk : fw::Result::kNoSpace;
    }
    if (periodMs != kUseOutputDefault) {
        *match = (periodMs << kIdBits) | id;
    } else if (*match != 0U) {
        const auto index = static_cast<size_t>(match - entries_.begin()); // 同一数组内。
        std::ranges::move(std::span{entries_}.subspan(index + 1U), match);
        entries_.back() = 0U;
    }
    return fw::Result::kOk;
}

uint8_t GnssOutConfig::ignored(std::span<const gnss::MsgDesc> catalog) const noexcept
{
    uint8_t count = 0U;
    for (const uint32_t entry : entries_) {
        if (entry != 0U &&
            gnss::findMsg(catalog, static_cast<uint16_t>(entry & kIdMask)) == nullptr) {
            ++count;
        }
    }
    return count;
}

fw::Result GnssOutConfig::encode(std::span<uint8_t> out, size_t &len) const noexcept
{
    const auto end = std::ranges::find(entries_, 0U);
    const auto count = static_cast<size_t>(end - entries_.begin()); // 有界且非负。
    const size_t payload = kHeaderBytes + kWordBytes * count;
    if (out.size() < payload + kWordBytes) {
        return fw::Result::kNoSpace;
    }
    out[0] = kCurrentVersion;
    out[1] = static_cast<uint8_t>(count); // 不超过 kMaxEntries。
    for (size_t i = 0U; i < count; ++i) {
        writeWord(out.subspan(kHeaderBytes + kWordBytes * i), entries_[i]);
    }
    writeWord(out.subspan(payload), demux::crc::crc32Novatel(out.first(payload)));
    len = payload + kWordBytes;
    return fw::Result::kOk;
}

fw::Result GnssOutConfig::decode(std::span<const uint8_t> in, GnssOutConfig &out) noexcept
{
    if (in.size() < kHeaderBytes + kWordBytes || in[0] != kCurrentVersion || in[1] > kMaxEntries) {
        return fw::Result::kInvalidArg;
    }
    const size_t payload = kHeaderBytes + kWordBytes * in[1];
    if (in.size() != payload + kWordBytes ||
        readWord(in.subspan(payload)) != demux::crc::crc32Novatel(in.first(payload))) {
        return fw::Result::kInvalidArg;
    }
    GnssOutConfig parsed{};
    for (size_t i = 0U; i < in[1]; ++i) {
        const uint32_t entry = readWord(in.subspan(kHeaderBytes + i * kWordBytes));
        const auto id = static_cast<uint16_t>(entry & kIdMask); // ID 仅占低 12 位。
        if (parsed.period(id).has_value() || !fw::isOk(parsed.set(id, entry >> kIdBits))) {
            return fw::Result::kInvalidArg;
        }
    }
    out = parsed;
    return fw::Result::kOk;
}

fw::Result GnssOutConfig::migrate(std::span<const uint8_t> in, uint8_t rateHz, bool gsv,
                                  GnssOutConfig &out) noexcept
{
    if (in.size() != kLegacyBlobBytes || in[0] != 1U || (in[1] & ~kGnssOutMaskAll) != 0U) {
        return fw::Result::kInvalidArg;
    }
    constexpr std::array kLegacyMessages{
        gnss::OutputMsg::kGga, gnss::OutputMsg::kSatsInfo, gnss::OutputMsg::kHeading,
        gnss::OutputMsg::kGst, gnss::OutputMsg::kRmc,      gnss::OutputMsg::kGsa,
    };
    GnssOutConfig parsed{};
    for (size_t i = 0U; i < kLegacyMessages.size(); ++i) {
        const auto msg = kLegacyMessages[i];
        const bool enabled = (in[1] & (1U << i)) != 0U;
        const auto interval = std::bit_cast<int8_t>(in[kHeaderBytes + i]);
        if (enabled && interval == 0) {
            return fw::Result::kInvalidArg;
        }
        const bool followedRate =
            interval == 1 && (msg == gnss::OutputMsg::kGga || msg == gnss::OutputMsg::kGst ||
                              msg == gnss::OutputMsg::kRmc);
        const uint32_t periodMs = !enabled ? 0U
                                  : followedRate
                                      ? epochMs(rateHz)
                                      : core::services::GnssService::intervalToPeriodMs(interval);
        if (!fw::isOk(parsed.set(gnss::outputMsgId(msg), periodMs))) {
            return fw::Result::kInvalidArg;
        }
        // v1 的卫星周期由 SATSINFOA 槽和独立 gnss/gsv 开关共同决定。
        if (msg == gnss::OutputMsg::kSatsInfo &&
            !fw::isOk(parsed.set(gnss::outputMsgId(gnss::OutputMsg::kGsv), gsv ? periodMs : 0U))) {
            return fw::Result::kInvalidArg;
        }
    }
    out = parsed;
    return fw::Result::kOk;
}

std::span<const gnss::MsgDesc> outputCatalog(gnss::Model model) noexcept
{
    const auto *receiver = gnss::receiverFor(gnss::familyOf(model));
    return receiver == nullptr ? std::span<const gnss::MsgDesc>{}
                               : receiver->forModel(model).catalog(model);
}

const gnss::MsgDesc *findOutputName(std::span<const gnss::MsgDesc> catalog,
                                    std::string_view name) noexcept
{
    const auto found = std::ranges::find_if(catalog, [name](const gnss::MsgDesc &desc) {
        return std::ranges::equal(name, desc.name, {}, upperAscii, upperAscii);
    });
    return found == catalog.end() ? nullptr : &*found;
}

bool parseOutputPeriod(std::string_view text, uint32_t &periodMs) noexcept
{
    if (text == "default") {
        periodMs = kUseOutputDefault;
        return true;
    }
    constexpr uint32_t kDecimalBase = 10U;
    constexpr size_t kMaxSecondDigits = 3U;
    constexpr std::array<uint32_t, 3U> kFractionScale{100U, 10U, 1U};
    const size_t dot = std::min(text.find('.'), text.size());
    if (dot == 0U || dot > kMaxSecondDigits) {
        return false;
    }
    uint32_t seconds = 0U;
    for (size_t i = 0U; i < dot; ++i) {
        const char ch = text[i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        seconds = seconds * kDecimalBase + static_cast<uint32_t>(ch - '0');
    }
    uint32_t fraction = 0U;
    if (dot != text.size()) {
        const size_t digits = text.size() - dot - 1U;
        if (digits == 0U || digits > kFractionScale.size()) {
            return false;
        }
        for (size_t i = 0U; i < digits; ++i) {
            const char ch = text[dot + 1U + i];
            if (ch < '0' || ch > '9') {
                return false;
            }
            fraction += static_cast<uint32_t>(ch - '0') * kFractionScale[i];
        }
    }
    const uint32_t ms = seconds * kOneSecondMs + fraction;
    if (ms > kMaxOutputPeriodMs) {
        return false;
    }
    periodMs = ms;
    return true;
}

std::string_view formatOutputPeriod(uint32_t periodMs, std::span<char> out) noexcept
{
    const auto whole = static_cast<unsigned long>(periodMs / kOneSecondMs);
    const auto fraction = static_cast<unsigned long>(periodMs % kOneSecondMs);
    const int written = fraction == 0U
                            ? std::snprintf(out.data(), out.size(), "%lu", whole)
                            : std::snprintf(out.data(), out.size(), "%lu.%03lu", whole, fraction);
    if (written <= 0 || static_cast<size_t>(written) >= out.size()) {
        return {};
    }
    auto len = static_cast<size_t>(written); // snprintf 已检查为缓冲内的正长度。
    if (fraction != 0U) {
        while (out[len - 1U] == '0') {
            --len;
        }
    }
    return {out.data(), len};
}

uint32_t defaultOutputPeriod(const gnss::MsgDesc &desc, gnss::Model model, uint8_t rateHz) noexcept
{
    if (model == gnss::Model::kZedF9p && desc.cls == gnss::MsgClass::kNmea) {
        return (desc.defaultPeriodMs / kOneSecondMs) * epochMs(rateHz);
    }
    return desc.defaultPeriodMs;
}

/** @brief 检查周期是否可由接收机调度。 @param desc: 目录项。 @param model: 型号。 @param rateHz: 定位频率。 @param ms: 周期。 @retval 是否可直接使用。 */
static bool isWirePeriod(const gnss::MsgDesc &desc, gnss::Model model, uint8_t rateHz,
                         uint32_t ms) noexcept
{
    if (model == gnss::Model::kCm680 && desc.id == gnss::outputMsgId(gnss::OutputMsg::kGsa)) {
        // CM680 的实机回归记录表明 GSA 亚秒设置会被拒绝。
        return ms == 0U || ms >= kOneSecondMs;
    }
    if (model == gnss::Model::kZedF9p) {
        const uint32_t epoch = epochMs(rateHz);
        return ms % epoch == 0U && ms / epoch <= UINT8_MAX;
    }
    return true;
}

bool allowsOutputPeriod(const gnss::MsgDesc &desc, gnss::Model model, uint8_t rateHz,
                        uint32_t periodMs) noexcept
{
    return isWirePeriod(desc, model, rateHz, periodMs) &&
           (periodMs == defaultOutputPeriod(desc, model, rateHz) ||
            std::ranges::find(desc.periodsMs, periodMs) != desc.periodsMs.end());
}

OutputPeriodOptions outputPeriodOptions(const gnss::MsgDesc &desc, gnss::Model model,
                                        uint8_t rateHz) noexcept
{
    OutputPeriodOptions options{};
    for (const auto period : desc.periodsMs) {
        if (isWirePeriod(desc, model, rateHz, period) && options.count < options.values.size()) {
            options.values[options.count++] = period;
        }
    }
    const uint32_t def = defaultOutputPeriod(desc, model, rateHz);
    if (isWirePeriod(desc, model, rateHz, def) &&
        std::ranges::find(options.view(), def) == options.view().end() &&
        options.count < options.values.size()) {
        options.values[options.count++] =
            static_cast<uint16_t>(def); // 来自 uint16_t 的目录默认值。
        std::ranges::sort(std::span{options.values}.first(options.count));
    }
    return options;
}

uint32_t resolveOutputPeriod(const GnssOutConfig &cfg, const gnss::MsgDesc &desc, gnss::Model model,
                             uint8_t rateHz) noexcept
{
    const uint32_t request = cfg.period(desc.id).value_or(defaultOutputPeriod(desc, model, rateHz));
    if (allowsOutputPeriod(desc, model, rateHz, request)) {
        return request;
    }
    // 保留原始 NVS 覆盖。优先选取不快于请求的周期，超出上限时保持报文开启。
    const auto options = outputPeriodOptions(desc, model, rateHz);
    const auto periods = options.view();
    const auto slower = std::ranges::lower_bound(periods, request);
    if (slower != periods.end()) {
        return *slower;
    }
    return periods.empty() ? 0U : periods.back();
}

gnss::OutputPlan makeOutputPlan(const GnssOutConfig &out, gnss::Model model, uint8_t rateHz,
                                uint8_t port) noexcept
{
    gnss::OutputPlan plan{.port = port,
                          .rateHz = std::max(rateHz, uint8_t{1U}),
                          .useConfiguredPort = true,
                          .catalogManaged = true};
    for (const auto &desc : outputCatalog(model)) {
        const size_t slot = gnss::catalogSlot(desc.id);
        if (slot >= gnss::kCatalogNonRtcmCount) {
            continue; // RTCM 由基站模式机开启。
        }
        const uint32_t periodMs = resolveOutputPeriod(out, desc, model, plan.rateHz);
        const auto msg = gnss::outputMsgForId(desc.id);
        if (msg != gnss::OutputMsg::kNone) {
            plan.periodMs[static_cast<size_t>(msg)] = periodMs;
        } else {
            plan.extraPeriodMs[slot - gnss::kLegacyOutputMsgCount] = periodMs;
        }
    }
    return plan;
}

/**
 * @brief 绑定外供最新帧缓冲并清零长度与统计；buf 须非空且 ≥ kGnssLatestTotalBytes。线程安全：仅启动前。
 * @param buf: 外供缓存，生命周期覆盖读写者
 * @retval kOk 缓存已绑定并清零统计
 * @retval kInvalidArg 缓冲为空或不足 kGnssLatestTotalBytes
 * @note 仅启动前单线程调用；内部使用已绑定锁，非 ISR。
 */
fw::Status GnssLatestCache::init(std::span<uint8_t> buf) noexcept
{
    if ((buf.data() == nullptr) || (buf.size() < kGnssLatestTotalBytes)) {
        return fw::Status::kInvalidArg;
    }
    const fw::LockGuard guard(lock_);
    buf_ = buf.first(kGnssLatestTotalBytes);
    lengths_.fill(0U);
    updates_.fill(0U);
    oversize_drops_.fill(0U);
    query_oversize_.fill(0U);
    return fw::Status::kOk;
}

bool GnssLatestCache::update(uint8_t typeIdx, std::span<const uint8_t> frame) noexcept
{
    if ((typeIdx >= kGnssLatestTypeCount) || kGnssLatestCaps[typeIdx] == 0U || frame.empty()) {
        return false;
    }
    const size_t cap = kGnssLatestCaps[typeIdx];
    const size_t ofs = kGnssLatestOffsets[typeIdx];
    const fw::LockGuard guard(lock_);
    if (buf_.size() < kGnssLatestTotalBytes) {
        return false;
    }
    if (frame.size() > cap) {
        ++oversize_drops_[typeIdx];
        return false;
    }
    // 非零长度标记正文槽所属类型，长帧也使共享槽里另一类型的旧正文失效。
    if (typeIdx == kSatsInfoSlot) {
        lengths_[kNavSatSlot] = 0U;
    } else if (typeIdx == kNavSatSlot) {
        lengths_[kSatsInfoSlot] = 0U;
    }
    if (frame.size() <= kGnssMaxQueryBytes) {
        const auto slotDst = buf_.subspan(ofs, frame.size());
        std::memcpy(slotDst.data(), frame.data(), frame.size());
    }
    lengths_[typeIdx] = static_cast<uint16_t>(frame.size());
    max_lengths_[typeIdx] = std::max(max_lengths_[typeIdx], lengths_[typeIdx]);
    ++updates_[typeIdx];
    return true;
}

/** @brief 记录超长 NAV-SAT，保留共享槽的有效内容。 */
void GnssLatestCache::noteNavSatOversize() noexcept
{
    const fw::LockGuard guard(lock_);
    ++oversize_drops_[kNavSatSlot];
}

/** @brief 使上一次接收机探测留下的共享帧失效。 */
void GnssLatestCache::invalidateSharedFrames() noexcept
{
    const fw::LockGuard guard(lock_);
    lengths_[kSatsInfoSlot] = 0U;
    lengths_[kNavSatSlot] = 0U;
}

core::services::GnssQueryResult GnssLatestCache::query(uint8_t typeIdx,
                                                       std::span<uint8_t> dst) noexcept
{
    if (typeIdx >= kGnssLatestTypeCount || kGnssLatestCaps[typeIdx] == 0U) {
        return {};
    }
    const size_t ofs = kGnssLatestOffsets[typeIdx];
    const fw::LockGuard guard(lock_);
    if (buf_.size() < kGnssLatestTotalBytes) {
        return {};
    }
    const size_t len = lengths_[typeIdx];
    if (len == 0U) {
        return {};
    }
    if ((len > kGnssMaxQueryBytes) || (len > dst.size())) {
        ++query_oversize_[typeIdx];
        return {.ok = false, .oversize = true, .len = 0U};
    }
    const auto slotSrc = buf_.subspan(ofs, len);
    std::memcpy(dst.data(), slotSrc.data(), len);
    return {.ok = true, .oversize = false, .len = len};
}

std::array<uint16_t, kGnssLatestTypeCount> GnssLatestCache::maxLengths() const noexcept
{
    const fw::LockGuard guard(lock_);
    return max_lengths_;
}

void GnssLatestCache::resetPeaks() noexcept
{
    const fw::LockGuard guard(lock_);
    max_lengths_.fill(0U);
    oversize_drops_.fill(0U);
    query_oversize_.fill(0U);
}

std::array<GnssLatestSlotStats, kGnssLatestTypeCount> GnssLatestCache::snapshot() const noexcept
{
    std::array<GnssLatestSlotStats, kGnssLatestTypeCount> out{};
    const fw::LockGuard guard(lock_);
    for (size_t i = 0; i < kGnssLatestTypeCount; ++i) {
        out[i].len = lengths_[i];
        out[i].cap = static_cast<uint16_t>(kGnssLatestCaps[i]);
        out[i].updates = updates_[i];
        out[i].oversizeDrops = oversize_drops_[i];
        out[i].queryOversize = query_oversize_[i];
    }
    return out;
}

void GnssAppSubState::setSubscription(
    uint32_t activeMask, const std::array<uint32_t, kGnssAppMsgCount> &periodsMs) noexcept
{
    const fw::LockGuard guard(lock_);
    state_.activeMask = activeMask;
    state_.periodsMs = periodsMs;
}

void GnssAppSubState::addTxSent(uint8_t typeIdx) noexcept
{
    if (typeIdx >= kGnssAppMsgCount) {
        return;
    }
    const fw::LockGuard guard(lock_);
    ++state_.txSent[typeIdx];
}

void GnssAppSubState::addSkipped(const std::array<uint32_t, kGnssAppMsgCount> &counts) noexcept
{
    if (std::all_of(counts.begin(), counts.end(), [](uint32_t count) { return count == 0U; })) {
        return;
    }
    const fw::LockGuard guard(lock_);
    for (size_t i = 0U; i < counts.size(); ++i) {
        state_.skipped[i] += counts[i];
    }
}

void GnssAppSubState::addRingOversize(uint8_t typeIdx) noexcept
{
    if (typeIdx >= kGnssAppMsgCount) {
        return;
    }
    const fw::LockGuard guard(lock_);
    ++state_.ringOversize[typeIdx];
}

void GnssAppSubState::setQueryOversizeTotal(uint32_t total) noexcept
{
    const fw::LockGuard guard(lock_);
    state_.queryOversizeTotal = total;
}

GnssAppSubSnapshot GnssAppSubState::snapshot() const noexcept
{
    const fw::LockGuard guard(lock_);
    return state_;
}

} // namespace app::data
