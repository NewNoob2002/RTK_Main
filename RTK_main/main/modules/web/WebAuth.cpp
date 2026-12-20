// 账号和会话由启动任务初始化，随后由 core 0 的 httpd 独占。
#include "modules/web/WebModule.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <string_view>

#include "esp_random.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/private/pkcs5.h"

#include "AppContext.hpp"
#include "NvsStore.h"
#include "fw/Log.hpp"
#include "lwip/sockets.h"
#include "modules/storage/StoreWriteGate.hpp"
#include "rtos/EspStatus.hpp"
#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#endif

namespace app {

extern const char kLoginUiGzStart asm("_binary_login_html_gz_start");
extern const char kLoginUiGzEnd asm("_binary_login_html_gz_end");

namespace {
using namespace web_auth;

constexpr auto kDefaultUserText = std::to_array(CONFIG_RTK_WEB_AUTH_DEFAULT_USER);
constexpr auto kDefaultPasswordText = std::to_array(CONFIG_RTK_WEB_AUTH_DEFAULT_PASS);
constexpr size_t kDefaultPasswordMin = 4U;
constexpr uint32_t kIdleMinSeconds = 60U;
constexpr uint32_t kIdleMaxSeconds = 3600U;
constexpr uint32_t kIdleSeconds = CONFIG_RTK_WEB_AUTH_SESSION_IDLE_S;
constexpr uint32_t kReadBudgetMs = 5000U;
constexpr size_t kCookieHeaderMax = 512U;
constexpr std::string_view kCookieSuffix = "; Path=/; HttpOnly; SameSite=Strict";
constexpr auto kStatusOk = "200 OK";
constexpr auto kBadRequest = "400 Bad Request";
constexpr auto kUnauthorized = "401 Unauthorized";
constexpr auto kForbidden = "403 Forbidden";
constexpr auto kInternal = "500 Internal Server Error";
constexpr auto kLocked = "429 Too Many Requests";
constexpr auto kSuccess = R"({"ok":true})";
constexpr auto kFailure = R"({"ok":false,"err":"internal"})";
constexpr auto kNamespace = "auth";
constexpr auto kKey = "web";

static_assert(kDefaultUserText.size() > 1U && kDefaultUserText.size() <= kUserMax + 1U);
static_assert(kDefaultPasswordText.size() > kDefaultPasswordMin &&
              kDefaultPasswordText.size() <= kPasswordMax + 1U);
static_assert(kIdleSeconds >= kIdleMinSeconds && kIdleSeconds <= kIdleMaxSeconds);
constexpr auto kPrintable = [](char c) { return c >= ' ' && c <= '~'; };
static_assert(std::ranges::all_of(std::span{kDefaultUserText}.first(kDefaultUserText.size() - 1U),
                                  kPrintable));
static_assert(std::ranges::all_of(
    std::span{kDefaultPasswordText}.first(kDefaultPasswordText.size() - 1U), kPrintable));

constexpr auto kDefaultPassword = [] {
    std::array<char, kPasswordMax + 1U> out{};
    std::ranges::copy(kDefaultPasswordText, out.begin());
    return out;
}();

using CookieText =
    std::array<char, kCookieName.size() + 1U + kTokenHexBytes + kCookieSuffix.size() + 1U>;

struct Secrets {
    SecretPair fields{};

    /** @brief 初始化定长请求字段。 @note 仅 httpd 线程，无阻塞，非 ISR。 */
    Secrets() noexcept = default;
    Secrets(const Secrets &) = delete;
    Secrets &operator=(const Secrets &) = delete;
    Secrets(Secrets &&) = delete;
    Secrets &operator=(Secrets &&) = delete;

    /** @brief 擦除请求中的密码。 @note 仅 httpd 线程，无阻塞，非 ISR。 */
    ~Secrets() noexcept
    {
        mbedtls_platform_zeroize(&fields, sizeof(fields));
    }
};

enum class BodyResult : uint8_t { kOk, kInvalid, kTooLong, kInterrupted };
enum class Match : uint8_t { kYes, kNo, kError };

/** @brief 发送不缓存的 JSON。 @param req: HTTP 请求。 @param status: HTTP 状态行。
 * @param body: 响应 JSON。 @retval 发送结果。 @note 仅 httpd，可能阻塞，非 ISR。 */
esp_err_t sendJson(httpd_req_t *req, const char *status, std::string_view body) noexcept
{
    auto err = httpd_resp_set_status(req, status);
    if (err == ESP_OK) {
        err = httpd_resp_set_type(req, "application/json");
    }
    if (err == ESP_OK) {
        err = httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    }
    // 调用方只发送小型 JSON（小于 256 B）。
    return err == ESP_OK ? httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()))
                         : err;
}

/** @brief 提前发送响应，存在未消费正文时关闭连接。 @param req: HTTP 请求。
 * @param status: HTTP 状态行。 @param body: 响应 JSON。 @retval 发送结果或 ESP_FAIL。
 * @note 仅 httpd，可能阻塞于发送，非 ISR。 */
esp_err_t rejectUnread(httpd_req_t *req, const char *status, std::string_view body) noexcept
{
    if (req->content_len != 0U) {
        const auto err = httpd_resp_set_hdr(req, "Connection", "close");
        if (err != ESP_OK) {
            return err;
        }
    }
    const auto sent = sendJson(req, status, body);
    return req->content_len != 0U && sent == ESP_OK ? ESP_FAIL : sent;
}

/** @brief 读取有限正文，解析并擦除工作区。 @param req: HTTP 请求。
 * @param scratch: httpd 独占工作区。 @param kind: 解析类型。 @param out: 已解码字段。
 * @retval 读取及解析结果。 @note 仅 httpd，可能阻塞于接收，非 ISR。 */
BodyResult readBody(httpd_req_t *req, std::span<char> scratch, RequestKind kind,
                    SecretPair &out) noexcept
{
    const size_t size = req->content_len;
    if (size == 0U) {
        return BodyResult::kInvalid;
    }
    if (size > kBodyMax || size > scratch.size()) {
        return BodyResult::kTooLong;
    }
    const auto started = rtos::nowMs();
    size_t used = 0U;
    while (used < size) {
        const auto remaining = scratch.subspan(used, size - used);
        const int count = httpd_req_recv(req, remaining.data(), remaining.size());
        if (count <= 0 || rtos::nowMs() - started >= kReadBudgetMs) {
            mbedtls_platform_zeroize(scratch.data(), size);
            return BodyResult::kInterrupted;
        }
        // IDF 返回本次接收的正字节数，范围 1..(size-used)。
        used += static_cast<size_t>(count);
    }
    const bool parsed = parseRequest({scratch.data(), size}, kind, out);
    mbedtls_platform_zeroize(scratch.data(), size);
    return parsed ? BodyResult::kOk : BodyResult::kInvalid;
}

/** @brief 发送正文拒绝响应。 @param req: HTTP 请求。 @param result: 读取失败原因。
 * @retval 发送结果或 ESP_FAIL。 @note 仅 httpd，可能阻塞，非 ISR。 */
esp_err_t bodyError(httpd_req_t *req, BodyResult result) noexcept
{
    if (result == BodyResult::kTooLong) {
        return rejectUnread(req, "413 Payload Too Large", R"({"ok":false,"err":"too_large"})");
    }
    if (result == BodyResult::kInterrupted) {
        return rejectUnread(req, kBadRequest, R"({"ok":false,"err":"bad_request"})");
    }
    return sendJson(req, kBadRequest, R"({"ok":false,"err":"bad_request"})");
}

/** @brief 计算固定长度的 PBKDF2-HMAC-SHA256。 @param password: 可打印 ASCII 密码。
 * @param credential: 盐及迭代计数。 @param hash: 计算输出。
 * @retval 是否成功。 @note 仅 httpd，耗时取决于迭代数，非 ISR。 */
bool derive(std::string_view password, const Credential &credential, Hash &hash) noexcept
{
    // 密码的 char 对象表示按字节传给 mbedTLS。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const auto *bytes = reinterpret_cast<const unsigned char *>(password.data());
    static_assert(Hash{}.size() <= UINT32_MAX);
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256, bytes, password.size(),
                                         credential.salt.data(), credential.salt.size(),
                                         credential.iterations, Hash{}.size(), hash.data()) == 0;
}

/** @brief 校验密码，包括编译期默认密码模式。 @param candidate: 定长零填充输入。
 * @param credential: 缓存凭据。 @param defaults: 是否使用编译期默认密码。
 * @retval 匹配、不匹配或派生错误。 @note 仅 httpd，可能执行密钥派生，非 ISR。 */
Match passwordMatch(std::span<const char, kPasswordMax + 1U> candidate,
                    const Credential &credential, bool defaults) noexcept
{
    if (defaults) {
        return constantTimeEqual(std::as_bytes(candidate),
                                 std::as_bytes(std::span{kDefaultPassword}))
                   ? Match::kYes
                   : Match::kNo;
    }
    Hash hash{};
    const bool derived = derive({candidate.data()}, credential, hash);
    const bool matches = constantTimeEqual(std::as_bytes(std::span{hash}),
                                           std::as_bytes(std::span{credential.hash}));
    mbedtls_platform_zeroize(hash.data(), hash.size());
    return derived ? (matches ? Match::kYes : Match::kNo) : Match::kError;
}

/** @brief 发送锁定时间，必要时关闭带有未读正文的连接。 @param req: HTTP 请求。
 * @param seconds: 剩余秒数。 @param unread: 是否尚未读取正文。
 * @retval 发送结果。 @note 仅 httpd，可能阻塞，非 ISR。 */
esp_err_t replyLocked(httpd_req_t *req, uint32_t seconds, bool unread) noexcept
{
    constexpr size_t kReplyBytes = 64U;
    std::array<char, kReplyBytes> response{};
    const int len = std::snprintf(response.data(), response.size(),
                                  R"({"ok":false,"err":"locked","retry_after":%lu})",
                                  static_cast<unsigned long>(seconds));
    if (len < 0) {
        return ESP_FAIL;
    }
    // 锁定期秒数为 1..30，应答长度已由固定模板及容量限制。
    const std::string_view body{response.data(), static_cast<size_t>(len)};
    return unread ? rejectUnread(req, kLocked, body) : sendJson(req, kLocked, body);
}

/** @brief 取请求对端 IPv4 地址作为限流键。 @param req: HTTP 请求。
 * @retval 地址或 kUnknownPeer。 @note 仅 httpd，无阻塞，非 ISR。 */
PeerAddr peerAddr(httpd_req_t *req) noexcept
{
    const int fd = httpd_req_to_sockfd(req);
    if (fd < 0) {
        return kUnknownPeer;
    }
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    // 取不到 IPv4 对端时退回共享未知槽，仍受限流，不能放行。
    // BSD/lwIP getpeername 需要 sockaddr *，sockaddr_in 为标准 IPv4 地址类型。
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    if (lwip_getpeername(fd, reinterpret_cast<sockaddr *>(&addr), &len) != 0 ||
        len != sizeof(addr) || addr.sin_family != AF_INET) {
        return kUnknownPeer;
    }
    return addr.sin_addr.s_addr;
}

/** @brief 记录一次验证失败并返回剩余次数。 @param req: HTTP 请求。
 * @param throttle: 按对端限流表。 @param peer: 请求对端。 @param kind: 登录或改密。
 * @param status: 凭据不匹配时的状态行。
 * @retval 发送结果。 @note 仅 httpd，可能阻塞，非 ISR。 */
esp_err_t replyInvalid(httpd_req_t *req, PeerThrottle &throttle, PeerAddr peer, RequestKind kind,
                       const char *status) noexcept
{
    const auto now = rtos::nowMs();
    const auto left = throttle.failure(peer, kind, now);
    if (left == 0U) {
        return replyLocked(req, throttle.retryAfterSeconds(peer, kind, now), false);
    }
    constexpr size_t kReplyBytes = 72U;
    std::array<char, kReplyBytes> response{};
    const int len = std::snprintf(response.data(), response.size(),
                                  R"({"ok":false,"err":"invalid_credentials","attempts_left":%lu})",
                                  static_cast<unsigned long>(left));
    // 剩余次数为 1..4，固定模板可完整写入该缓冲。
    return len >= 0 ? sendJson(req, status, {response.data(), static_cast<size_t>(len)}) : ESP_FAIL;
}

/** @brief 写入 Set-Cookie，缓冲须保持到响应发送完成。 @param req: HTTP 请求。
 * @param token: 当前会话令牌。 @param cookie: 响应头缓冲。
 * @retval IDF 设置结果。 @note 仅 httpd，无阻塞，非 ISR。 */
esp_err_t setCookie(httpd_req_t *req, const Token &token, CookieText &cookie) noexcept
{
    const auto hex = encodeToken(token);
    auto end = std::ranges::copy(kCookieName, std::span{cookie}.begin()).out;
    *end++ = '=';
    end = std::copy_n(hex.begin(), kTokenHexBytes, end);
    end = std::ranges::copy(kCookieSuffix, end).out;
    *end = '\0';
    return httpd_resp_set_hdr(req, "Set-Cookie", cookie.data());
}

/** @brief 持久化一次账号更新。 @param credential: 待写入凭据。 @retval NVS 提交结果。
 * @note 仅 httpd，可能阻塞于 NVS，非 ISR。 */
esp_err_t saveCredential(const Credential &credential) noexcept
{
    const store::WriteGuard guard;
    if (!guard.active()) {
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t handle{};
    auto err = nvs_store_open_cfg(kNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    const auto record = serialize(credential);
    err = nvs_set_blob(handle, kKey, record.data(), record.size());
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

/** @brief 删除损坏的单键，保留 auth 命名空间中其他数据。 @retval NVS 提交结果。
 * @note 仅启动任务，可能阻塞于 NVS，非 ISR。 */
esp_err_t eraseCredential() noexcept
{
    const store::WriteGuard guard;
    if (!guard.active()) {
        return ESP_ERR_INVALID_STATE;
    }
    nvs_handle_t handle{};
    auto err = nvs_store_open_cfg(kNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_erase_key(handle, kKey);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

} // namespace

esp_err_t eraseWebAuthNvs() noexcept
{
    const auto err = eraseCredential();
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
}

#if defined(ESP_PLATFORM)
namespace {
struct ResetWork {
    WebModule *module = nullptr;
    SemaphoreHandle_t semaphore = nullptr;
    esp_err_t result = ESP_FAIL;
};
constinit ResetWork s_reset_work{};
constinit StaticSemaphore_t s_reset_semaphore_storage{};
constinit std::atomic<bool> s_reset_in_flight{false};
} // namespace
#endif

void WebModule::resetAuthWork(void *arg) noexcept
{
#if defined(ESP_PLATFORM)
    auto &work = *static_cast<ResetWork *>(arg);
    const auto erased = eraseWebAuthNvs();
    if (erased == ESP_OK) {
        for (auto &session : work.module->rt_->httpdSessions) {
            if (session.active) {
                work.module->closeAuthSocket(session);
            }
        }
        work.module->rt_->authSessions.clear();
        work.module->rt_->credential = {};
        std::ranges::copy(kDefaultUserText, work.module->rt_->credential.user.begin());
        work.module->rt_->defaultPassword = true;
    }
    work.result = erased;
    s_reset_in_flight.store(false, std::memory_order_release);
    (void)xSemaphoreGive(work.semaphore);
#else
    static_cast<void>(arg);
#endif
}

esp_err_t WebModule::resetAuthBlocking(uint32_t timeoutMs) noexcept
{
    if (rt_ == nullptr) {
        return eraseWebAuthNvs();
    }
#if defined(ESP_PLATFORM)
    if (rt_->httpd == nullptr) {
        return eraseWebAuthNvs();
    }
    bool expected = false;
    if (!s_reset_in_flight.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return ESP_ERR_INVALID_STATE;
    }
    auto &work = s_reset_work;
    if (work.semaphore == nullptr) {
        work.semaphore = xSemaphoreCreateBinaryStatic(&s_reset_semaphore_storage);
    } else {
        (void)xSemaphoreTake(work.semaphore, 0);
    }
    work.module = this;
    work.result = ESP_FAIL;
    if (work.semaphore == nullptr ||
        httpd_queue_work(rt_->httpd, &WebModule::resetAuthWork, &work) != ESP_OK) {
        s_reset_in_flight.store(false, std::memory_order_release);
        return ESP_FAIL;
    }
    if (xSemaphoreTake(work.semaphore, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return work.result;
#else
    static_cast<void>(timeoutMs);
    return eraseWebAuthNvs();
#endif
}

esp_err_t WebModule::initAuth() noexcept
{
    rt_->authSessions.clear();
    rt_->authThrottle.clear();
    rt_->credential = {};
    std::ranges::copy(kDefaultUserText, rt_->credential.user.begin());
    rt_->defaultPassword = true;
    if (authSafeDefaults()) {
        return ESP_OK;
    }

    nvs_handle_t handle{};
    auto err = nvs_store_open_cfg(kNamespace, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    Record record{};
    size_t length = record.size();
    err = nvs_get_blob(handle, kKey, record.data(), &length);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_OK;
    }
    if (err == ESP_OK && length == record.size() && deserialize(record, rt_->credential)) {
        rt_->defaultPassword = false;
        return ESP_OK;
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_INVALID_LENGTH && err != ESP_ERR_NVS_TYPE_MISMATCH) {
        return err;
    }
    if (ctx().bootConfig.newerLayout) {
        FW_LOGW(fw::TraceCat::kSys,
                "<web> newer cfg layout; preserving auth/web and using defaults");
        return ESP_OK;
    }
    const auto erased = eraseCredential();
    FW_LOGW(fw::TraceCat::kSys, "<web> invalid auth/web; erase result: %s",
            esp_err_to_name(erased));
    return ESP_OK;
}

bool WebModule::authSafeDefaults() noexcept
{
    return ctx().bootConfig.safeDefaults || !ctx().bootConfig.userNvsReady;
}

uint32_t WebModule::authIdleMs() noexcept
{
    return kIdleSeconds * web_auth::kMsPerSecond;
}

web_auth::SessionId WebModule::requestSession(httpd_req_t *req) noexcept
{
    static_assert(kCookieHeaderMax < web::kMaxFrameBytes);
    auto &scratch = rt_->httpdTxFrame->data;
    const auto length = httpd_req_get_hdr_value_len(req, "Cookie");
    if (length == 0U || length > kCookieHeaderMax ||
        httpd_req_get_hdr_value_str(req, "Cookie", scratch.data(), length + 1U) != ESP_OK) {
        return 0U;
    }
    Token token{};
    const bool decoded = decodeToken(extractCookie({scratch.data(), length}, kCookieName), token);
    mbedtls_platform_zeroize(scratch.data(), length + 1U);
    return decoded ? rt_->authSessions.verify(token, rtos::nowMs(), authIdleMs()) : 0U;
}

void WebModule::closeRevokedSockets(const web_auth::Revoked &revoked) noexcept
{
    for (auto &slot : rt_->httpdSessions) {
        if (slot.active && slot.sessionId != 0U &&
            std::ranges::find(revoked, slot.sessionId) != revoked.end()) {
            closeAuthSocket(slot);
        }
    }
}

std::optional<esp_err_t> WebModule::requireAuth(httpd_req_t *req) noexcept
{
    if (const auto redirect = redirectForeignHost(req); redirect) {
        return redirect;
    }
    auto *self = static_cast<WebModule *>(httpd_get_global_user_ctx(req->handle));
    if (self != nullptr && self->requestSession(req) != 0U) {
        return std::nullopt;
    }
    return rejectUnread(req, kUnauthorized, R"({"ok":false,"err":"unauthorized"})");
}

esp_err_t WebModule::sendAuthMe(httpd_req_t *req) noexcept
{
    // 用户名只含可打印 ASCII，最多需转义引号和反斜杠。
    std::array<char, kUserMax * 2U + 1U> escaped{};
    size_t used = 0U;
    for (const char c : std::string_view{rt_->credential.user.data()}) {
        if (c == '"' || c == '\\') {
            escaped[used++] = '\\';
        }
        escaped[used++] = c;
    }
    constexpr size_t kReplyBytes = 144U;
    std::array<char, kReplyBytes> response{};
    const int len = std::snprintf(response.data(), response.size(),
                                  R"({"ok":true,"user":"%s","default_pw":%s,"safe_defaults":%s})",
                                  escaped.data(), rt_->defaultPassword ? "true" : "false",
                                  authSafeDefaults() ? "true" : "false");
    // 用户名转义后最多 62 B，布尔值各不超过 5 B，该缓冲足以容纳完整应答。
    return len >= 0 ? sendJson(req, kStatusOk, {response.data(), static_cast<size_t>(len)})
                    : ESP_FAIL;
}

esp_err_t WebModule::handleLoginGet(httpd_req_t *req) noexcept
{
    if (const auto redirect = redirectForeignHost(req); redirect) {
        return *redirect;
    }
    auto &self = *static_cast<WebModule *>(req->user_ctx);
    if (self.requestSession(req) != 0U) {
        return sendRedirect(req, "/");
    }
    // EMBED_FILES 定义同一 gzip 字节区的两个链接地址，容量由 pack.py 检查。
    const auto length =
        std::bit_cast<uintptr_t>(&kLoginUiGzEnd) - std::bit_cast<uintptr_t>(&kLoginUiGzStart);
    return sendPage(req, {&kLoginUiGzStart, length});
}

esp_err_t WebModule::handleLoginPost(httpd_req_t *req) noexcept
{
    if (const auto redirect = redirectForeignHost(req); redirect) {
        return *redirect;
    }
    auto &self = *static_cast<WebModule *>(req->user_ctx);
    auto &state = *self.rt_;
    const auto peer = peerAddr(req);
    if (const auto seconds = state.authThrottle.retryAfterSeconds(
            peer, web_auth::RequestKind::kLogin, rtos::nowMs());
        seconds != 0U) {
        return replyLocked(req, seconds, true);
    }
    Secrets secrets{};
    const auto result =
        readBody(req, state.httpdTxFrame->data, web_auth::RequestKind::kLogin, secrets.fields);
    if (result != BodyResult::kOk) {
        return bodyError(req, result);
    }
    const bool userMatches =
        constantTimeEqual(std::as_bytes(std::span{secrets.fields.first}.first<kUserMax + 1U>()),
                          std::as_bytes(std::span{state.credential.user}));
    const auto password =
        passwordMatch(secrets.fields.second, state.credential, state.defaultPassword);
    if (password == Match::kError) {
        return sendJson(req, kInternal, kFailure);
    }
    if (!userMatches || password != Match::kYes) {
        return replyInvalid(req, state.authThrottle, peer, web_auth::RequestKind::kLogin,
                            kUnauthorized);
    }

    state.authThrottle.clear(peer, web_auth::RequestKind::kLogin);
    Token token{};
    esp_fill_random(token.data(), token.size());
    const auto created = state.authSessions.create(token, rtos::nowMs(), authIdleMs());
    self.closeRevokedSockets(created.revoked);
    if (created.id == 0U) {
        return sendJson(req, kInternal, kFailure);
    }
    CookieText cookie{};
    const auto header = setCookie(req, token, cookie);
    const auto sent = header == ESP_OK ? self.sendAuthMe(req) : header;
    if (sent != ESP_OK) {
        state.authSessions.invalidate(created.id);
    }
    return sent;
}

esp_err_t WebModule::handleLogout(httpd_req_t *req) noexcept
{
    if (const auto redirect = redirectForeignHost(req); redirect) {
        return *redirect;
    }
    auto &self = *static_cast<WebModule *>(req->user_ctx);
    if (const auto id = self.requestSession(req); id != 0U) {
        self.rt_->authSessions.invalidate(id);
        self.closeRevokedSockets({id});
    }
    const auto header = httpd_resp_set_hdr(
        req, "Set-Cookie", "rtk_sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return header == ESP_OK ? rejectUnread(req, kStatusOk, kSuccess) : header;
}

esp_err_t WebModule::handleAuthMe(httpd_req_t *req) noexcept
{
    if (const auto rejected = requireAuth(req); rejected) {
        return *rejected;
    }
    return static_cast<WebModule *>(req->user_ctx)->sendAuthMe(req);
}

esp_err_t WebModule::handlePassword(httpd_req_t *req) noexcept
{
    if (const auto redirect = redirectForeignHost(req); redirect) {
        return *redirect;
    }
    auto &self = *static_cast<WebModule *>(req->user_ctx);
    const auto id = self.requestSession(req);
    if (id == 0U) {
        return rejectUnread(req, kUnauthorized, R"({"ok":false,"err":"unauthorized"})");
    }
    if (self.authSafeDefaults() || self.ctx().bootConfig.newerLayout) {
        return rejectUnread(req, kForbidden, R"({"ok":false,"err":"safe_defaults"})");
    }
    auto &state = *self.rt_;
    const auto peer = peerAddr(req);
    if (const auto seconds = state.authThrottle.retryAfterSeconds(
            peer, web_auth::RequestKind::kPassword, rtos::nowMs());
        seconds != 0U) {
        return replyLocked(req, seconds, true);
    }
    Secrets secrets{};
    const auto result =
        readBody(req, state.httpdTxFrame->data, web_auth::RequestKind::kPassword, secrets.fields);
    if (result != BodyResult::kOk) {
        return bodyError(req, result);
    }
    const std::string_view newPassword{secrets.fields.second.data()};
    if (!validPassword(newPassword)) {
        return sendJson(req, kBadRequest, R"({"ok":false,"err":"invalid_password"})");
    }
    switch (passwordMatch(secrets.fields.first, state.credential, state.defaultPassword)) {
    case Match::kNo:
        return replyInvalid(req, state.authThrottle, peer, web_auth::RequestKind::kPassword,
                            kForbidden);
    case Match::kError:
        return sendJson(req, kInternal, kFailure);
    case Match::kYes:
        break;
    }
    state.authThrottle.clear(peer, web_auth::RequestKind::kPassword);

    Credential replacement{};
    replacement.user = state.credential.user;
    esp_fill_random(replacement.salt.data(), replacement.salt.size());
    if (!derive(newPassword, replacement, replacement.hash) ||
        saveCredential(replacement) != ESP_OK) {
        return sendJson(req, kInternal, kFailure);
    }
    state.credential = replacement;
    state.defaultPassword = false;

    Token token{};
    esp_fill_random(token.data(), token.size());
    self.closeRevokedSockets(state.authSessions.invalidateOthers(id));
    state.authSessions.rotate(id, token, rtos::nowMs());
    CookieText cookie{};
    const auto header = setCookie(req, token, cookie);
    return header == ESP_OK ? sendJson(req, kStatusOk, kSuccess) : header;
}

esp_err_t WebModule::registerAuthHandlers() noexcept
{
    using Handler = esp_err_t (*)(httpd_req_t *);
    struct Route {
        const char *path;
        httpd_method_t method;
        Handler handler;
    };
    constexpr std::array kRoutes{
        Route{"/login", HTTP_GET, &WebModule::handleLoginGet},
        Route{"/auth/login", HTTP_POST, &WebModule::handleLoginPost},
        Route{"/auth/logout", HTTP_POST, &WebModule::handleLogout},
        Route{"/auth/me", HTTP_GET, &WebModule::handleAuthMe},
        Route{"/auth/password", HTTP_POST, &WebModule::handlePassword},
    };
    for (const auto &route : kRoutes) {
        httpd_uri_t uri{};
        uri.uri = route.path;
        uri.method = route.method;
        uri.handler = route.handler;
        uri.user_ctx = this;
        const auto err = httpd_register_uri_handler(rt_->httpd, &uri);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

} // namespace app
