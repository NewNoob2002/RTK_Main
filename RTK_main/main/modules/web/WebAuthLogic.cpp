#include "modules/web/WebAuthLogic.hpp"

#include <algorithm>
#include <limits>

namespace app::web_auth {
namespace {
constexpr std::string_view kHex = "0123456789abcdef";
constexpr size_t kHexBase = 16U;
constexpr uint8_t kVersion = 1U;
constexpr uint16_t kMinIterations = 1000U;
constexpr size_t kHeaderReservedAt = 1U;
constexpr size_t kLengthAt = 2U;
constexpr size_t kUserLengthAt = 4U;
constexpr size_t kUserAt = 5U;
constexpr size_t kSaltAt = kUserAt + kUserMax + 1U;
constexpr size_t kHashAt = kSaltAt + Salt{}.size();
constexpr size_t kIterationsAt = kHashAt + Hash{}.size();
constexpr size_t kReservedAt = kIterationsAt + sizeof(uint16_t);
constexpr uint16_t kLowByteMask = 0xffU;
constexpr unsigned kByteBits = 8U;
static_assert(kReservedAt + 1U == kRecordBytes);

/** @brief 去除字段两侧指定的空白。 @param text: 原视图。 @param space: 空白集合。
 * @retval 裁剪后的借用视图。 @note 任意任务，无阻塞。 */
std::string_view trim(std::string_view text, std::string_view space) noexcept
{
    const auto first = text.find_first_not_of(space);
    if (first == std::string_view::npos) {
        return {};
    }
    text.remove_prefix(first);
    text.remove_suffix(text.size() - text.find_last_not_of(space) - 1U);
    return text;
}

/** @brief 写出小端 u16。 @param record: 目标记录。 @param at: 有效字段偏移。
 * @param value: 字段值。 @note 任意任务，无阻塞。 */
void putLe16(Record &record, size_t at, uint16_t value) noexcept
{
    // 掩码和右移均将结果限制到 0..255。
    record[at] = static_cast<uint8_t>(value & kLowByteMask);
    record[at + 1U] = static_cast<uint8_t>(value >> kByteBits); // 高字节范围为 0..255，窄化无损。
}

/** @brief 读取小端 u16。 @param record: 完整记录。 @param at: 有效字段偏移。
 * @retval 字段值。 @note 任意任务，无阻塞。 */
uint16_t readLe16(std::span<const uint8_t> record, size_t at) noexcept
{
    // 两个互不重叠的字节合并后范围为 0..65535。
    return static_cast<uint16_t>(record[at] |
                                 (static_cast<unsigned>(record[at + 1U]) << kByteBits));
}

/** @brief 跳过 JSON 空白并消费指定字符。 @param text: 待读视图。 @param c: 期望字符。
 * @retval 是否匹配。 @note 任意任务，无阻塞。 */
bool take(std::string_view &text, char c) noexcept
{
    constexpr std::string_view kWhitespace = " \t\r\n";
    const auto first = text.find_first_not_of(kWhitespace);
    if (first == std::string_view::npos) {
        text = {};
        return false;
    }
    text.remove_prefix(first);
    if (text.front() != c) {
        return false;
    }
    text.remove_prefix(1U);
    return true;
}

/** @brief 解码可打印 ASCII 的 JSON 转义。 @param text: 反斜杠后的待消费数据。
 * @retval 解码字节或 0。 @note 任意任务，无阻塞。 */
char readEscape(std::string_view &text) noexcept
{
    if (text.empty()) {
        return '\0';
    }
    const char escape = text.front();
    text.remove_prefix(1U);
    if (escape == '"' || escape == '\\' || escape == '/') {
        return escape;
    }
    constexpr size_t kUnicodeDigits = 4U;
    constexpr std::string_view kUpperHex = "0123456789ABCDEF";
    if (escape != 'u' || text.size() < kUnicodeDigits) {
        return '\0';
    }
    size_t value = 0U;
    for (const auto c : std::span{text}.first(kUnicodeDigits)) {
        const auto lower = kHex.find(c);
        const auto digit = lower == std::string_view::npos ? kUpperHex.find(c) : lower;
        if (digit == std::string_view::npos) {
            return '\0';
        }
        value = value * kHexBase + digit;
    }
    text.remove_prefix(kUnicodeDigits);
    // 只有可打印 ASCII （0x20..0x7e）才窄化为 char。
    return value >= ' ' && value <= '~' ? static_cast<char>(value) : '\0';
}

/** @brief 读取一个受限 JSON 字符串。 @param text: 待读视图。 @param out: 含末尾 NUL 的缓冲。
 * @retval 是否成功。 @note 任意任务，无阻塞。 */
bool readString(std::string_view &text, std::span<char> out) noexcept
{
    if (!take(text, '"')) {
        return false;
    }
    size_t used = 0U;
    while (!text.empty()) {
        const char c = text.front();
        text.remove_prefix(1U);
        if (c == '"') {
            out[used] = '\0';
            return true;
        }
        const char decoded = c == '\\' ? readEscape(text) : c;
        if (decoded < ' ' || decoded > '~' || used == out.size() - 1U) {
            return false;
        }
        out[used++] = decoded;
    }
    return false;
}
} // namespace

bool constantTimeEqual(std::span<const std::byte> a, std::span<const std::byte> b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    std::byte difference{};
    for (size_t i = 0U; i < a.size(); ++i) {
        difference |= a[i] ^ b[i];
    }
    return difference == std::byte{};
}

TokenHex encodeToken(const Token &token) noexcept
{
    TokenHex text{};
    for (size_t i = 0U; i < token.size(); ++i) {
        text[i * 2U] = kHex[token[i] / kHexBase];
        text[i * 2U + 1U] = kHex[token[i] % kHexBase];
    }
    return text;
}

bool decodeToken(std::string_view text, Token &out) noexcept
{
    if (text.size() != kTokenHexBytes) {
        return false;
    }
    Token decoded{};
    for (size_t i = 0U; i < decoded.size(); ++i) {
        const auto high = kHex.find(text[i * 2U]);
        const auto low = kHex.find(text[i * 2U + 1U]);
        if (high == std::string_view::npos || low == std::string_view::npos) {
            return false;
        }
        // 两个十六进制位的值都在 0..15。
        decoded[i] = static_cast<uint8_t>(high * kHexBase + low);
    }
    out = decoded;
    return true;
}

std::string_view extractCookie(std::string_view header, std::string_view name) noexcept
{
    constexpr std::string_view kOws = " \t";
    std::string_view result;
    while (!header.empty()) {
        const auto end = header.find(';');
        auto field = header;
        field.remove_suffix(field.size() - std::min(field.size(), end));
        header.remove_prefix(end == std::string_view::npos ? header.size() : end + 1U);
        const auto eq = field.find('=');
        auto key = field;
        key.remove_suffix(key.size() - std::min(key.size(), eq));
        if (trim(key, kOws) != name) {
            continue;
        }
        if (eq == std::string_view::npos || !result.empty()) {
            return {};
        }
        field.remove_prefix(eq + 1U);
        auto value = trim(field, kOws);
        if (value.size() >= 2U && value.front() == '"' && value.back() == '"') {
            value.remove_prefix(1U);
            value.remove_suffix(1U);
        }
        if (value.size() != kTokenHexBytes ||
            value.find_first_not_of(kHex) != std::string_view::npos) {
            return {};
        }
        result = value;
    }
    return result;
}

SessionTable::Created SessionTable::create(const Token &token, uint32_t now,
                                           uint32_t idleMs) noexcept
{
    Created created{};
    size_t count = 0U;
    Slot *vacant = nullptr;
    for (auto &slot : slots_) {
        if (slot.id != 0U && now - slot.lastActiveMs >= idleMs) {
            created.revoked[count++] = slot.id;
            slot = {};
        }
        if (slot.id == 0U && vacant == nullptr) {
            vacant = &slot;
        }
        const bool same = constantTimeEqual(std::as_bytes(std::span{slot.token}),
                                            std::as_bytes(std::span{token}));
        if (same && slot.id != 0U) {
            return created;
        }
    }
    if (vacant == nullptr) {
        vacant = &slots_.front();
        created.revoked[count] = vacant->id;
    }
    // 0 为无效 ID，回绕时跳过仍存活的会话。
    do {
        if (++nextId_ == 0U) {
            ++nextId_;
        }
    } while (std::ranges::any_of(slots_, [this](const Slot &slot) { return slot.id == nextId_; }));
    *vacant = {.id = nextId_, .lastActiveMs = now, .token = token};
    markActive(*vacant, now);
    created.id = nextId_;
    return created;
}

SessionId SessionTable::verify(const Token &token, uint32_t now, uint32_t idleMs) noexcept
{
    Slot *match = nullptr;
    for (auto &slot : slots_) {
        const bool same = constantTimeEqual(std::as_bytes(std::span{slot.token}),
                                            std::as_bytes(std::span{token}));
        if (same && slot.id != 0U) {
            match = &slot;
        }
    }
    if (match == nullptr) {
        return 0U;
    }
    if (now - match->lastActiveMs >= idleMs) {
        *match = {};
        return 0U;
    }
    const auto id = match->id;
    markActive(*match, now);
    return id;
}

bool SessionTable::valid(SessionId id, uint32_t now, uint32_t idleMs) noexcept
{
    for (auto &slot : slots_) {
        if (id != 0U && slot.id == id) {
            if (now - slot.lastActiveMs < idleMs) {
                return true;
            }
            slot = {};
            break;
        }
    }
    return false;
}

bool SessionTable::touch(SessionId id, uint32_t now, uint32_t idleMs) noexcept
{
    if (!valid(id, now, idleMs)) {
        return false;
    }
    for (auto &slot : slots_) {
        if (slot.id == id) {
            markActive(slot, now);
            break;
        }
    }
    return true;
}

void SessionTable::invalidate(SessionId id) noexcept
{
    for (auto &slot : slots_) {
        if (id != 0U && slot.id == id) {
            slot = {};
            return;
        }
    }
}

Revoked SessionTable::invalidateOthers(SessionId keep) noexcept
{
    Revoked revoked{};
    size_t count = 0U;
    for (auto &slot : slots_) {
        if (slot.id != 0U && slot.id != keep) {
            revoked[count++] = slot.id;
            slot = {};
        }
    }
    return revoked;
}

void SessionTable::rotate(SessionId id, const Token &token, uint32_t now) noexcept
{
    for (auto &slot : slots_) {
        if (id != 0U && slot.id == id) {
            slot.token = token;
            markActive(slot, now);
            return;
        }
    }
}

void SessionTable::clear() noexcept
{
    slots_.fill({});
}

void SessionTable::markActive(Slot &slot, uint32_t now) noexcept
{
    const Slot used{.id = slot.id, .lastActiveMs = now, .token = slot.token};
    // slot 为 slots_ 内元素，同一数组内的偏移必在 0..kSessionCapacity-1。
    const auto start = static_cast<size_t>(&slot - slots_.data());
    for (size_t i = start; i + 1U < slots_.size(); ++i) {
        slots_[i] = slots_[i + 1U];
    }
    slots_.back() = used;
}

uint32_t AuthThrottle::retryAfterSeconds(uint32_t now) noexcept
{
    if (failures_ < kMaxFailures) {
        return 0U;
    }
    const uint32_t elapsed = now - lockedAt_;
    if (elapsed >= kLockMs) {
        clear();
        return 0U;
    }
    return (kLockMs - elapsed + kMsPerSecond - 1U) / kMsPerSecond;
}

uint32_t AuthThrottle::failure(uint32_t now) noexcept
{
    if (retryAfterSeconds(now) != 0U) {
        return 0U;
    }
    ++failures_;
    if (failures_ == kMaxFailures) {
        lockedAt_ = now;
    }
    return kMaxFailures - failures_;
}

void AuthThrottle::clear() noexcept
{
    failures_ = 0U;
    lockedAt_ = 0U;
}

bool AuthThrottle::idle(uint32_t now) noexcept
{
    return retryAfterSeconds(now) == 0U && failures_ == 0U;
}

uint32_t PeerThrottle::retryAfterSeconds(PeerAddr peer, RequestKind kind, uint32_t now) noexcept
{
    auto *entry = find(peer);
    return entry != nullptr ? entry->of(kind).retryAfterSeconds(now) : 0U;
}

uint32_t PeerThrottle::failure(PeerAddr peer, RequestKind kind, uint32_t now) noexcept
{
    auto &entry = peer == kUnknownPeer ? unknown_ : claim(peer, now);
    entry.lastActiveMs = now;
    return entry.of(kind).failure(now);
}

void PeerThrottle::clear(PeerAddr peer, RequestKind kind) noexcept
{
    if (auto *entry = find(peer); entry != nullptr) {
        entry->of(kind).clear();
    }
}

void PeerThrottle::clear() noexcept
{
    entries_ = {};
    unknown_ = {};
}

PeerThrottle::Entry *PeerThrottle::find(PeerAddr peer) noexcept
{
    if (peer == kUnknownPeer) {
        return &unknown_;
    }
    const auto it = std::ranges::find(entries_, peer, &Entry::peer);
    return it != entries_.end() ? &*it : nullptr;
}

PeerThrottle::Entry &PeerThrottle::claim(PeerAddr peer, uint32_t now) noexcept
{
    if (auto *entry = find(peer); entry != nullptr) {
        return *entry;
    }
    Entry *victim = nullptr;
    bool victimIdle = false;
    for (auto &entry : entries_) {
        if (entry.peer == kUnknownPeer) {
            victim = &entry;
            break;
        }
        const bool idle = entry.login.idle(now) && entry.password.idle(now);
        // 用差值比较活动时间，单调毫秒回绕后仍能选出最久未活动项。
        if (victim == nullptr || (idle && !victimIdle) ||
            (idle == victimIdle && now - entry.lastActiveMs > now - victim->lastActiveMs)) {
            victim = &entry;
            victimIdle = idle;
        }
    }
    *victim = Entry{.peer = peer};
    return *victim;
}

Record serialize(const Credential &credential) noexcept
{
    Record record{};
    record.front() = kVersion;
    static_assert(kRecordBytes <= std::numeric_limits<uint16_t>::max());
    putLe16(record, kLengthAt, kRecordBytes);
    size_t length = 0U;
    for (const char c : credential.user) {
        if (c == '\0' || length == kUserMax) {
            break;
        }
        // 合法用户名只含可打印 ASCII，范围 0x20..0x7e。
        record[kUserAt + length++] = static_cast<uint8_t>(c);
    }
    // 上方循环保证长度不超过 31。
    record[kUserLengthAt] = static_cast<uint8_t>(length);
    std::ranges::copy(credential.salt, &record[kSaltAt]);
    std::ranges::copy(credential.hash, &record[kHashAt]);
    putLe16(record, kIterationsAt, credential.iterations);
    return record;
}

bool deserialize(std::span<const uint8_t> record, Credential &out) noexcept
{
    if (record.size() != kRecordBytes || record.front() != kVersion ||
        readLe16(record, kLengthAt) != kRecordBytes || record[kHeaderReservedAt] != 0U ||
        record[kReservedAt] != 0U) {
        return false;
    }
    const size_t length = record[kUserLengthAt];
    const uint16_t iterations = readLe16(record, kIterationsAt);
    if (length == 0U || length > kUserMax || iterations < kMinIterations) {
        return false;
    }
    Credential decoded{};
    for (size_t i = 0U; i < decoded.user.size(); ++i) {
        const uint8_t c = record[kUserAt + i];
        if (i < length ? c < ' ' || c > '~' : c != 0U) {
            return false;
        }
        // 上方校验保证 c 为 0 或 0x20..0x7e。
        decoded.user[i] = static_cast<char>(c);
    }
    std::ranges::copy(record.subspan(kSaltAt, decoded.salt.size()), decoded.salt.begin());
    std::ranges::copy(record.subspan(kHashAt, decoded.hash.size()), decoded.hash.begin());
    decoded.iterations = iterations;
    out = decoded;
    return true;
}

bool parseRequest(std::string_view body, RequestKind kind, SecretPair &out) noexcept
{
    out = {};
    if (body.size() > kBodyMax || !take(body, '{')) {
        return false;
    }
    const bool login = kind == RequestKind::kLogin;
    const auto first = login ? "user" : "old";
    const auto second = login ? "pass" : "new";
    bool seenFirst = false;
    bool seenSecond = false;
    do {
        constexpr size_t kKeyBytes = 5U;
        std::array<char, kKeyBytes> key{};
        if (!readString(body, key) || !take(body, ':')) {
            return false;
        }
        const std::string_view name{key.data()};
        if (name == first && !seenFirst) {
            seenFirst = true;
            const auto target =
                std::span{out.first}.first(login ? kUserMax + 1U : out.first.size());
            if (!readString(body, target)) {
                return false;
            }
        } else if (name == second && !seenSecond) {
            seenSecond = true;
            if (!readString(body, out.second)) {
                return false;
            }
        } else {
            return false;
        }
    } while (take(body, ','));
    return seenFirst && seenSecond && take(body, '}') && trim(body, " \r\t\n").empty();
}

} // namespace app::web_auth
