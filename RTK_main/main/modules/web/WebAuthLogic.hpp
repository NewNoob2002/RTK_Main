#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace app::web_auth {

inline constexpr size_t kUserMax = 31U;
inline constexpr size_t kPasswordMin = 6U;
inline constexpr size_t kPasswordMax = 63U;
inline constexpr uint16_t kIterations = 4096U;
inline constexpr size_t kBodyMax = 288U; // 两个 63 字节字段在 JSON 中全部转义引号或反斜杠仍可提交。
inline constexpr size_t kTokenBytes = 16U;
inline constexpr size_t kTokenHexBytes = kTokenBytes * 2U;
inline constexpr size_t kSessionCapacity = 4U;
inline constexpr uint32_t kMsPerSecond = 1000U;
inline constexpr std::string_view kCookieName = "rtk_sid";

using Token = std::array<uint8_t, kTokenBytes>;
using TokenHex = std::array<char, kTokenHexBytes + 1U>;
using SessionId = uint32_t;
using Revoked = std::array<SessionId, kSessionCapacity>; // 0 表示无会话。

/** @brief 比较相同公开长度的字节序列，耗时不依赖其内容。 @param a: 左序列。
 * @param b: 右序列。 @retval 是否相同。 @note 任意任务，无阻塞，无共享状态。 */
[[nodiscard]] bool constantTimeEqual(std::span<const std::byte> a,
                                     std::span<const std::byte> b) noexcept;

/** @brief 编码小写十六进制 token。 @param token: 随机字节。
 * @retval NUL 结尾文本。 @note 任意任务，无阻塞。 */
[[nodiscard]] TokenHex encodeToken(const Token &token) noexcept;

/** @brief 解码定长小写十六进制 token。 @param text: 文本。 @param out: 成功时写入 token。
 * @retval 是否解码成功。 @note 任意任务，无阻塞。 */
[[nodiscard]] bool decodeToken(std::string_view text, Token &out) noexcept;

/** @brief 提取并校验唯一的会话 Cookie，接受成对引号。 @param header: 完整 Cookie 头。
 * @param name: Cookie 名字。 @retval 借用的有效 hex 文本或空视图。 @note 任意任务，无阻塞。 */
[[nodiscard]] std::string_view extractCookie(std::string_view header,
                                             std::string_view name) noexcept;

class SessionTable final {
public:
    struct Created {
        SessionId id = 0U;
        Revoked revoked{};
    };

    /** @brief 创建新会话，回收过期槽或淘汰 LRU。 @param token: 随机令牌。
     * @param now: 当前单调毫秒。 @param idleMs: 空闲时限。
     * @retval 新 ID（重复 token 时为 0）和回收 ID。 @note 单线程，无阻塞。 */
    [[nodiscard]] Created create(const Token &token, uint32_t now, uint32_t idleMs) noexcept;

    /** @brief 校验 token 并更新活跃时间及顺序。 @param token: 请求令牌。
     * @param now: 当前单调毫秒。 @param idleMs: 空闲时限。
     * @retval 有效 ID 或 0。 @note 单线程，无阻塞。 */
    [[nodiscard]] SessionId verify(const Token &token, uint32_t now, uint32_t idleMs) noexcept;

    /** @brief 检查会话是否存在且未过期。 @param id: 会话 ID。 @param now: 当前单调毫秒。
     * @param idleMs: 空闲时限。 @retval 是否有效。 @note 单线程，无阻塞。 */
    [[nodiscard]] bool valid(SessionId id, uint32_t now, uint32_t idleMs) noexcept;

    /** @brief 在 WS 收到数据时更新会话活跃时间。 @param id: 会话 ID。
     * @param now: 当前单调毫秒。 @param idleMs: 空闲时限。
     * @retval 是否有效。 @note 单线程，无阻塞。 */
    [[nodiscard]] bool touch(SessionId id, uint32_t now, uint32_t idleMs) noexcept;

    /** @brief 吊销指定会话。 @param id: 会话 ID。 @note 单线程，无阻塞。 */
    void invalidate(SessionId id) noexcept;

    /** @brief 吊销除指定会话以外的会话。 @param keep: 保留的 ID。
     * @retval 被吊销的 ID。 @note 单线程，无阻塞。 */
    [[nodiscard]] Revoked invalidateOthers(SessionId keep) noexcept;

    /** @brief 轮换保留会话的 token。 @param id: 已认证会话。 @param token: 新令牌。
     * @param now: 刷新时间。 @note 单线程，无阻塞。在其余会话均已吊销后调用。 */
    void rotate(SessionId id, const Token &token, uint32_t now) noexcept;

    /** @brief 清空表。 @note 单线程，无阻塞。 */
    void clear() noexcept;

private:
    struct Slot {
        SessionId id = 0U;
        uint32_t lastActiveMs = 0U;
        Token token{};
    };

    /** @brief 把已使用槽移动到队尾。 @param slot: 表内槽引用。
     * @param now: 当前单调毫秒。 @note 单线程，无阻塞。 */
    void markActive(Slot &slot, uint32_t now) noexcept;

    std::array<Slot, kSessionCapacity> slots_{}; // 从最久未使用到最近使用。
    SessionId nextId_ = 0U;
};

class AuthThrottle final {
public:
    static constexpr uint32_t kMaxFailures = 5U;
    static constexpr uint32_t kLockMs = 30U * kMsPerSecond;

    /** @brief 返回剩余锁定秒数，向上取整，过期时清零失败数。 @param now: 当前单调毫秒。
     * @retval 0 或 1..30 秒。 @note 单线程，无阻塞。 */
    [[nodiscard]] uint32_t retryAfterSeconds(uint32_t now) noexcept;

    /** @brief 记录一次失败，必要时进入锁定。 @param now: 当前单调毫秒。
     * @retval 剩余尝试次数。 @note 单线程，无阻塞；锁定期调用不延长锁定。 */
    [[nodiscard]] uint32_t failure(uint32_t now) noexcept;

    /** @brief 清零失败计数。 @note 单线程，无阻塞。 */
    void clear() noexcept;

    /** @brief 判断是否无失败记录，过期锁定先清零。 @param now: 当前单调毫秒。
     * @retval 是否空闲。 @note 单线程，无阻塞。 */
    [[nodiscard]] bool idle(uint32_t now) noexcept;

private:
    uint32_t failures_ = 0U;
    uint32_t lockedAt_ = 0U;
};

enum class RequestKind : uint8_t { kLogin, kPassword };

using PeerAddr = uint32_t;                   // IPv4 地址原始字节（网络序），仅作比较键。
inline constexpr PeerAddr kUnknownPeer = 0U; // 0.0.0.0 不会是 TCP 对端，用作“未知对端”。
inline constexpr size_t kThrottlePeers = 8U;

/** 按来源 IPv4 分别限流登录与改密，防止单个客户端把整机管理员锁在门外。
 * 固定 8 项表，不分配堆；取不到对端地址的请求共用一个不会被淘汰的未知槽，仍然限流。 */
class PeerThrottle final {
public:
    /** @brief 返回该对端该类请求的剩余锁定秒数。 @param peer: 对端地址或 kUnknownPeer。
     * @param kind: 登录或改密。 @param now: 当前单调毫秒。
     * @retval 0 或 1..30 秒。 @note 单线程，无阻塞；不占用新表项。 */
    [[nodiscard]] uint32_t retryAfterSeconds(PeerAddr peer, RequestKind kind,
                                             uint32_t now) noexcept;

    /** @brief 记录一次失败，表满时淘汰空闲优先、最久未活动的项。 @param peer: 对端地址。
     * @param kind: 登录或改密。 @param now: 当前单调毫秒。
     * @retval 剩余尝试次数。 @note 单线程，无阻塞。 */
    [[nodiscard]] uint32_t failure(PeerAddr peer, RequestKind kind, uint32_t now) noexcept;

    /** @brief 清零该对端该类请求的计数。 @param peer: 对端地址。 @param kind: 登录或改密。
     * @note 单线程，无阻塞。 */
    void clear(PeerAddr peer, RequestKind kind) noexcept;

    /** @brief 清空全部表项。 @note 单线程，无阻塞。 */
    void clear() noexcept;

private:
    struct Entry {
        PeerAddr peer = kUnknownPeer; // 表内 kUnknownPeer 表示空槽。
        uint32_t lastActiveMs = 0U;
        AuthThrottle login{};
        AuthThrottle password{};

        /** @brief 选取计数维度。 @param kind: 登录或改密。 @retval 对应计数器。
         * @note 单线程，无阻塞。 */
        [[nodiscard]] AuthThrottle &of(RequestKind kind) noexcept
        {
            return kind == RequestKind::kLogin ? login : password;
        }
    };

    /** @brief 查找已有项。 @param peer: 对端地址。 @retval 表项或空。 @note 单线程，无阻塞。 */
    [[nodiscard]] Entry *find(PeerAddr peer) noexcept;

    /** @brief 查找或占用表项。 @param peer: 已知对端地址。 @param now: 当前单调毫秒。
     * @retval 表项。 @note 单线程，无阻塞。 */
    [[nodiscard]] Entry &claim(PeerAddr peer, uint32_t now) noexcept;

    std::array<Entry, kThrottlePeers> entries_{};
    Entry unknown_{};
};

inline constexpr size_t kRecordBytes = 88U;
using Record = std::array<uint8_t, kRecordBytes>;
using Salt = std::array<uint8_t, 16U>;
using Hash = std::array<uint8_t, 32U>;

struct Credential {
    std::array<char, kUserMax + 1U> user{};
    Salt salt{};
    Hash hash{};
    uint16_t iterations = kIterations;
};

struct SecretPair {
    std::array<char, kPasswordMax + 1U> first{};
    std::array<char, kPasswordMax + 1U> second{};
};

/** @brief 序列化凭据为版本 1 小端记录。 @param credential: 内部有效凭据。
 * @retval 88 字节记录。 @note 任意任务，无阻塞。 */
[[nodiscard]] Record serialize(const Credential &credential) noexcept;

/** @brief 验证并解码版本 1 记录。 @param record: 读出的字节。 @param out: 成功时写入凭据。
 * @retval 是否有效。 @note 任意任务，无阻塞。 */
[[nodiscard]] bool deserialize(std::span<const uint8_t> record, Credential &out) noexcept;

/** @brief 严格读取两个已知的 JSON 字符串字段。 @param body: 完整定长正文。
 * @param kind: 登录或改密。 @param out: 解析输出，成功时字符串均以 NUL 结尾。
 * @retval 语法、字段及缓冲边界是否合法。 @note 任意任务，无阻塞。 */
[[nodiscard]] bool parseRequest(std::string_view body, RequestKind kind, SecretPair &out) noexcept;

/** @brief 校验新密码长度和可打印 ASCII 字节。 @param password: 新密码。
 * @retval 是否符合规则。 @note 任意任务，无阻塞。 */
[[nodiscard]] constexpr bool validPassword(std::string_view password) noexcept
{
    if (password.size() < kPasswordMin || password.size() > kPasswordMax) {
        return false;
    }
    for (const char c : password) {
        if (c < ' ' || c > '~') {
            return false;
        }
    }
    return true;
}

} // namespace app::web_auth
