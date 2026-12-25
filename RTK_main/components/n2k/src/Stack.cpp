// NMEA 2000 协议栈桥接与调度实现（ADR-0032）。
// 仅在 init() 经第三方 Open() 分配一次缓冲；poll()/sendNow() 零堆分配、不阻塞。
#include "n2k/Stack.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <new>

#include "NMEA2000.h"
#include "n2k/Encode.hpp"

namespace n2k {
namespace {

constexpr uint16_t kCanSendBufFrames = 32U;
constexpr uint8_t kCanMsgBufCount = 4U;
constexpr uint32_t kHeartbeatIntervalMs = 60000U;
constexpr uint32_t kHeartbeatOffsetMs = 1000U;
constexpr uint8_t kLoadEquivalency = 1U; // 50 mA 步进，1 表示 50 mA
constexpr uint16_t kN2kStdVersion = 2101U;
constexpr uint8_t kCertLevel = 0U; // ADR-0032：不做正式认证

// 各 PGN 初始错峰偏移（ms），避免多帧 PGN（129029/129540）在同一轮集中突占队列。
constexpr std::array<uint32_t, kPgnCount> kStaggerOffsetMs{
    10U,  // 129025
    25U,  // 129026
    40U,  // 129029（快包）
    120U, // 126992
    180U, // 129539
    260U, // 129540（快包）
    60U,  // 127250
    80U,  // 127257
};

// 协议栈广播的本节点可发送 PGN 清单（以 0 结尾）。
constexpr std::array<unsigned long, kPgnCount + 1U> kTransmitPgns{
    129025UL, 129026UL, 129029UL, 126992UL, 129539UL, 129540UL, 127250UL, 127257UL, 0UL,
};

/**
 * @brief 判断回绕安全的单调时钟是否已到达或超过目标时刻
 * @param nowMs: 当前毫秒时刻
 * @param dueMs: 目标毫秒时刻
 * @retval true 已到期
 * @retval false 尚未到期
 * @note 纯函数，支持 32 位毫秒计数器回绕。
 */
[[nodiscard]] constexpr bool timeReached(uint32_t nowMs, uint32_t dueMs) noexcept
{
    return static_cast<int32_t>(nowMs - dueMs) >= 0;
}

} // namespace

namespace detail {

/** 内部桥接类：把 tNMEA2000 的纯虚 CAN 接口转接到 CanOps，复用成员 txMsg_ 压低任务栈占用。 */
class N2kBridge final : public tNMEA2000 {
public:
    /**
     * @brief 以指定的底层 CAN 操作表构造桥接对象
     * @param ops: 底层 CAN 操作表
     * @note 仅 Stack::init() 原地构造，不触碰硬件。
     */
    explicit N2kBridge(CanOps ops) noexcept : ops_(ops) {}
    N2kBridge(const N2kBridge &) = delete;
    N2kBridge &operator=(const N2kBridge &) = delete;
    N2kBridge(N2kBridge &&) = delete;
    N2kBridge &operator=(N2kBridge &&) = delete;

    /**
     * @brief 打开底层 CAN 控制器
     * @retval true 底层打开成功
     * @retval false 回调缺失或底层打开失败
     * @note 由 tNMEA2000::Open() 在启动期调用。
     */
    bool CANOpen() override
    {
        return ops_.open != nullptr && ops_.open(ops_.ctx);
    }

    /**
     * @brief 非阻塞发送单帧 29 位扩展 CAN 帧
     * @param id: 29 位 CAN ID
     * @param len: 数据长度（0..8）
     * @param buf: 数据指针
     * @param waitSent: 协议栈等待提示（本工程非阻塞执行器忽略）
     * @retval true 已提交底层发送队列
     * @retval false 参数非法、回调缺失或底层队列满
     * @note 执行器任务调用，不阻塞、不分配堆。
     */
    bool CANSendFrame(unsigned long id, unsigned char len, const unsigned char *buf,
                      bool waitSent) override
    {
        static_cast<void>(waitSent);
        if (ops_.send == nullptr || len > 8U || (len > 0U && buf == nullptr)) {
            ++txFail_;
            return false;
        }
        const bool ok = ops_.send(ops_.ctx, static_cast<uint32_t>(id), len, buf);
        if (ok) {
            ++txFrames_;
        } else {
            ++txFail_;
        }
        return ok;
    }

    /**
     * @brief 非阻塞读取一帧收到的 29 位扩展 CAN 帧
     * @param[out] id: 输出 29 位 CAN ID
     * @param[out] len: 输出数据长度
     * @param[out] buf: 输出缓冲（至少 8 字节）
     * @retval true 读到一帧
     * @retval false 接收队列为空
     * @note 执行器任务调用，不阻塞、不分配堆。
     */
    bool CANGetFrame(unsigned long &id, unsigned char &len, unsigned char *buf) override
    {
        if (ops_.recv == nullptr || buf == nullptr) {
            return false;
        }
        CanFrame frame{};
        if (!ops_.recv(ops_.ctx, frame)) {
            return false;
        }
        const uint8_t n = frame.len <= 8U ? frame.len : uint8_t{8U};
        id = frame.id;
        len = n;
        if (n > 0U) {
            std::memcpy(buf, frame.data.data(), n);
        }
        ++rxFrames_;
        return true;
    }

    /**
     * @brief 填充静态产品信息成员并绑定到协议栈，避免额外堆分配
     * @param identity: 节点产品信息
     * @note 仅 init() 调用一次。
     */
    void applyProductInfo(const DeviceIdentity &identity) noexcept
    {
        productInfo_.Set(identity.serialCode != nullptr ? identity.serialCode : "000000",
                         identity.productCode,
                         identity.modelId != nullptr ? identity.modelId : "S20",
                         identity.swCode != nullptr ? identity.swCode : "0.0.0",
                         identity.modelVersion != nullptr ? identity.modelVersion : "V1.2",
                         kLoadEquivalency, kN2kStdVersion, kCertLevel);
        SetProductInformation(&productInfo_);
    }

    /**
     * @brief 立即允许首次 Open() 越过构造同毫秒的 OpenScheduler 严格大于判定
     * @note 上游 tNMEA2000 构造时设 OpenScheduler.FromNow(0)，IsTime() 用 N2kMillis64()>NextTime；
     *       同毫秒内直接调 Open() 会误返回 false，因此置 0 确保启动期立即执行 CANOpen() 与缓冲分配。
     */
    void allowImmediateOpen() noexcept
    {
        OpenScheduler = tN2kScheduler(0U);
    }

    /** @brief 返回可复用的发送报文槽，避免在任务栈上放置 248 B tN2kMsg。 @retval 报文引用。 */
    [[nodiscard]] tN2kMsg &txMsg() noexcept
    {
        return txMsg_;
    }

    /** @brief 累计发送成功帧数。 @retval 帧数。 */
    [[nodiscard]] uint32_t txFrames() const noexcept
    {
        return txFrames_;
    }
    /** @brief 累计接收帧数。 @retval 帧数。 */
    [[nodiscard]] uint32_t rxFrames() const noexcept
    {
        return rxFrames_;
    }
    /** @brief 累计发送失败帧数。 @retval 帧数。 */
    [[nodiscard]] uint32_t txFail() const noexcept
    {
        return txFail_;
    }

protected:
    ~N2kBridge() = default;

private:
    CanOps ops_{};
    tProductInformation productInfo_{};
    tN2kMsg txMsg_{};
    uint32_t txFrames_ = 0U;
    uint32_t rxFrames_ = 0U;
    uint32_t txFail_ = 0U;
};

} // namespace detail

bool Stack::init(const DeviceIdentity &identity, CanOps ops, const PgnConfig &config,
                 uint32_t nowMs) noexcept
{
    static_assert(sizeof(detail::N2kBridge) <= kBridgeStorageBytes,
                  "Stack::kBridgeStorageBytes is smaller than N2kBridge");
    static_assert(alignof(detail::N2kBridge) <= alignof(std::max_align_t),
                  "N2kBridge alignment exceeds max_align_t");
    if (bridge_ != nullptr || ops.open == nullptr || ops.send == nullptr || ops.recv == nullptr) {
        return false;
    }
    bridge_ = ::new (static_cast<void *>(bridgeStorage_.data())) detail::N2kBridge(ops);

    bridge_->SetN2kCANSendFrameBufSize(kCanSendBufFrames);
    bridge_->SetN2kCANMsgBufSize(kCanMsgBufCount);
    bridge_->applyProductInfo(identity);
    bridge_->SetDeviceInformation(identity.uniqueNumber & kMaxUniqueNumber, identity.deviceFunction,
                                  identity.deviceClass, identity.manufacturerCode,
                                  identity.industryGroup);
    bridge_->SetMode(tNMEA2000::N2km_NodeOnly, identity.sourceAddress);
    bridge_->EnableForward(false);
    bridge_->ExtendTransmitMessages(kTransmitPgns.data());
    bridge_->SetHeartbeatIntervalAndOffset(kHeartbeatIntervalMs, kHeartbeatOffsetMs);
    bridge_->allowImmediateOpen();

    open_ = bridge_->Open();
    config_ = config;
    for (size_t i = 0U; i < kPgnCount; ++i) {
        nextDueMs_[i] = nowMs + kStaggerOffsetMs[i];
    }
    return open_;
}

void Stack::parseOnly() noexcept
{
    if (!open_ || bridge_ == nullptr) {
        return;
    }
    bridge_->ParseMessages();
}

void Stack::poll(uint32_t nowMs, const InputSnapshot &in) noexcept
{
    if (!open_ || bridge_ == nullptr) {
        return;
    }
    bridge_->ParseMessages();
    lastAvailableMask_ = in.availableMask;

    bool sentAny = false;
    for (size_t i = 0U; i < kPgnCount; ++i) {
        // i 位于 0..kPgnCount-1，转 Pgn 安全。
        const auto pgn = static_cast<Pgn>(i);
        const uint16_t period = config_.periodMs[i];
        if (period == 0U || (in.availableMask & pgnBit(pgn)) == 0U) {
            continue;
        }
        if (!timeReached(nowMs, nextDueMs_[i])) {
            continue;
        }
        nextDueMs_[i] = nowMs + period;
        tN2kMsg &msg = bridge_->txMsg();
        msg.Clear();
        if (detail::encodePgn(pgn, sid_, in, msg) && bridge_->SendMsg(msg)) {
            ++pgnSent_[i];
            sentAny = true;
        }
    }
    if (sentAny) {
        ++sid_;
    }
}

bool Stack::sendNow(Pgn pgn, const InputSnapshot &in) noexcept
{
    const auto idx = static_cast<size_t>(pgn);
    if (!open_ || bridge_ == nullptr || idx >= kPgnCount) {
        return false;
    }
    tN2kMsg &msg = bridge_->txMsg();
    msg.Clear();
    if (!detail::encodePgn(pgn, sid_, in, msg)) {
        return false;
    }
    if (!bridge_->SendMsg(msg)) {
        return false;
    }
    ++pgnSent_[idx];
    ++sid_;
    return true;
}

void Stack::setConfig(const PgnConfig &config, uint32_t nowMs) noexcept
{
    for (size_t i = 0U; i < kPgnCount; ++i) {
        if (PgnConfig::isValidPeriod(config.periodMs[i]) &&
            config_.periodMs[i] != config.periodMs[i]) {
            config_.periodMs[i] = config.periodMs[i];
            nextDueMs_[i] = nowMs + kStaggerOffsetMs[i];
        }
    }
}

Stats Stack::stats() const noexcept
{
    Stats out{};
    out.open = open_;
    out.availableMask = lastAvailableMask_;
    out.pgnSent = pgnSent_;
    if (bridge_ != nullptr) {
        out.sourceAddress = bridge_->GetN2kSource();
        out.txFrames = bridge_->txFrames();
        out.rxFrames = bridge_->rxFrames();
        out.txFail = bridge_->txFail();
    }
    return out;
}

} // namespace n2k
