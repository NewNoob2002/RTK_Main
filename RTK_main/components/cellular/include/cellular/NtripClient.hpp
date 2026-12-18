// NTRIP Rev1/Rev2 请求、响应分帧、sourcetable 与 GGA 调度（ADR-0021 §2.6，N2）。
// 纯 C++20，无 IDF/FreeRTOS 头；单一执行器驱动，不分配堆、不阻塞、非 ISR。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "cellular/NtripTypes.hpp"

namespace cellular {

/**
 * @brief 检查已由 GNSS 解帧的 GGA 质量字段。
 * @param gga: 单条 NMEA 帧。
 * @retval true 为卫星定位或差分解。
 * @note 纯函数，校验和由上游解帧器检查。
 */
[[nodiscard]] constexpr bool hasValidGgaFix(std::span<const uint8_t> gga) noexcept
{
    constexpr size_t kSentence = 3U;
    constexpr size_t kPrefix = kSentence + 4U;
    constexpr unsigned kQualityField = 6U;
    if (gga.size() < kPrefix || gga[0] != '$' ||
        !((gga[1] == 'G' && gga[2] >= 'A' && gga[2] <= 'Z') || (gga[1] == 'B' && gga[2] == 'D')) ||
        gga[kSentence] != 'G' || gga[kSentence + 1U] != 'G' || gga[kSentence + 2U] != 'A' ||
        gga[kPrefix - 1U] != ',') {
        return false;
    }
    unsigned commas = 1U;
    for (size_t i = kPrefix; i < gga.size(); ++i) {
        const auto ch = gga[i];
        if (ch < ' ' || ch > '~' || ch == '*' || ch == '$') {
            return false;
        }
        if (ch == ',' && ++commas == kQualityField) {
            if (gga.size() - i <= 2U || gga[i + 2U] != ',') {
                return false;
            }
            const auto quality = gga[i + 1U];
            return (quality >= '1' && quality <= '5') || quality == '9';
        }
    }
    return false;
}

/** 单条 NTRIP 请求最大字节数（QISEND 单次 ≤256 B，但 Header 可更长；调用方按块发送）。 */
inline constexpr size_t kNtripRequestBytes = 448U;
/** User-Agent 中的固件版本。 */
inline constexpr std::string_view kNtripUserAgentVersion = "3.1.0";
/** 静默断流阈值。 */
inline constexpr uint32_t kNtripSilenceMs = 30000U;
/** 连续认证失败停止重试的阈值。 */
inline constexpr uint8_t kNtripAuthFailLimit = 2U;

/** 请求字段（视图，调用方保证生命周期覆盖 makeNtripRequest）。 */
struct NtripRequest final {
    std::string_view host{};
    std::string_view mount{};
    std::string_view user{};
    std::string_view pass{};
    uint16_t port = kNtripDefaultPort;
    bool table = false;
    std::string_view version = kNtripUserAgentVersion;
    bool rev2 = false;
};

/**
 * @brief 构造 NTRIP Rev1/Rev2 请求（HTTP/1.1、Basic 认证、User-Agent、Host）
 * @param req: 请求字段
 * @param[out] out: 输出缓冲
 * @retval 写入字节数；字段非法或缓冲不足返回 0
 * @note 用户名为空时省略 Authorization；纯函数，线程/ISR 安全。
 */
[[nodiscard]] size_t makeNtripRequest(const NtripRequest &req, std::span<char> out) noexcept;

/**
 * @brief 把用户名/密码编码为 Base64（不含前缀）
 * @param user: 用户名
 * @param pass: 密码
 * @param[out] out: 输出缓冲
 * @retval 写入字符数；缓冲不足返回 0
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] size_t encodeBasicCredentials(std::string_view user, std::string_view pass,
                                            std::span<char> out) noexcept;

/** NTRIP 会话状态机与协议解析器。 */
class NtripClient final {
public:
    constexpr NtripClient() noexcept = default;
    ~NtripClient() = default;
    NtripClient(const NtripClient &) = delete;
    NtripClient &operator=(const NtripClient &) = delete;
    NtripClient(NtripClient &&) = delete;
    NtripClient &operator=(NtripClient &&) = delete;

    /**
     * @brief 开始一次请求；发布缓存由调用方在表收齐后更新
     * @param table: true 拉取 sourcetable，false 收 RTCM 流
     * @param changed: 配置已变更（清除认证失败锁）
     * @param nowMs: 当前 tick 毫秒
     * @note 仅 kNet 任务。
     */
    void connect(bool table, bool changed, uint32_t nowMs) noexcept;

    /**
     * @brief 停止当前会话并回到 Idle（保留挂载点缓存与认证锁）
     * @note 仅 kNet 任务。
     */
    void stop() noexcept;

    /**
     * @brief socket 已打开，进入 Requesting
     * @param nowMs: 当前 tick 毫秒
     * @note 仅 kNet 任务。
     */
    void opened(uint32_t nowMs) noexcept;

    /**
     * @brief socket 已关闭；未完成的流/表会话转入 Error(kLink)
     * @note 仅 kNet 任务。
     */
    void closed() noexcept;

    /** @brief 发布 TLS 准备阶段的错误。 @param error: CA 或模组配置错误。 @note 仅 kNet。 */
    void transportFailed(NtripError error) noexcept
    {
        fail(error);
    }

    /**
     * @brief 非分块响应的兼容接口；分块流请使用回调重载
     * @param bytes: 本块字节
     * @param nowMs: 当前 tick 毫秒
     * @retval Streaming 时的 RTCM 子切片；头部或表数据返回空
     * @note 仅 kNet 任务。
     */
    [[nodiscard]] std::span<const uint8_t> receive(std::span<const uint8_t> bytes,
                                                   uint32_t nowMs) noexcept;

    /**
     * @brief 同步分发解帧后的 RTCM，源表由客户端内部消费。
     * @param bytes: 任意边界的网络数据。
     * @param nowMs: 当前单调毫秒。
     * @param onPayload: 每个连续数据片的回调，视图仅在回调期间有效。
     * @param ctx: 用户上下文。
     * @note 仅 kNet，回调不得重入。
     */
    void receive(std::span<const uint8_t> bytes, uint32_t nowMs,
                 void (*onPayload)(void *, std::span<const uint8_t>) noexcept, void *ctx) noexcept;

    /**
     * @brief 检查响应/流静默超时
     * @param nowMs: 当前 tick 毫秒
     * @retval true 本次新发生超时（状态已转 Error(kTimeout)）
     * @note 仅 kNet 任务。
     */
    [[nodiscard]] bool expire(uint32_t nowMs) noexcept;

    /**
     * @brief 判断是否该发 GGA
     * @param nowMs: 当前 tick 毫秒
     * @param intervalS: 间隔秒（0 关闭）
     * @param allowed: Q1 门控是否放行
     * @retval true 应发送
     * @note 只在 Streaming 且门控放行时返回 true。
     */
    [[nodiscard]] bool ggaDue(uint32_t nowMs, uint8_t intervalS, bool allowed) const noexcept;

    /**
     * @brief 记录 GGA 发送时间
     * @param nowMs: 当前 tick 毫秒
     * @note 仅 kNet 任务。
     */
    void ggaSent(uint32_t nowMs) noexcept
    {
        lastGgaMs_ = nowMs;
    }

    /**
     * @brief 记录 Q1 门控后的最新 GGA 时间；门控阻断时调用方不更新
     * @param nowMs: 当前 tick 毫秒
     * @note 仅 kNet 任务。
     */
    void noteGga(uint32_t nowMs) noexcept
    {
        lastGgaAvailableMs_ = nowMs;
        ggaAvailable_ = true;
    }

    /** @brief 当前会话状态。 @retval 状态枚举。 */
    [[nodiscard]] NtripState state() const noexcept
    {
        return state_;
    }

    /** @brief 当前错误原因。 @retval 错误枚举。 */
    [[nodiscard]] NtripError error() const noexcept
    {
        return error_;
    }

    /** @brief 连续认证失败后是否仍允许重试。 @retval true 允许。 */
    [[nodiscard]] bool retry() const noexcept
    {
        return authFailures_ < kNtripAuthFailLimit;
    }

    /** @brief 本次连接是否为表请求。 @retval true 表请求。 */
    [[nodiscard]] bool table() const noexcept
    {
        return table_;
    }

    /** @brief 表是否收齐（收到 ENDSOURCETABLE）。 @retval true 收齐。 */
    [[nodiscard]] bool tableDone() const noexcept
    {
        return tableDone_;
    }

    /** @brief 当前表解析结果。 @retval 有效条目视图。 */
    [[nodiscard]] std::span<const NtripMountName> mounts() const noexcept
    {
        return std::span{mounts_.names}.first(mounts_.count);
    }

    /** @brief 当前表解析结果。 @retval 缓存副本视图。 */
    [[nodiscard]] const NtripMounts &mountCache() const noexcept
    {
        return mounts_;
    }

    /** @brief 最近一次 caster 状态行的状态码（ICY/HTTP/SOURCETABLE）。 @retval 100–999，未收到为 0。 */
    [[nodiscard]] uint16_t responseCode() const noexcept
    {
        return responseCode_;
    }

    /** @brief Streaming 收到的 RTCM 字节数。 @retval 累计字节。 */
    [[nodiscard]] uint32_t streamBytes() const noexcept
    {
        return streamBytes_;
    }

    /** @brief Streaming 收到的 RTCM 块数。 @retval 累计块。 */
    [[nodiscard]] uint32_t streamBlocks() const noexcept
    {
        return streamBlocks_;
    }

    /** @brief 最近一次收到流数据的时间。 @retval tick 毫秒。 */
    [[nodiscard]] uint32_t lastDataMs() const noexcept
    {
        return lastDataMs_;
    }

    /** @brief 连续认证失败次数。 @retval 次数。 */
    [[nodiscard]] uint8_t authFailures() const noexcept
    {
        return authFailures_;
    }

    /** @brief 当前源表非空 STR 条数，包含过长、含非可见字符及超出回包容量的项。 @retval 挂载点数量。 @note 仅 kNet。 */
    [[nodiscard]] uint32_t tableMountCount() const noexcept
    {
        return tableMountCount_;
    }

    /** @brief 当前源表因名称过长（>16 字符）跳过的条数。 @retval 跳过次数。 @note 仅 kNet。 */
    [[nodiscard]] uint32_t tableSkippedLong() const noexcept
    {
        return tableSkippedLong_;
    }

    /** @brief 当前源表因名称含空白或不可见字符跳过的条数。 @retval 跳过次数。 @note 仅 kNet。 */
    [[nodiscard]] uint32_t tableSkippedInvalid() const noexcept
    {
        return tableSkippedInvalid_;
    }

    /** @brief 清除串流重试限制。 @note 配置变更或手动启停时调用。 */
    void resetRetryWait() noexcept
    {
        waitingFix_ = false;
        backingOff_ = false;
        silentCount_ = 0U;
    }

    /** @brief 推进串流等待并记录会话内定位。 @param nowMs: 单调毫秒。 @param valid: 缓存帧通过定位复核。 @note 每轮在超时判断前调用。 */
    void pollRetry(uint32_t nowMs, bool valid) noexcept;

    /** @brief 查询等待原因。 @retval 静态名称。 @note 仅用于诊断。 */
    [[nodiscard]] const char *waitReason() const noexcept
    {
        return waitingFix_ ? "waiting_fix" : (backingOff_ ? "silent_backoff" : "none");
    }
    /** @brief 查询串流限制。 @retval 是否暂停打开。 @note 不限制拉表。 */
    [[nodiscard]] bool held() const noexcept
    {
        return waitingFix_ || backingOff_;
    }
    /** @brief 查询连续静默次数。 @retval 次数。 @note 饱和计数。 */
    [[nodiscard]] uint32_t silentCount() const noexcept
    {
        return silentCount_;
    }
    /** @brief 查询退避剩余时间。 @param nowMs: 单调毫秒。 @retval 剩余毫秒。 @note 等定位无定时器。 */
    [[nodiscard]] uint32_t remainingMs(uint32_t nowMs) const noexcept
    {
        return backingOff_ && static_cast<int32_t>(retryAt_ - nowMs) > 0 ? retryAt_ - nowMs : 0U;
    }

private:
    bool waitingFix_ = false;
    bool backingOff_ = false;
    bool hadFix_ = false;
    bool hadPayload_ = false;
    uint32_t silentCount_ = 0U;
    uint32_t retryAt_ = 0U;
    /** @brief 记录错误。 @param error: 原因。 */
    void fail(NtripError error) noexcept;
    /** @brief 消费一行头部或 sourcetable。 @param nowMs: 当前 tick。 */
    void lineDone(uint32_t nowMs) noexcept;
    /** @brief 解析挂载点表中的行。 @param line: 行前缀。 @param overflow: 已丢弃行尾。 */
    void tableLine(std::string_view line, bool overflow) noexcept;
    /** @brief 解析首次状态行。 @param line: HTTP/ICY/SOURCETABLE 状态。 */
    void responseLine(std::string_view line) noexcept;

    /** @brief 消费一个行字节。 @param ch: 输入字符。 @param nowMs: 单调毫秒。 */
    void lineByte(char ch, uint32_t nowMs) noexcept;
    /** @brief 跳过响应头和块边界，返回下一段连续正文。
     * @param[in,out] bytes: 未处理网络数据。 @param nowMs: 单调毫秒。
     * @retval 正文片段，尚未就绪或出错时为空。 @note 仅 kNet。 */
    std::span<const uint8_t> nextBody(std::span<const uint8_t> &bytes, uint32_t nowMs) noexcept;
    /** @brief 消费块边界字符。 @param ch: 输入字符。 @return 格式有效。 */
    bool chunkByte(char ch) noexcept;
    /** @brief 消费块长或扩展。 @param ch: 输入字符。 @return 格式有效。 */
    bool sizeByte(char ch) noexcept;
    enum class Chunk : uint8_t { kFirst, kSize, kExt, kSizeLf, kData, kCr, kLf, kEndCr, kEndLf };
    uint32_t remaining_{};
    Chunk chunk_{};
    bool chunked_{};
    bool transfer_{};
    NtripMounts mounts_{};
    std::array<char, 32U> line_{};
    uint32_t lastDataMs_ = 0U;
    uint32_t lastGgaMs_ = 0U;
    uint32_t lastGgaAvailableMs_ = 0U;
    uint32_t streamBytes_ = 0U;
    uint32_t streamBlocks_ = 0U;
    uint16_t lineLen_ = 0U;
    uint8_t authFailures_ = 0U;
    uint16_t responseCode_ = 0U; // stop() 清零，与 error_ 同生命周期。
    NtripState state_ = NtripState::kIdle;
    NtripError error_ = NtripError::kNone;
    bool headers_ = false;
    bool icy_ = false;
    bool lineOverflow_ = false;
    bool table_ = false;
    bool tableDone_ = false;
    bool ggaAvailable_ = false;
    uint32_t tableMountCount_ = 0U;
    uint32_t tableSkippedLong_ = 0U;
    uint32_t tableSkippedInvalid_ = 0U;
};

/**
 * @brief 状态名（控制台/OLED）
 * @param state: 状态
 * @retval 静态字符串
 * @note 纯函数。
 */
[[nodiscard]] const char *ntripStateName(NtripState state) noexcept;

/**
 * @brief 错误名（控制台/OLED）
 * @param error: 错误
 * @retval 静态字符串
 * @note 纯函数。
 */
[[nodiscard]] const char *ntripErrorName(NtripError error) noexcept;

} // namespace cellular
