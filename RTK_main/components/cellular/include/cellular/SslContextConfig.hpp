// EC600U SSL 上下文统一 AT+QSSLCFG 生成器（无堆、无 snprintf 变参、强制禁用 session_cache）。
// 供 NTRIP（ctx 1）、MQTT（ctx 2）、HTTP 探测（ctx 3）共享，消除手拼漏项风险（CA3-HIL-01）。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace cellular {

/** EC600U 单个 SSL 上下文的配置步骤。 */
enum class SslParam : uint8_t {
    kVersion,         ///< TLS 1.2（sslversion=3）
    kSecLevel,        ///< 证书校验开关（1=校验，0=仅加密）
    kCaCert,          ///< UFS 根证书路径（cacert）
    kIgnoreLocalTime, ///< 严格校期（ignorelocaltime=0）
    kIgnoreCertItem,  ///< 严格校项（ignorecertitem=0）
    kSni,             ///< 启用 SNI（sni=1）
    kSessionCache,    ///< 强制禁用会话缓存（session_cache=0，防止复用旧会话绕过证书校验）
};

namespace detail {

constexpr uint8_t kMaxSslCtxId = 5U;
constexpr uint8_t kMaxDecimalDigit = 9U;

/** @brief 固定缓冲无堆追加辅助。 */
struct SslCmdWriter {
    std::span<char> out;
    size_t len = 0U;
    bool ok = true;

    /** @brief 追加字符串视图。 @param text: 待追加文本。 */
    constexpr void str(std::string_view text) noexcept
    {
        if (!ok || text.size() >= out.size() - len) {
            ok = false;
            return;
        }
        for (const char ch : text) {
            out[len++] = ch;
        }
    }

    /** @brief 追加单个数字字符（0..9）。 @param value: 数值 0..9。 */
    constexpr void digit(uint8_t value) noexcept
    {
        if (!ok || len + 1U >= out.size() || value > kMaxDecimalDigit) {
            ok = false;
            return;
        }
        out[len++] = static_cast<char>('0' + value);
    }

    /** @brief 补 NUL 并返回已写视图，失败时返回空视图。 @retval 命令视图。 */
    constexpr std::string_view finish() noexcept
    {
        if (!ok || out.empty() || len >= out.size()) {
            if (!out.empty()) {
                out[0] = '\0';
            }
            return {};
        }
        out[len] = '\0';
        return {out.data(), len};
    }
};

inline constexpr std::array<SslParam, 7U> kVerifyPlan{
    SslParam::kVersion,         SslParam::kSecLevel,       SslParam::kCaCert,
    SslParam::kIgnoreLocalTime, SslParam::kIgnoreCertItem, SslParam::kSni,
    SslParam::kSessionCache,
};

inline constexpr std::array<SslParam, 4U> kNoVerifyPlan{
    SslParam::kVersion,
    SslParam::kSecLevel,
    SslParam::kSni,
    SslParam::kSessionCache,
};

} // namespace detail

/**
 * @brief 返回标准 EC600U SSL 上下文配置步骤表（末尾始终包含 session_cache=0）。
 * @param verifyPeer: true 启用自定义 CA 校验（7 步），false 仅 TLS 加密（4 步）。
 * @retval 步骤视图。
 * @note 任意任务，无堆、无阻塞。
 */
constexpr std::span<const SslParam> sslConfigSteps(bool verifyPeer) noexcept
{
    return verifyPeer ? std::span<const SslParam>{detail::kVerifyPlan}
                      : std::span<const SslParam>{detail::kNoVerifyPlan};
}

/**
 * @brief 格式化单条 AT+QSSLCFG 命令至调用方缓冲区。
 * @param out: 输出缓冲区（须含结尾 NUL 空间）。
 * @param ctxId: EC600U SSL 上下文编号（0..5）。
 * @param param: 目标配置项。
 * @param verifyPeer: 仅 kSecLevel 使用，true 生成 1，false 生成 0。
 * @param caPath: 仅 kCaCert 使用，UFS 路径（非空且不含引号/换行）。
 * @retval 格式化后的命令视图；参数非法或缓冲不足返回空视图。
 * @note 任意任务，无堆、无阻塞；kSessionCache 始终生成 session_cache,<ctx>,0。
 */
constexpr std::string_view formatSslConfigCmd(std::span<char> out, uint8_t ctxId, SslParam param,
                                              bool verifyPeer = true,
                                              std::string_view caPath = {}) noexcept
{
    if (out.empty() || ctxId > detail::kMaxSslCtxId) {
        return {};
    }
    detail::SslCmdWriter w{out};
    w.str("AT+QSSLCFG=\"");
    switch (param) {
    case SslParam::kVersion:
        w.str("sslversion\",");
        w.digit(ctxId);
        w.str(",3");
        break;
    case SslParam::kSecLevel:
        w.str("seclevel\",");
        w.digit(ctxId);
        w.str(verifyPeer ? ",1" : ",0");
        break;
    case SslParam::kCaCert:
        if (caPath.empty()) {
            return {};
        }
        for (const char ch : caPath) {
            if (ch == '"' || ch == '\r' || ch == '\n') {
                return {};
            }
        }
        w.str("cacert\",");
        w.digit(ctxId);
        w.str(",\"");
        w.str(caPath);
        w.str("\"");
        break;
    case SslParam::kIgnoreLocalTime:
        w.str("ignorelocaltime\",");
        w.digit(ctxId);
        w.str(",0");
        break;
    case SslParam::kIgnoreCertItem:
        w.str("ignorecertitem\",");
        w.digit(ctxId);
        w.str(",0");
        break;
    case SslParam::kSni:
        w.str("sni\",");
        w.digit(ctxId);
        w.str(",1");
        break;
    case SslParam::kSessionCache:
        w.str("session_cache\",");
        w.digit(ctxId);
        w.str(",0");
        break;
    default:
        return {};
    }
    return w.finish();
}

} // namespace cellular
