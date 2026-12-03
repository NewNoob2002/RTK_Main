// N3a 线路协议值类型与请求缓存。仅 kNet 使用，无堆分配。
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "web_proto/JsonParser.hpp"

namespace web {
class JsonWriter;
}

namespace app::mqtt {

inline constexpr size_t kRxBytes = 200U;
// GGA 在异常控制字符全部转义时仍有足够输出空间。
inline constexpr size_t kTxBytes = 1024U;
inline constexpr uint16_t kTlsPort = 8883U;
inline constexpr uint16_t kDefaultIntervalS = 5U;
inline constexpr uint16_t kMaxIntervalS = 3600U;

struct Config {
    std::array<char, 64U> host{};
    std::array<char, 64U> pass{};
    uint16_t port = kTlsPort;
    uint16_t interval = kDefaultIntervalS;
    bool tls = true;
    bool enable = false;
};

enum class State : uint8_t { kIdle, kConnecting, kOnline, kBackoff, kClosing };

struct Status {
    State state = State::kIdle;
    int32_t lastError = 0;
    uint32_t connects = 0U;
    uint32_t pubOk = 0U;
    uint32_t pubFail = 0U;
    uint32_t rxMsgs = 0U;
    uint32_t rxDropped = 0U;
    uint32_t lastPubMs = 0U;
};

struct DeviceState {
    std::string_view fix = "none";
    uint8_t alarm = 0U;
};

struct Warning {
    uint32_t receivedMs = 0U;
    float precision = 0.0F;
    uint8_t value = 0U;
    bool present = false;
};

/** @brief 解码旧版 warning。 @param json: 线路 JSON。 @param now: 接收时刻。 @param out: 成功后更新的快照。 @retval 已解码。 @note 纯函数。 */
[[nodiscard]] bool decodeWarning(std::string_view json, uint32_t now, Warning &out) noexcept;

/** @brief 解码旧版 warning（调用方提供 token 暂存）。 @param json: 线路 JSON。 @param now: 接收时刻。 @param out: 成功后更新的快照。 @param tokens: 解析用 token 暂存，容量不足按失败处理。 @retval 已解码。 @note 纯函数；不占调用栈上的 token 数组。 */
[[nodiscard]] bool decodeWarning(std::string_view json, uint32_t now, Warning &out,
                                 std::span<web::JsonToken> tokens) noexcept;

/** @brief 编码旧版遥测。 @param w: 编码暂存。 @param out: 输出。 @param sn: 设备序列号。 @param gga: 门控后的定位行。 @param alarm: 当前报警值。 @retval 输出视图，空表示失败。 @note 纯函数。 */
[[nodiscard]] std::string_view telemetry(web::JsonWriter &w, std::span<char> out,
                                         std::string_view sn, std::string_view gga,
                                         uint8_t alarm) noexcept;

/** @brief 编码开机或恢复事件。 @param w: 编码暂存。 @param out: 输出。 @param version: 固件版本，空表示网络事件。 @param downSeconds: 网络中断秒数。 @retval 输出视图，空表示失败。 @note 纯函数。 */
[[nodiscard]] std::string_view event(web::JsonWriter &w, std::span<char> out,
                                     std::string_view version, uint32_t downSeconds) noexcept;

/** 读请求与未来异步写请求共用的应答入口。 */
class Requests final {
public:
    /**
     * @brief 处理请求或重发缓存。
     * @param w: 编码暂存。
     * @param json: 线路 JSON。
     * @param device: 本轮只读快照。
     * @param isWrite: 已注册写操作的分类函数，空表示无写操作。
     * @retval 应答视图，空表示无可用 id 或接纳为异步写；写接纳后由 completeWrite 结算。
     * @note 仅 kNet，视图有效到下次修改缓存。
     */
    [[nodiscard]] std::string_view
    handle(web::JsonWriter &w, std::string_view json, DeviceState device,
           bool (*isWrite)(std::string_view) noexcept = nullptr) noexcept;

    /** @brief 序列号切换时失效所有缓存。 @note 仅 kNet。 */
    void clear() noexcept;

    /** @brief 当前正在执行的写请求。 @param id: 在途 id。 @retval 有在途写请求。 @note 仅 kNet。 */
    [[nodiscard]] bool activeWrite(uint32_t &id) const noexcept;

    /** @brief 借出解析用 token 暂存。 @retval token 数组视图。 @note 仅 kNet；与 handle 互斥使用（同一接收回调内只走其一）。 */
    [[nodiscard]] std::span<web::JsonToken> scratchTokens() noexcept
    {
        return tokens_;
    }

    /** @brief 结算已接纳的写请求。 @param w: 编码暂存。 @param code: 协议结果码。 @retval 可直接发送的应答。 @note 仅 kNet。 */
    [[nodiscard]] std::string_view completeWrite(web::JsonWriter &w, uint8_t code) noexcept;

private:
    static constexpr size_t kResponseBytes = 136U;

    struct Entry {
        std::array<char, kResponseBytes> json{};
        uint32_t id = 0U;
        size_t size = 0U;
    };

    /** 应答 data 段的种类。 */
    enum class Op : uint8_t { kOther, kCaps, kStatus };

    // 请求 token 容量：200 B 下行载荷的典型请求不超过 32 个值；超出按 BAD_REQUEST 处理。
    // 放在成员里而不是 kNet 栈上（栈余量仅约 700 B）。
    static constexpr size_t kTokenCapacity = 32U;

    /** @brief 编码并记录终态。 @param w: 编码暂存。 @param id: 请求 ID。 @param code: 结果码。 @param op: 应答 data 种类。 @param device: 运行快照。 @retval 缓存视图。 @note 仅 kNet。 */
    [[nodiscard]] std::string_view cache(web::JsonWriter &w, uint32_t id, uint8_t code, Op op,
                                         DeviceState device) noexcept;

    std::array<web::JsonToken, kTokenCapacity> tokens_{};
    std::array<Entry, 8U> cache_{};
    size_t next_ = 0U;
    uint32_t writeId_ = 0U;
    bool writing_ = false;
};

} // namespace app::mqtt
