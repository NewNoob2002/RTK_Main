// GNSS App 数据通路（ADR-0011）：最新帧缓存、统一输出配置与输出计划、跨任务订阅状态。
// 线程安全：GnssLatestCache 与 GnssAppSubState 通过注入的 LockOps 保护（DataCenter::mux）；classify/GnssOutConfig
// 为纯函数/值对象。ISR 安全：否。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "core/services/GnssService.hpp"
#include "fw/Lock.hpp"
#include "fw/Result.hpp"
#include "fw/Status.hpp"
#include "gnss/Receiver.hpp"

namespace app::data {

inline constexpr size_t kGnssAppMsgCount = core::services::kGnssMsgCount; // 6
inline constexpr size_t kGnssMaxQueryBytes = 256U;
// NAV-SAT 与 SATSINFOA 共用一个 256 B 正文槽；BASEINFOA 占独立槽。
inline constexpr size_t kGnssLatestTypeCount = gnss::kOutputMsgCount;
inline constexpr size_t kGnssLegacyLatestBytes = kGnssAppMsgCount * kGnssMaxQueryBytes;
inline constexpr size_t kGnssLatestTotalBytes = kGnssLegacyLatestBytes + gnss::kBaseInfoMaxFrame;
inline constexpr uint8_t kGnssOutMaskAll = 0x3FU;

inline constexpr std::array<size_t, kGnssLatestTypeCount> kGnssLatestCaps = {
    256U, 4096U, 1024U, 256U, 256U, 256U, 0U, gnss::kBaseInfoMaxFrame, gnss::kNavSatMaxFrame,
};
inline constexpr std::array<size_t, kGnssLatestTypeCount> kGnssLatestOffsets = {
    0U,
    256U,
    512U,
    768U,
    1024U,
    1280U,
    kGnssLegacyLatestBytes,
    kGnssLegacyLatestBytes,
    kGnssMaxQueryBytes,
};

/**
 * @brief 返回 typeIdx（0..5）对应的可读语句短名。线程/ISR 安全：是。
 * @param typeIdx: App 语句下标（0..5）
 * @retval 下标对应语句的静态短名；越界返回 ?
 */
[[nodiscard]] const char *gnssTypeName(size_t typeIdx) noexcept;

/**
 * @brief 返回协议 msgId 对应的 typeIdx（0..5）；未知返回 std::nullopt。线程/ISR 安全：是。
 * @param msgId: 协议消息 ID
 * @retval 已知消息的下标；未知消息返回 std::nullopt
 */
[[nodiscard]] std::optional<uint8_t> gnssTypeFromMsgId(uint16_t msgId) noexcept;

inline constexpr uint32_t kUseOutputDefault = UINT32_MAX;
inline constexpr uint32_t kMaxOutputPeriodMs = 128000U;

/** NVS v2 覆盖项。缺项使用当前接收机默认值；0 显式关闭。 */
struct GnssOutConfig {
    static constexpr uint8_t kCurrentVersion = 2U;
    static constexpr size_t kLegacyBlobBytes = 8U;
    static constexpr size_t kMaxEntries = gnss::kCatalogSlotCount;
    static constexpr size_t kBlobBytes = 2U + 4U * kMaxEntries + 4U;

    /** @brief 取得无覆盖项的默认配置。 @retval 空覆盖表。 @note 线程/ISR 安全。 */
    [[nodiscard]] static constexpr GnssOutConfig defaults() noexcept
    {
        return {};
    }

    /** @brief 查询持久化覆盖。 @param id: 报文 ID。 @retval 周期（含 0）或空。 @note 线程/ISR 安全。 */
    [[nodiscard]] std::optional<uint32_t> period(uint16_t id) const noexcept;

    /** @brief 增删单条覆盖。 @param id: 报文 ID。 @param periodMs: 周期，kUseOutputDefault 删除覆盖。 @retval 更新结果。 @note 调用方独占。 */
    [[nodiscard]] fw::Result set(uint16_t id, uint32_t periodMs) noexcept;

    /** @brief 统计当前型号不认识的覆盖项。 @param catalog: 型号目录。 @retval 未应用的 ID 数量。 @note 线程/ISR 安全。 */
    [[nodiscard]] uint8_t ignored(std::span<const gnss::MsgDesc> catalog) const noexcept;

    /** @brief 编码自带 CRC 的 v2 覆盖表。 @param[out] out: 字节缓冲。 @param[out] len: 成功时写入长度。 @retval 编码结果。 @note 线程安全，非 ISR。 */
    [[nodiscard]] fw::Result encode(std::span<uint8_t> out, size_t &len) const noexcept;

    /** @brief 解码 v2 覆盖表。 @param in: 完整 blob。 @param[out] out: 成功才替换覆盖表。 @retval 解码状态。 @note 线程安全，非 ISR。 */
    [[nodiscard]] static fw::Result decode(std::span<const uint8_t> in,
                                           GnssOutConfig &out) noexcept;

    /** @brief 从 v1 迁移六种语句与旧 GSV 开关。 @param in: v1 blob。 @param rateHz: 旧定位频率。 @param gsv: 旧 GSV 开关。 @param[out] out: 转换结果。 @retval 解码状态。 @note 线程安全，非 ISR。 */
    [[nodiscard]] static fw::Result migrate(std::span<const uint8_t> in, uint8_t rateHz, bool gsv,
                                            GnssOutConfig &out) noexcept;

    friend constexpr bool operator==(const GnssOutConfig &, const GnssOutConfig &) = default;

private:
    // 低 12 位为 ID，余位为毫秒；ID 0 为空槽。紧凑值对象可直接用 Slot 跨任务复制。
    std::array<uint32_t, kMaxEntries> entries_{};
};

/** @brief 按型号取已编入的静态目录。 @param model: 探测型号。 @retval 目录，未知型号为空。 @note 线程安全。 */
[[nodiscard]] std::span<const gnss::MsgDesc> outputCatalog(gnss::Model model) noexcept;

/** @brief 通过不区分 ASCII 大小写的名称查目录。 @param catalog: 型号目录。 @param name: 报文名称。 @retval 目录项或 nullptr。 @note 线程安全。 */
[[nodiscard]] const gnss::MsgDesc *findOutputName(std::span<const gnss::MsgDesc> catalog,
                                                  std::string_view name) noexcept;

/** @brief 解析秒或 default。 @param text: 文本输入。 @param[out] periodMs: 毫秒或恢复默认标记。 @retval 是否合法。 @note 线程安全。 */
[[nodiscard]] bool parseOutputPeriod(std::string_view text, uint32_t &periodMs) noexcept;

/** @brief 写小数秒文本。 @param periodMs: 毫秒。 @param[out] out: 文本缓冲。 @retval 文本视图，过小返回空。 @note 线程安全。 */
[[nodiscard]] std::string_view formatOutputPeriod(uint32_t periodMs, std::span<char> out) noexcept;

/** @brief 换算当前频率下的型号默认输出周期。 @param desc: 目录项。 @param model: 接收机。 @param rateHz: 定位频率。 @retval 毫秒。 @note 线程安全。 */
[[nodiscard]] uint32_t defaultOutputPeriod(const gnss::MsgDesc &desc, gnss::Model model,
                                           uint8_t rateHz) noexcept;

/** @brief 判断当前型号能否使用显式周期。 @param desc: 目录项。 @param model: 接收机。 @param rateHz: 定位频率。 @param periodMs: 毫秒。 @retval 是否可下发。 @note 线程安全。 */
[[nodiscard]] bool allowsOutputPeriod(const gnss::MsgDesc &desc, gnss::Model model, uint8_t rateHz,
                                      uint32_t periodMs) noexcept;

struct OutputPeriodOptions {
    static constexpr size_t kCapacity = 12U;
    std::array<uint16_t, kCapacity> values{};
    uint8_t count = 0U;

    /** @brief 取得本次筛选的周期。 @retval 有效周期切片。 @note 线程安全。 */
    [[nodiscard]] std::span<const uint16_t> view() const noexcept
    {
        return std::span{values}.first(count);
    }
};

/** @brief 列出当前型号和导航频率下的可选周期。 @param desc: 目录项。 @param model: 接收机型号。 @param rateHz: 定位频率。 @retval 可选毫秒值。 @note 线程安全。 */
[[nodiscard]] OutputPeriodOptions outputPeriodOptions(const gnss::MsgDesc &desc, gnss::Model model,
                                                      uint8_t rateHz) noexcept;

/** @brief 将默认值或跨型号的覆盖解析为设备周期。 @param cfg: 用户覆盖。 @param desc: 目录项。 @param model: 接收机。 @param rateHz: 定位频率。 @retval 毫秒。 @note 线程安全。 */
[[nodiscard]] uint32_t resolveOutputPeriod(const GnssOutConfig &cfg, const gnss::MsgDesc &desc,
                                           gnss::Model model, uint8_t rateHz) noexcept;

/** @brief 按目录构造流动站及内部报文的输出计划。 @param out: 持久化覆盖。 @param model: 接收机型号。 @param rateHz: 定位频率。 @param port: 模块端口。 @retval 模块输出计划。 @note 线程安全。 */
[[nodiscard]] gnss::OutputPlan makeOutputPlan(const GnssOutConfig &out, gnss::Model model,
                                              uint8_t rateHz, uint8_t port) noexcept;

struct GnssLatestSlotStats {
    uint16_t len = 0;
    uint16_t cap = 0;
    uint32_t updates = 0;
    uint32_t oversizeDrops = 0;
    uint32_t queryOversize = 0;
};

/** 按输出类型保存最新帧，供手机查询和原始帧读者使用。 */
class GnssLatestCache {
public:
    constexpr GnssLatestCache() noexcept = default;
    ~GnssLatestCache() = default;
    GnssLatestCache(const GnssLatestCache &) = delete;
    GnssLatestCache &operator=(const GnssLatestCache &) = delete;

    /**
     * @brief 启动前绑定跨任务锁。线程安全：仅启动前。
     * @param lock: 跨任务同步操作表
     * @note 仅启动前单线程调用，不阻塞，非 ISR。
     */
    void bindLock(fw::LockOps lock) noexcept
    {
        lock_ = lock;
    }

    /**
     * @brief 绑定外供缓冲并清零长度与统计。线程安全：仅启动前。
     * @param buf: 外供缓存，生命周期覆盖读写者
     * @retval kOk 缓存已绑定并清零统计
     * @retval kInvalidArg 缓冲为空或不足 kGnssLatestTotalBytes
     * @note 仅启动前单线程调用；内部使用已绑定锁，非 ISR。
     */
    [[nodiscard]] fw::Status init(std::span<uint8_t> buf) noexcept;

    /**
     * @brief 写入最新一条帧；超每类上限时丢弃并计 oversizeDrops，返回 false。线程安全：是（非 ISR）。
     * @param typeIdx: OutputMsg 下标
     * @param frame: 完整帧字节
     * @retval true 最新帧已更新
     * @retval false 下标非法、帧为空、缓存未绑定或帧超容量
     * @note 内部加锁，跨任务安全，非 ISR；超长帧计数并保持旧帧。
     */
    [[nodiscard]] bool update(uint8_t typeIdx, std::span<const uint8_t> frame) noexcept;

    /** @brief 记录分流或发布前丢弃的 NAV-SAT 超长帧。任务安全，非 ISR。 */
    void noteNavSatOversize() noexcept;

    /** @brief 重探接收机时使共享正文槽失效，保留诊断计数。任务安全，非 ISR。 */
    void invalidateSharedFrames() noexcept;

    /**
     * @brief 复制最新帧正文到 dst，正文上限 256 B。线程安全：是（非 ISR）。
     * @param typeIdx: OutputMsg 下标
     * @param[out] dst: 最新帧输出，失败不变
     * @retval ok=true 已复制最新帧
     * @retval oversize=true 帧超过该类型的查询上限或目标容量，目标不变
     * @retval 空结果 下标非法、未初始化或无帧，目标不变
     * @note 内部加锁，跨任务安全，非 ISR。
     */
    [[nodiscard]] core::services::GnssQueryResult query(uint8_t typeIdx,
                                                        std::span<uint8_t> dst) noexcept;

    /**
     * @brief 读取各类型的缓存与丢弃统计快照。线程安全：是（非 ISR）。
     * @retval 内部加锁复制的当前统计快照
     * @note 跨任务安全，内部加锁，非 ISR。
     */
    [[nodiscard]] std::array<GnssLatestSlotStats, kGnssLatestTypeCount> snapshot() const noexcept;

    /** @brief 复制缓存各类最大长度。 @retval 各类最大长度。 @note 任务安全，非 ISR。 */
    [[nodiscard]] std::array<uint16_t, kGnssLatestTypeCount> maxLengths() const noexcept;

    /** @brief 清除缓存诊断峰值及超限计数。 @note 任务安全，非 ISR。 */
    void resetPeaks() noexcept;

private:
    fw::LockOps lock_{};
    std::span<uint8_t> buf_{};
    std::array<uint16_t, kGnssLatestTypeCount> max_lengths_{};
    std::array<uint16_t, kGnssLatestTypeCount> lengths_{};
    std::array<uint32_t, kGnssLatestTypeCount> updates_{};
    std::array<uint32_t, kGnssLatestTypeCount> oversize_drops_{};
    std::array<uint32_t, kGnssLatestTypeCount> query_oversize_{};
};

struct GnssAppSubSnapshot {
    uint32_t activeMask = 0;
    std::array<uint32_t, kGnssAppMsgCount> periodsMs{};
    std::array<uint32_t, kGnssAppMsgCount> txSent{};
    std::array<uint32_t, kGnssAppMsgCount> skipped{};
    std::array<uint32_t, kGnssAppMsgCount> ringOversize{};
    uint32_t queryOversizeTotal = 0;
};

/** 跨任务（kLink 发布订阅配置，worker 更新发送数与跳过数，kIo 更新写入超限数）共享的 App 订阅与计数状态。 */
class GnssAppSubState {
public:
    constexpr GnssAppSubState() noexcept = default;
    ~GnssAppSubState() = default;
    GnssAppSubState(const GnssAppSubState &) = delete;
    GnssAppSubState &operator=(const GnssAppSubState &) = delete;

    /**
     * @brief 启动前绑定跨任务锁。线程安全：仅启动前。
     * @param lock: 跨任务同步操作表
     * @note 仅启动前单线程调用，不阻塞，非 ISR。
     */
    void bindLock(fw::LockOps lock) noexcept
    {
        lock_ = lock;
    }

    /**
     * @brief kLink 更新活跃订阅掩码与 6 路生效周期（ms）。线程安全：是（非 ISR）。
     * @param activeMask: 活跃订阅位掩码
     * @param periodsMs: 六类语句的实际周期（毫秒）
     * @note 仅 kLink 写入，内部加锁，非 ISR。
     */
    void setSubscription(uint32_t activeMask,
                         const std::array<uint32_t, kGnssAppMsgCount> &periodsMs) noexcept;

    /**
     * @brief worker 记录一帧已复制至 SPP merge 缓冲。线程安全：是（非 ISR）。
     * @param typeIdx: App 语句下标（0..5）
     * @note 内部加锁，越界下标忽略；发送与跳过计数由 worker 更新，超长计数由 kIo 更新，非 ISR。
     */
    void addTxSent(uint8_t typeIdx) noexcept;

    /**
     * @brief worker 记录一帧因质量门或周期节流跳过。线程安全：是（非 ISR）。
     * @param counts: 本轮分类型跳过数。
     * @note 内部加锁，非 ISR。
     */
    void addSkipped(const std::array<uint32_t, kGnssAppMsgCount> &counts) noexcept;

    /**
     * @brief kIo 记录一帧因超 App 环单条载荷上限（>cap-3）被 writer 丢弃。线程安全：是（非 ISR）。
     * @param typeIdx: App 语句下标（0..5）
     * @note 内部加锁，越界下标忽略；发送与跳过计数由 worker 更新，超长计数由 kIo 更新，非 ISR。
     */
    void addRingOversize(uint8_t typeIdx) noexcept;

    /**
     * @brief kLink 同步当前 queryOversize 累计值。线程安全：是（非 ISR）。
     * @param total: 查询超长累计值
     * @note 仅 kLink 写入，内部加锁，非 ISR。
     */
    void setQueryOversizeTotal(uint32_t total) noexcept;

    /**
     * @brief 读取完整快照，供 status / gnss status 展示。线程安全：是（非 ISR）。
     * @retval 内部加锁复制的当前统计快照
     * @note 跨任务安全，内部加锁，非 ISR。
     */
    [[nodiscard]] GnssAppSubSnapshot snapshot() const noexcept;

private:
    fw::LockOps lock_{};
    GnssAppSubSnapshot state_{};
};

} // namespace app::data
