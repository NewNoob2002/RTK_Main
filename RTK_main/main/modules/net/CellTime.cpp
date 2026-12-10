// 解析 EC600U 的网络 UTC，并在 kNet 驻网期间调度采样。
// 纯解析无共享状态；调度与回调在 kNet 串行执行，无堆分配。
#include "modules/net/CellTime.hpp"

#include <charconv>

#include "cellular/AtEngine.hpp"
#include "cellular/AtParse.hpp"
#include "support/UtcTime.hpp"

namespace app::net {
namespace {
constexpr std::string_view kQltsPrefix = "+QLTS:";
constexpr std::string_view kWhitespace = " \t\r\n\v\f";
constexpr size_t kDateTimeLength = 19U;

/**
 * @brief 读取固定宽度的无符号十进制字段。
 * @param digits: 已切出的字段视图。
 * @param[out] value: 解析后的数值。
 * @retval 整个字段恰好包含可表示的十进制数字时为真。
 * @note 纯函数，线程及 ISR 安全。
 */
bool readDecimal(std::string_view digits, uint16_t &value) noexcept
{
    const auto *end = digits.data() + digits.size();
    const auto result = std::from_chars(digits.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

/**
 * @brief 校验可选的时区和 DST 元数据。
 * @param suffix: 日期时间之后、闭引号之前的文本。
 * @retval 后缀合法时为真。
 * @note 纯函数；时区以 15 分钟为单位，偏移绝对值上限为 14 小时。
 */
bool validSuffix(std::string_view suffix) noexcept
{
    if (suffix.starts_with('+') || suffix.starts_with('-')) {
        constexpr uint16_t kMaxQuarterHours = 14U * 4U;
        uint16_t offset{};
        if (suffix.size() < 3U || !readDecimal(cellular::subview(suffix, 1U, 2U), offset) ||
            offset > kMaxQuarterHours) {
            return false;
        }
        suffix.remove_prefix(3U);
    }
    return suffix.empty() ||
           (suffix.size() == 2U && suffix[0] == ',' && suffix[1] >= '0' && suffix[1] <= '9');
}
} // namespace

std::optional<uint64_t> parseQltsUtcMs(std::string_view line) noexcept
{
    if (!line.starts_with(kQltsPrefix)) {
        return std::nullopt;
    }
    line.remove_prefix(kQltsPrefix.size());
    const auto first = line.find_first_not_of(" \t");
    const auto last = line.find_last_not_of(kWhitespace);
    if (first == std::string_view::npos || last == std::string_view::npos || last <= first ||
        line[first] != '"' || line[last] != '"') {
        return std::nullopt;
    }
    const auto utc = cellular::subview(line, first + 1U, last - first - 1U);
    if (utc.size() < kDateTimeLength || utc[4] != '/' || utc[7] != '/' || utc[10] != ',' ||
        utc[13] != ':' || utc[16] != ':' || !validSuffix(cellular::subview(utc, kDateTimeLength))) {
        return std::nullopt;
    }

    uint16_t year{}, month{}, day{}, hour{}, minute{}, second{};
    if (!readDecimal(cellular::subview(utc, 0U, 4U), year) ||
        !readDecimal(cellular::subview(utc, 5U, 2U), month) ||
        !readDecimal(cellular::subview(utc, 8U, 2U), day) ||
        !readDecimal(cellular::subview(utc, 11U, 2U), hour) ||
        !readDecimal(cellular::subview(utc, 14U, 2U), minute) ||
        !readDecimal(cellular::subview(utc, 17U, 2U), second)) {
        return std::nullopt;
    }
    // 除年份外均为两位数，窄化到 uint8_t 无损；日期范围由共用转换函数校验。
    const auto epochMs = utcToEpochMs(year, static_cast<uint8_t>(month), static_cast<uint8_t>(day),
                                      static_cast<uint8_t>(hour), static_cast<uint8_t>(minute),
                                      static_cast<uint8_t>(second));
    return epochMs == 0U ? std::nullopt : std::optional<uint64_t>{epochMs};
}

void CellTimeSync::reset() noexcept
{
    epochMs_ = 0U;
    anchorUptimeMs_ = 0U;
    baseMs_ = 0U;
    dueAt_ = 0U;
    fails_ = 0U;
    qltsLines_ = 0U;
    pending_ = false;
    wasReady_ = false;
    candidateValid_ = false;
    hasPendingSample_ = false;
}

void CellTimeSync::poll(cellular::AtEngine &at, uint32_t nowMs, uint64_t nowUptimeMs, bool ready,
                        bool blocked) noexcept
{
    // 已完成待取的样本锚点不得被后续轮询覆盖。
    if (!hasPendingSample_) {
        baseMs_ = nowMs;
        anchorUptimeMs_ = nowUptimeMs;
    }
    if (!ready) {
        wasReady_ = false;
        return;
    }
    if (!wasReady_) {
        wasReady_ = true;
        dueAt_ = nowMs;
        fails_ = 0U;
    }
    if (pending_ || blocked || at.dead()) {
        return;
    }

    const uint32_t lateMs = nowMs - dueAt_;
    // 同 AtEngine 的 tick 比较方式，调度间隔小于半个 uint32_t 周期。
    if (static_cast<int32_t>(lateMs) < 0 || (at.busy() && lateMs < kStarveMs)) {
        return;
    }

    // 新查询开始前未被取走的旧样本作废，并为本次查询重新锁定时钟对应关系。
    hasPendingSample_ = false;
    baseMs_ = nowMs;
    anchorUptimeMs_ = nowUptimeMs;
    candidateValid_ = false;
    qltsLines_ = 0U;
    pending_ = at.submit({.text = "AT+QLTS=1",
                          .timeoutMs = kCommandTimeoutMs,
                          .onLine = &onLine,
                          .onDone = &onDone,
                          .ctx = this,
                          .matchPrefix = kQltsPrefix},
                         nowMs);
}

bool CellTimeSync::takeSample(CellTimeSample &out) noexcept
{
    if (!hasPendingSample_) {
        return false;
    }
    out = {.epochMs = epochMs_, .anchorUptimeMs = anchorUptimeMs_, .seq = seq_, .valid = true};
    hasPendingSample_ = false;
    return true;
}

void CellTimeSync::onLine(void *ctx, std::string_view line) noexcept
{
    // ctx 来自本对象提交的 AT 命令。
    auto &self = *static_cast<CellTimeSync *>(ctx);
    if (self.pending_ && line.starts_with(kQltsPrefix)) {
        if (self.qltsLines_ < 2U) {
            ++self.qltsLines_;
        }
        const auto epochMs = parseQltsUtcMs(line);
        self.candidateValid_ = epochMs.has_value();
        self.epochMs_ = epochMs.value_or(0U);
    }
}

void CellTimeSync::onDone(void *ctx, const cellular::AtResponse &rsp) noexcept
{
    // ctx 来自本对象提交的 AT 命令。
    auto &self = *static_cast<CellTimeSync *>(ctx);
    if (!self.pending_) {
        return;
    }
    self.pending_ = false;
    // 多行 +QLTS 无法确认哪一行属于本次查询，丢弃并按失败退避。
    if (rsp.result == cellular::AtResult::kOk && self.candidateValid_ && self.qltsLines_ == 1U) {
        self.hasPendingSample_ = true;
        // 响应在上一次 poll 之后到达，用 32 位有符号差换算，回绕后 64 位仍单调。
        const auto sinceBase = static_cast<int32_t>(rsp.nowMs - self.baseMs_);
        self.anchorUptimeMs_ += static_cast<uint64_t>(int64_t{sinceBase});
        ++self.seq_;
        self.fails_ = 0U;
        self.dueAt_ = rsp.nowMs + kRefreshMs;
    } else {
        // 两档退避在第二次失败后饱和，连续失败时不会回绕至短间隔。
        if (self.fails_ < 2U) {
            ++self.fails_;
        }
        self.dueAt_ = rsp.nowMs + (self.fails_ == 1U ? kRetryFastMs : kRetrySlowMs);
    }
}
} // namespace app::net
