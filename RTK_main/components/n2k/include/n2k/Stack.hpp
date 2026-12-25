// NMEA 2000 协议栈封装（ADR-0032）：隔离第三方 NMEA2000.h，统一初始化、轮询调度与统计。
// init() 仅启动阶段调用一次（触发协议库一次性缓冲分配）；poll() 零堆分配、不阻塞，非 ISR。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "n2k/Types.hpp"

namespace n2k {

namespace detail {
class N2kBridge;
} // namespace detail

/** NMEA 2000 协议栈门面；内部以定长对齐存储原地托管桥接对象，不向外暴露 NMEA2000.h。 */
class Stack final {
public:
    constexpr Stack() noexcept = default;
    ~Stack() = default;
    Stack(const Stack &) = delete;
    Stack &operator=(const Stack &) = delete;
    Stack(Stack &&) = delete;
    Stack &operator=(Stack &&) = delete;

    /**
     * @brief 配置节点身份、CAN 回调并打开协议栈（仅允许成功初始化一次）
     * @param identity: 节点唯一号、设备类别/功能、厂商码与产品信息
     * @param ops: 底层 CAN 打开与非阻塞收发操作表
     * @param config: 各 PGN 初始发送周期
     * @param nowMs: 当前单调毫秒时间，用于初始化错峰调度基线
     * @retval true 打开成功
     * @retval false 参数非法、重复打开或底层 CAN 打开失败
     * @note 仅启动任务单线程调用一次；协议库内部在 Open() 分配一次工作缓冲，此后零堆分配。
     */
    [[nodiscard]] bool init(const DeviceIdentity &identity, CanOps ops, const PgnConfig &config,
                            uint32_t nowMs) noexcept;

    /**
     * @brief 驱动协议栈收发与周期性 PGN 发布
     * @param nowMs: 当前单调毫秒时间
     * @param in: 只读定位/卫星/航向/姿态快照与可用 PGN 掩码
     * @note 仅执行器单任务周期调用，不阻塞、不分配堆，非 ISR。
     */
    void poll(uint32_t nowMs, const InputSnapshot &in) noexcept;

    /**
     * @brief 立即尝试编码并发送单条指定 PGN（供回环自测或按需触发使用）
     * @param pgn: 目标 PGN
     * @param in: 输入快照
     * @retval true 已成功提交给协议栈
     * @retval false 栈未打开、数据不可用或发送队列满
     * @note 单任务调用，不阻塞、不分配堆，非 ISR。
     */
    [[nodiscard]] bool sendNow(Pgn pgn, const InputSnapshot &in) noexcept;

    /**
     * @brief 仅推进协议栈接收处理（地址声明、请求应答与心跳），不触发周期发送
     * @note 单任务调用，不阻塞、不分配堆，非 ISR。
     */
    void parseOnly() noexcept;

    /**
     * @brief 更新 PGN 发送周期配置（保留当前错峰相位，周期变更时重置该项计时）
     * @param config: 新的周期表
     * @param nowMs: 当前单调毫秒时间
     * @note 单任务调用，不阻塞、不分配堆，非 ISR。
     */
    void setConfig(const PgnConfig &config, uint32_t nowMs) noexcept;

    /**
     * @brief 读取当前 PGN 周期配置
     * @retval 当前周期配置副本
     * @note 单任务调用，不阻塞，非 ISR。
     */
    [[nodiscard]] PgnConfig config() const noexcept
    {
        return config_;
    }

    /**
     * @brief 读取当前统计与状态快照
     * @retval 统计快照（含动态地址声明后的最新源地址）
     * @note 单任务调用，不阻塞，非 ISR。
     */
    [[nodiscard]] Stats stats() const noexcept;

    /**
     * @brief 查询协议栈是否已完成打开
     * @retval true 已打开
     * @retval false 未初始化或打开失败
     * @note 纯查询，非 ISR。
     */
    [[nodiscard]] bool isOpen() const noexcept
    {
        return open_;
    }

private:
    static constexpr size_t kBridgeStorageBytes = 1024U;
    alignas(std::max_align_t) std::array<uint8_t, kBridgeStorageBytes> bridgeStorage_{};
    detail::N2kBridge *bridge_ = nullptr;
    bool open_ = false;
    PgnConfig config_{};
    std::array<uint32_t, kPgnCount> nextDueMs_{};
    uint8_t sid_ = 0U;
    uint8_t lastAvailableMask_ = 0U;
    std::array<uint32_t, kPgnCount> pgnSent_{};
};

} // namespace n2k
