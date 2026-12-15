// NTRIP 配置、手机 0x12/0x11 布局与挂载点缓存（ADR-0021 §2.6，N2）。
// 纯 C++20，无 IDF/FreeRTOS 头；类型均可平凡拷贝，不分配堆、不阻塞，线程安全由持有者保证。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace cellular {

/** NTRIP 主机名最大字符数（含结尾 0，与 LinkFsm::kHostBytes 一致）。 */
inline constexpr size_t kNtripHostBytes = 64U;
/** NTRIP 用户名/密码最大字符数（含结尾 0）。 */
inline constexpr size_t kNtripCredBytes = 64U;
/** 挂载点容量（含结尾 0）。 */
inline constexpr size_t kNtripNameBytes = 32U;
/** 手机 0x12 报文长度。 */
inline constexpr size_t kNtripPhoneBytes = 112U;
/** 手机 0x12 用户名/密码/挂载点字段宽度（域名字段宽度见 NtripTypes.cpp 的 32 B）。 */
inline constexpr size_t kNtripPhoneFieldBytes = 16U;
/** 手机 0x12 v1：112 B 基础布局后追加 12 B 扩展，共 124 B。 */
inline constexpr size_t kNtripPhoneV1Bytes = 124U;
inline constexpr size_t kNtripPhoneExtBytes = kNtripPhoneV1Bytes - kNtripPhoneBytes;
inline constexpr uint8_t kNtripPhoneExtVersion = 1U;
/** 0x12 v1 SET 中表示“保持当前值”的字节。 */
inline constexpr uint8_t kNtripPhoneKeep = 0xFFU;
/** 源表缓存保留的最大条数。 */
inline constexpr size_t kNtripMountCount = 32U;
/** 单条缓存和 0x11 字段均为 16 B。短名补 0，满 16 字符时没有结尾 0。 */
inline constexpr size_t kNtripMountBytes = 16U;
/** 手机 0x11 应答固定前缀长度（[0]=1 [1]=n 后两字节保留）。 */
inline constexpr size_t kNtripMountReplyPrefix = 4U;
/** 默认端口。 */
inline constexpr uint16_t kNtripDefaultPort = 2101U;
inline constexpr uint8_t kNtripDefaultGgaSeconds = 10U;
inline constexpr uint8_t kNtripMaxGgaSeconds = 60U;

/** @brief 判断 caster 是否拒绝认证。 @param code: HTTP 状态码。 @retval 401 或 403。 */
[[nodiscard]] constexpr bool ntripAuthRejected(int code) noexcept
{
    constexpr int kHttpUnauthorized = 401;
    constexpr int kHttpForbidden = 403;
    return code == kHttpUnauthorized || code == kHttpForbidden;
}

/** RTCM 来源设置（rtcm.source）。 */
enum class RtcmSourceMode : uint8_t {
    kAuto = 0,
    kPhone,
    kNtrip,
};

/** RTCM 活动来源。 */
enum class RtcmSource : uint8_t {
    kPhone = 0,
    kNtrip,
};

/** NTRIP 可持久化配置（运行期只读镜像；设置入口统一写这一份）。 */
struct NtripConfig final {
    bool enable = false;
    std::array<char, kNtripHostBytes> host{};
    uint16_t port = kNtripDefaultPort;
    std::array<char, kNtripNameBytes> mount{};
    std::array<char, kNtripCredBytes> user{};
    std::array<char, kNtripCredBytes> pass{};
    uint8_t ggaIntervalS = kNtripDefaultGgaSeconds; // 0 关闭，1–60 秒
    RtcmSourceMode source = RtcmSourceMode::kAuto;
    bool tls = false;
    bool rev2 = false;
    bool caCustom = true; // TLS 时用 ca/ntrip 校验 caster；false 仅加密不校验证书。

    friend constexpr bool operator==(const NtripConfig &, const NtripConfig &) = default;
};

/** NTRIP 会话状态机。 */
enum class NtripState : uint8_t {
    kIdle = 0,
    kConnecting,
    kRequesting,
    kStreaming,
    kFetchingTable,
    kError,
};

/** NTRIP 错误原因。 */
enum class NtripError : uint8_t {
    kNone = 0,
    kLink,
    kTimeout,
    kAuth,
    kNotFound,
    kResponse,
    kTlsCa,
    kTlsSetup,
    kTlsHandshake, // TLS 握手被拒：证书不受信、主机名不符或对端不是 TLS 服务。
};

using NtripMountName = std::array<char, kNtripMountBytes>;

/** 挂载点缓存（32 × 16 B），字段内容按宽度读取。 */
struct NtripMounts final {
    std::array<NtripMountName, kNtripMountCount> names{};
    uint8_t count = 0U;
};

/** 0x12 v1 tls_state（偏移 114），取值与 0x32 一致。 */
namespace ntrip_tls_state {
inline constexpr uint8_t kIdle = 0U;
inline constexpr uint8_t kHandshake = 1U;
inline constexpr uint8_t kEstablished = 2U;
inline constexpr uint8_t kFailed = 3U;
} // namespace ntrip_tls_state

/** 0x12 v1 conn_state（偏移 117）。 */
namespace ntrip_conn_state {
inline constexpr uint8_t kIdle = 0U;
inline constexpr uint8_t kWaitNet = 1U;
inline constexpr uint8_t kConnecting = 2U;
inline constexpr uint8_t kRequesting = 3U;
inline constexpr uint8_t kStreaming = 4U;
inline constexpr uint8_t kFailed = 5U;
} // namespace ntrip_conn_state

/** 0x12 v1 conn_error（偏移 118），编号与 0x32/0x33 对齐。 */
namespace ntrip_conn_error {
inline constexpr uint8_t kNone = 0U;
inline constexpr uint8_t kNet = 1U;
inline constexpr uint8_t kLinkOrTls = 2U;
inline constexpr uint8_t kAuth = 3U;
inline constexpr uint8_t kRejected = 4U;
inline constexpr uint8_t kOther = 5U;
inline constexpr uint8_t kBadConfig = 6U;
inline constexpr uint8_t kNoCa = 7U;
inline constexpr uint8_t kTimeout = 8U;
inline constexpr uint8_t kServer = 9U;
inline constexpr uint8_t kBusy = 10U;
} // namespace ntrip_conn_error

/** 生成 0x12 v1 运行态所需的输入快照。 */
struct NtripPhoneLinkInput final {
    NtripState state = NtripState::kIdle;
    NtripError error = NtripError::kNone;
    uint16_t casterCode = 0U;
    bool tls = false;        // 当前配置的 TLS 开关
    bool netEnabled = false; // 板型支持且 4G 已启用
    bool netReady = false;   // PDP 已就绪
    bool wanted = false;     // 配置要求串流（enable 且挂载点非空）
};

/** 0x12 v1 只读运行态字段。 */
struct NtripPhoneLinkStatus final {
    uint8_t tlsState = ntrip_tls_state::kIdle;
    uint8_t connState = ntrip_conn_state::kIdle;
    uint8_t connError = ntrip_conn_error::kNone;
    uint16_t casterCode = 0U;
};

/** 手机 0x12 解码结果。 */
enum class NtripPhoneError : uint8_t {
    kOk = 0,
    kLength,
    kValue,
};

/**
 * @brief 校验 NTRIP 文本字段（可见 ASCII，禁止空白与控制字符）
 * @param text: 待校验文本
 * @param maxChars: 最大字符数
 * @retval true 合法或为空
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool validNtripText(std::string_view text, size_t maxChars) noexcept;

/**
 * @brief 判断字符串是否为合法点分十进制 IPv4
 * @param text: 文本（如 "10.0.0.2"）
 * @retval true 恰好 4 段、每段 0–255、无前导 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool parseIpv4Text(std::string_view text) noexcept;

/**
 * @brief 把点分十进制 IPv4 写入 4 字节
 * @param text: 已校验文本
 * @param[out] out: 4 字节输出；失败不修改
 * @retval true 解析成功
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool writeIpv4Text(std::string_view text, std::span<uint8_t, 4U> out) noexcept;

/**
 * @brief 按旧固件语义解码手机 0x12 的 112 B 报文
 * @param in: 112 B 报文
 * @param[in,out] out: 保留扩展字段、全零凭证及与超长原值截断结果一致的文本；失败不修改
 * @retval NtripPhoneError::kOk 成功
 * @retval NtripPhoneError::kLength 长度不足 109 B 或超过 112 B
 * @retval NtripPhoneError::kValue 字段非法（字符、端口、开关）
 * @note IP 字段为有效 IPv4 时优先于域名；[108] 状态字段在 SET 时忽略。
 */
[[nodiscard]] NtripPhoneError decodeNtripPhoneConfig(std::span<const uint8_t> in,
                                                     NtripConfig &out) noexcept;

/**
 * @brief 按旧固件 112 B 布局编码配置（用于 0x12 QUERY）
 * @param cfg: 当前配置
 * @param status: [108] 回填状态：0 未收流 / 1 收流
 * @param[out] out: 112 B 输出
 * @note 纯函数，线程/ISR 安全；超过 16 B 的凭证各自清零，避免截断回写。
 */
void encodeNtripPhoneConfig(const NtripConfig &cfg, uint8_t status,
                            std::span<uint8_t, kNtripPhoneBytes> out) noexcept;

/**
 * @brief 把 NTRIP 状态映射为手机 0x12 的 [108] 值
 * @param state: 会话状态
 * @retval 收流中为 1，其余为 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] uint8_t ntripPhoneStatus(NtripState state) noexcept;

/**
 * @brief 把 NTRIP 会话快照映射为 0x12 v1 的 tls_state/conn_state/conn_error
 * @param in: 会话、错误与 4G 状态
 * @retval 只读运行态字段
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] NtripPhoneLinkStatus ntripPhoneLinkStatus(const NtripPhoneLinkInput &in) noexcept;

/**
 * @brief 解码 0x12 v1 SET 扩展（偏移 112–123），0xFF 字段保持 cfg 原值
 * @param in: 124 B 报文
 * @param[in,out] cfg: 已含基础字段的配置；失败不修改
 * @retval NtripPhoneError::kOk 成功
 * @retval NtripPhoneError::kLength 长度不是 124 B 或 ext_ver 不为 1
 * @retval NtripPhoneError::kValue 开关、GGA 周期或 RTCM 来源越界
 * @note 只读字段（114、116–120）在 SET 时忽略。
 */
[[nodiscard]] NtripPhoneError decodeNtripPhoneExt(std::span<const uint8_t> in,
                                                  NtripConfig &cfg) noexcept;

/**
 * @brief 编码 0x12 v1 扩展（偏移 112–123）
 * @param cfg: 当前配置
 * @param caState: ca/ntrip 槽状态（0 未导入/1 有效/2 过期/3 时间未知）
 * @param status: 只读运行态
 * @param[out] out: 12 B 扩展
 * @note 纯函数，线程/ISR 安全。
 */
void encodeNtripPhoneExt(const NtripConfig &cfg, uint8_t caState,
                         const NtripPhoneLinkStatus &status,
                         std::span<uint8_t, kNtripPhoneExtBytes> out) noexcept;

/**
 * @brief 把挂载点缓存编码为 0x11 应答（[0]=1 [1]=n，[4] 起 n×16 B）
 * @param mounts: 缓存中的有效定宽字段，至多编码前 32 条
 * @param[out] out: 输出缓冲（至少 4+n×16）
 * @retval 写入字节数；缓冲不足返回 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] size_t encodeNtripMounts(std::span<const NtripMountName> mounts,
                                       std::span<uint8_t> out) noexcept;

} // namespace cellular
