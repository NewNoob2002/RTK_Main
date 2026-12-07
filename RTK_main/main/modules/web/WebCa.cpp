// Wi-Fi 配置模式的 CA HTTP 接口。httpd 任务读取正文，共享存储由 CaStore 串行化。
#include "modules/web/WebCa.hpp"

#include <algorithm>
#include <cstdio>

#include "modules/ca/CaStore.hpp"
#include "rtos/EspStatus.hpp"
#include "web_proto/Writer.hpp"

namespace app {
namespace {
using ca::Result;

constexpr auto kShaHeader = "X-Ca-Sha256";
constexpr size_t kReplyBytes = 512;
constexpr size_t kChunkBytes = 512;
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

/** @brief 发送结果 JSON。 @param req: HTTP 请求。 @param target: 已验证目标。
 * @param result: 业务结果。 @param meta: 可选摘要。 @retval HTTPD 发送结果。 @note 仅 httpd。 */
esp_err_t respond(httpd_req_t *req, ca::Target target, Result result,
                  const ca::Info *meta = nullptr) noexcept
{
    web::JsonWriter out{};
    const bool ok = result == Result::kOk;
    const bool wrote = out.beginObject() && out.writeBool("ok", ok) &&
                       (ok ? out.writeString("target", ca::nameOf(target)) &&
                                 (meta == nullptr || writeInfo(out, *meta))
                           : out.writeString("err", ca::nameOf(result)) &&
                                 out.writeUInt("code", static_cast<uint8_t>(result))) &&
                       out.endObject();
    std::array<char, kReplyBytes> body{};
    const auto size = wrote ? out.finish(body) : 0U;
    if (size == 0U) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "CA response encoding");
    }
    auto error = httpd_resp_set_status(req, statusOf(result));
    if (error == ESP_OK) {
        error = httpd_resp_set_type(req, "application/json");
    }
    // 输出长度不超过 kReplyBytes。
    return error == ESP_OK ? httpd_resp_send(req, body.data(), static_cast<ssize_t>(size)) : error;
}

/** @brief 读取并追加完整正文。 @param req: HTTP 请求。 @retval 传输或事务结果。
 * @note 仅 httpd，可能阻塞。 */
Result receive(httpd_req_t *req) noexcept
{
    std::array<char, kChunkBytes> chunk{};
    for (size_t offset = 0; offset < req->content_len;) {
        const auto want = std::min(chunk.size(), req->content_len - offset);
        const int n = httpd_req_recv(req, chunk.data(), want);
        if (n <= 0) {
            return Result::kDigest;
        }
        // HTTPD 的正返回值不会超过 want。
        const auto size = static_cast<size_t>(n);
        const void *body = chunk.data();
        const std::span bytes{static_cast<const uint8_t *>(body), size};
        const auto result = ca::append(ca::Owner::kHttp, offset, bytes, rtos::nowMs());
        if (result != Result::kOk) {
            return result;
        }
        offset += size;
    }
    return ca::seal(ca::Owner::kHttp, rtos::nowMs());
}

/** @brief 查询摘要。 @param req: HTTP 请求。 @retval HTTPD 发送结果。 @note 仅 httpd。 */
esp_err_t handleInfo(httpd_req_t *req) noexcept
{
    const auto target = requestTarget(*req);
    ca::Info meta{};
    const auto result = ca::info(target, ca::time(), meta);
    return respond(req, target, result, &meta);
}

/** @brief 上传原始 PEM。 @param req: HTTP 请求。 @retval 发送结果，正文未读完时关闭连接。
 * @note 仅 httpd，证书解析与 NVS 操作可能阻塞。 */
esp_err_t handlePost(httpd_req_t *req) noexcept
{
    constexpr auto kOwner = ca::Owner::kHttp;
    const auto target = requestTarget(*req);
    auto result = ca::begin(kOwner, target, req->content_len, rtos::nowMs());
    if (result != Result::kOk) {
        const auto sent = respond(req, target, result);
        return sent == ESP_OK && req->content_len != 0U ? ESP_FAIL : sent;
    }
    ca::Hash hash{};
    const auto digest = expectedHash(req, hash);
    result = digest == Result::kDigest ? digest : receive(req);
    if (result != Result::kOk) {
        ca::cancel(kOwner);
        const auto sent = respond(req, target, result);
        return sent == ESP_OK ? ESP_FAIL : sent;
    }
    ca::Info meta{};
    result = ca::finish(ca::time(), {}, digest == Result::kOk ? &hash : nullptr, meta);
    return respond(req, target, result, &meta);
}

/** @brief 删除指定证书。 @param req: HTTP 请求。 @retval HTTPD 发送结果。 @note 仅 httpd。 */
esp_err_t handleDelete(httpd_req_t *req) noexcept
{
    const auto target = requestTarget(*req);
    return respond(req, target, ca::erase(target));
}
} // namespace

esp_err_t registerCaHandlers(httpd_handle_t server) noexcept
{
    httpd_uri_t route{};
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
    return result;
}

} // namespace app
