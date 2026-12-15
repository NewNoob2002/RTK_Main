// Wi-Fi 配置模式的 CA HTTP 接口。httpd 任务读取正文，共享存储由 CaStore 串行化。
#include "modules/web/WebCa.hpp"

#include <algorithm>
#include <cstdio>

#include "lwip/sockets.h"
#include "modules/ca/CaDiag.hpp"
#include "modules/ca/CaStore.hpp"
#include "modules/web/WebModule.hpp"
#include "rtos/EspStatus.hpp"
#include "web_proto/Writer.hpp"

namespace app {
namespace {
using ca::Result;

constexpr auto kShaHeader = "X-Ca-Sha256";
// 单次上传的总时长上限：4 KiB 正文在 SoftAP 上不到 1 s，宽限给弱信号手机。
constexpr int32_t kUploadBudgetMs = 15000;
// 提前拒绝时单独限制排空耗时与字节数，避免占住唯一的 httpd 任务。
// 8 KiB（2 * kMaxPem）覆盖常规略超限证书（如 4.2 KiB 4 证链），确保客户端稳定读到 413 JSON。
constexpr uint32_t kDrainBudgetMs = 1500U;
constexpr size_t kMaxDrainBytes = ca::kMaxPem * 2U;
constexpr auto kOk = "200 OK";
constexpr auto kBadRequest = "400 Bad Request";
constexpr auto kStorageError = "500 Internal Server Error";

/** @brief 读取请求目标。 @param req: 当前请求。 @retval 目标或 kInvalid。 @note 仅 httpd。 */
ca::Target requestTarget(const httpd_req_t &req) noexcept
{
    std::string_view query{&req.uri[0]};
    const auto start = query.find('?');
    if (start == std::string_view::npos) {
        return ca::Target::kInvalid;
    }
    query.remove_prefix(start + 1U);
    ca::Target target{};
    bool seen = false;
    constexpr std::string_view kTargetKey = "target=";
    while (!query.empty()) {
        const auto end = query.find('&');
        auto field = query;
        field.remove_suffix(query.size() - std::min(query.size(), end));
        if (field.starts_with(kTargetKey)) {
            if (seen) {
                return ca::Target::kInvalid;
            }
            seen = true;
            field.remove_prefix(kTargetKey.size());
            target = ca::targetOf(field);
        }
        if (end == std::string_view::npos) {
            break;
        }
        query.remove_prefix(end + 1U);
    }
    return target;
}

/** @brief 读取一个十六进制半字节。 @param c: ASCII 字符。 @retval 值或 -1。 */
int hexValue(char c) noexcept
{
    constexpr int kDecimalValues = 10;
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + kDecimalValues;
    }
    return c >= 'a' && c <= 'f' ? c - 'a' + kDecimalValues : -1;
}

/** @brief 解码可选摘要头。 @param req: HTTP 请求。 @param[out] hash: 期望摘要。
 * @retval 成功、缺失或格式错误。 @note 仅 httpd。 */
Result expectedHash(httpd_req_t *req, ca::Hash &hash) noexcept
{
    ca::HexHash text{};
    const auto size = httpd_req_get_hdr_value_len(req, kShaHeader);
    if (size == 0U) {
        // IDF 对空头和缺失都返回长度 0，读取 API 可以区分。
        return httpd_req_get_hdr_value_str(req, kShaHeader, text.data(), text.size()) == ESP_OK
                   ? Result::kDigest
                   : Result::kNotFound;
    }
    if (size != text.size() - 1U ||
        httpd_req_get_hdr_value_str(req, kShaHeader, text.data(), text.size()) != ESP_OK) {
        return Result::kDigest;
    }
    constexpr int kNibbleBits = 4;
    for (size_t i = 0; i < hash.size(); ++i) {
        const auto hi = hexValue(text[i * 2U]);
        const auto lo = hexValue(text[i * 2U + 1U]);
        if (hi < 0 || lo < 0) {
            return Result::kDigest;
        }
        // 两个半字节都已通过范围检查。
        hash[i] = static_cast<uint8_t>((hi << kNibbleBits) | lo);
    }
    return Result::kOk;
}

/** @brief 写入摘要字段。 @param out: JSON 写入器。 @param meta: 证书摘要。
 * @retval 字段全部写入。 @note 仅 httpd。 */
bool writeInfo(web::JsonWriter &out, const ca::Info &meta) noexcept
{
    if (!out.writeString("state", ca::nameOf(meta.state))) {
        return false;
    }
    if (meta.state == ca::State::kNone) {
        return true;
    }
    const auto date = ca::dateOf(meta.notAfter);
    // 缓冲覆盖年月日字段的最大底层值，合法日期只占 10 字节。
    constexpr size_t kDateBytes = sizeof("65535-255-255");
    std::array<char, kDateBytes> day{};
    std::snprintf(day.data(), day.size(), "%04u-%02u-%02u", static_cast<unsigned>(date.year),
                  static_cast<unsigned>(date.month), static_cast<unsigned>(date.day));
    return out.writeUInt("size", meta.size) &&
           out.writeString("sha256", ca::hexOf(meta.hash).data()) &&
           out.writeString("not_after", day.data()) && out.writeString("cn", meta.cn.data());
}

/** @brief 映射 HTTP 状态。 @param result: 操作结果。 @retval 状态行。 */
const char *statusOf(Result result) noexcept
{
    switch (result) {
    case Result::kOk:
        return kOk;
    case Result::kBusy:
        return "409 Conflict";
    case Result::kSize:
        return "413 Payload Too Large";
    case Result::kStorage:
        return kStorageError;
    case Result::kNotFound:
        return "404 Not Found";
    default:
        return kBadRequest;
    }
}

/** @brief 取得 HTTPD 独占工作区。 @param req: CA 路由请求。 @retval 收发共用缓冲。 */
std::span<char, kCaHttpScratchBytes> scratch(const httpd_req_t &req) noexcept
{
    return std::span<char, kCaHttpScratchBytes>{static_cast<char *>(req.user_ctx),
                                                kCaHttpScratchBytes};
}

/** @brief 编码结果 JSON。 @param body: 输出缓冲。 @param target: 已验证目标。
 * @param result: 业务结果。 @param meta: 可选摘要。 @retval 已写字节数，失败时为零。
 * @note 仅 httpd，写入器栈帧在进入发送路径前释放。 */
[[gnu::noinline]] size_t encode(std::span<char> body, ca::Target target, Result result,
                                const ca::Info *meta) noexcept
{
    web::JsonWriter out{};
    const bool ok = result == Result::kOk;
    const bool wrote = out.beginObject() && out.writeBool("ok", ok) &&
                       (ok ? out.writeString("target", ca::nameOf(target)) &&
                                 (meta == nullptr || writeInfo(out, *meta))
                           : out.writeString("err", ca::nameOf(result)) &&
                                 out.writeUInt("code", static_cast<uint8_t>(result))) &&
                       out.endObject();
    return wrote ? out.finish(body) : 0U;
}

/** @brief 发送结果 JSON。 @param req: HTTP 请求。 @param target: 已验证目标。
 * @param result: 业务结果。 @param meta: 可选摘要。 @retval HTTPD 发送结果。 @note 仅 httpd。 */
esp_err_t respond(httpd_req_t *req, ca::Target target, Result result,
                  const ca::Info *meta = nullptr) noexcept
{
    const auto body = scratch(*req);
    const auto size = encode(body, target, result, meta);
    if (size == 0U) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "CA response encoding");
    }
    auto error = httpd_resp_set_status(req, statusOf(result));
    if (error == ESP_OK) {
        error = httpd_resp_set_type(req, "application/json");
    }
    // 输出长度不超过 HTTPD 工作区容量，发送返回后才能复用该缓冲。
    return error == ESP_OK ? httpd_resp_send(req, body.data(), static_cast<ssize_t>(size)) : error;
}

/** @brief 正文接收的传输层结局，与证书事务结果分开，避免把断线误报成摘要错误。 */
enum class Wire : uint8_t { kClean, kTimeout, kLost };
struct Received {
    Result result{Result::kOk};
    Wire wire{Wire::kClean};
};

/** @brief 读取并追加完整正文。 @param req: HTTP 请求。 @retval 传输或事务结果。
 * @note 仅 httpd，可能阻塞。单次 recv 由 httpd recv_wait_timeout 约束，总时长受 kUploadBudgetMs
 * 限制，防止慢速上传独占唯一上传槽并阻塞蓝牙、MQTT 与删除。 */
Received receive(httpd_req_t *req) noexcept
{
    const auto chunk = scratch(*req);
    const auto started = rtos::nowMs();
    for (size_t offset = 0; offset < req->content_len;) {
        if (static_cast<int32_t>(rtos::nowMs() - started) >= kUploadBudgetMs) {
            return {Result::kTransaction, Wire::kTimeout};
        }
        const auto want = std::min(chunk.size(), req->content_len - offset);
        const int n = httpd_req_recv(req, chunk.data(), want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            return {Result::kTransaction, Wire::kTimeout};
        }
        if (n <= 0) {
            return {Result::kTransaction, Wire::kLost};
        }
        // HTTPD 的正返回值不会超过 want。
        const auto size = static_cast<size_t>(n);
        const void *body = chunk.data();
        const std::span bytes{static_cast<const uint8_t *>(body), size};
        const auto result = ca::append(ca::Owner::kHttp, offset, bytes, rtos::nowMs());
        if (result != Result::kOk) {
            return {result, Wire::kClean};
        }
        offset += size;
    }
    return {ca::seal(ca::Owner::kHttp, rtos::nowMs()), Wire::kClean};
}

/** @brief 限时排空未读正文，使提前拒绝后的应答能被浏览器完整读到。 @param req: HTTP 请求。
 * @retval 正文已读完且接收超时已恢复，可保持连接。 @note 仅 httpd，失败时须关闭连接。 */
bool drain(httpd_req_t *req) noexcept
{
    if (req->content_len == 0U) {
        return true;
    }
    if (req->content_len > kMaxDrainBytes) {
        return false;
    }
    const auto started = rtos::nowMs();
    const int fd = httpd_req_to_sockfd(req);
    timeval previous{};
    socklen_t previousSize = sizeof(previous);
    if (fd < 0 || lwip_getsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &previous, &previousSize) != 0) {
        return false;
    }
    const auto chunk = scratch(*req);
    constexpr uint32_t kMsPerSecond = 1000U;
    constexpr uint32_t kUsPerMs = 1000U;
    for (size_t offset = 0; offset < req->content_len;) {
        const auto elapsed = rtos::nowMs() - started;
        if (elapsed >= kDrainBudgetMs) {
            return false;
        }
        const auto remaining = kDrainBudgetMs - elapsed;
        const timeval wait{
            .tv_sec = static_cast<decltype(timeval::tv_sec)>(remaining / kMsPerSecond),
            .tv_usec =
                static_cast<decltype(timeval::tv_usec)>((remaining % kMsPerSecond) * kUsPerMs),
        };
        if (lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait)) != 0) {
            return false;
        }
        const int n =
            httpd_req_recv(req, chunk.data(), std::min(chunk.size(), req->content_len - offset));
        if (n <= 0) {
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &previous, previousSize) == 0;
}

/** @brief 上传超时应答。 @param req: HTTP 请求。 @retval HTTPD 发送结果。 @note 仅 httpd。
 * 错误名沿用 WebUI 已有的 timeout 文案，数字码复用事务错误 3。 */
esp_err_t respondTimeout(httpd_req_t *req) noexcept
{
    constexpr std::string_view kBody = R"({"ok":false,"err":"timeout","code":3})";
    auto error = httpd_resp_set_status(req, "408 Request Timeout");
    if (error == ESP_OK) {
        error = httpd_resp_set_type(req, "application/json");
    }
    return error == ESP_OK ? httpd_resp_send(req, kBody.data(), static_cast<ssize_t>(kBody.size()))
                           : error;
}

/** @brief 判断是否为 CA 上传路由。 @param req: HTTP 请求。 @retval 是 POST /ca 或 /ca?...。 */
bool isCaUploadRequest(const httpd_req_t &req) noexcept
{
    if (req.method != HTTP_POST) {
        return false;
    }
    const std::string_view uri{&req.uri[0]};
    return uri == "/ca" || uri.starts_with("/ca?");
}

/** @brief 统一处理请求解析期 408 超时，使零字节正文停顿也返回 CA JSON。
 * @param req: HTTP 请求。 @param error: HTTPD 错误码。
 * @retval 非 ESP_OK，通知 httpd 关闭半开连接，避免重试读死循环。 @note 仅 httpd。 */
esp_err_t handleTimeoutError(httpd_req_t *req, httpd_err_code_t error) noexcept
{
    // 返回非 ESP_OK 触发 httpd 关闭连接，保持与 IDF 默认 408 语义一致。
    const esp_err_t sent =
        isCaUploadRequest(*req) ? respondTimeout(req) : httpd_resp_send_err(req, error, nullptr);
    return sent != ESP_OK ? sent : ESP_FAIL;
}

/** @brief 查询摘要。 @param req: HTTP 请求。 @retval HTTPD 发送结果。 @note 仅 httpd。 */
esp_err_t handleInfo(httpd_req_t *req) noexcept
{
    if (const auto rejected = WebModule::requireAuth(req); rejected) {
        return *rejected;
    }
    const auto target = requestTarget(*req);
    ca::Info meta{};
    const auto result = ca::info(target, ca::time(), meta);
    return respond(req, target, result, &meta);
}

/** @brief 上传原始 PEM。 @param req: HTTP 请求。 @retval 发送结果，正文未读完时关闭连接。
 * @note 仅 httpd，证书解析与 NVS 操作可能阻塞。 */
esp_err_t handlePost(httpd_req_t *req) noexcept
{
    if (const auto rejected = WebModule::requireAuth(req); rejected) {
        return *rejected;
    }
    constexpr auto kOwner = ca::Owner::kHttp;
    const auto target = requestTarget(*req);
    auto result = ca::begin(kOwner, target, req->content_len, rtos::nowMs());
    if (result != Result::kOk) {
        // 有进行中的 CA 事务时立即应答并关闭，避免等待被拒正文耽误它。
        const bool drained = result != Result::kBusy && drain(req);
        const auto sent = respond(req, target, result);
        return sent == ESP_OK && !drained ? ESP_FAIL : sent;
    }
    ca::Hash hash{};
    const auto digest = expectedHash(req, hash);
    const bool headerBad = digest == Result::kDigest;
    const auto received = headerBad ? Received{digest, Wire::kClean} : receive(req);
    result = received.result;
    if (result != Result::kOk) {
        ca::cancel(kOwner);
        if (headerBad && drain(req)) {
            return respond(req, target, result); // 正文已排空，连接可复用。
        }
        if (received.wire == Wire::kLost) {
            return ESP_FAIL; // 对端已断开，无处可答；释放上传槽后让 httpd 关闭连接。
        }
        const auto sent =
            received.wire == Wire::kTimeout ? respondTimeout(req) : respond(req, target, result);
        return sent == ESP_OK ? ESP_FAIL : sent;
    }
    ca::Info meta{};
    result = ca::finish(ca::time(), {}, digest == Result::kOk ? &hash : nullptr, meta);
    const auto sent = respond(req, target, result, &meta);
#if defined(RTK_CA_DIAG)
    // 在 mbedTLS 解析、NVS 落盘与 JSON 应答全部结束后采样，反映真实 httpd 栈高水位。
    ca::diag::noteStack(ca::diag::s_samples.httpdStackFree);
#endif
    return sent;
}

/** @brief 删除指定证书。 @param req: HTTP 请求。 @retval HTTPD 发送结果。 @note 仅 httpd。 */
esp_err_t handleDelete(httpd_req_t *req) noexcept
{
    if (const auto rejected = WebModule::requireAuth(req); rejected) {
        return *rejected;
    }
    const auto target = requestTarget(*req);
    return respond(req, target, ca::erase(target));
}
} // namespace

esp_err_t registerCaHandlers(httpd_handle_t server,
                             std::span<char, kCaHttpScratchBytes> workspace) noexcept
{
    httpd_uri_t route{};
    route.user_ctx = workspace.data();
    route.uri = "/ca/info";
    route.method = HTTP_GET;
    route.handler = &handleInfo;
    auto result = httpd_register_uri_handler(server, &route);
    if (result == ESP_OK) {
        route.uri = "/ca";
        route.method = HTTP_POST;
        route.handler = &handlePost;
        result = httpd_register_uri_handler(server, &route);
    }
    if (result == ESP_OK) {
        route.uri = "/ca/delete";
        route.handler = &handleDelete;
        result = httpd_register_uri_handler(server, &route);
    }
    if (result == ESP_OK) {
        result = httpd_register_err_handler(server, HTTPD_408_REQ_TIMEOUT, &handleTimeoutError);
    }
    return result;
}

} // namespace app
