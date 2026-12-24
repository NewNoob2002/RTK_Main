// 网页配置协议纯逻辑层（ws-protocol.md v1）：set 命令翻译、JSON 帧构造与状态差分。
// 纯 C++20 无 IDF/Wi-Fi/httpd 依赖，支持主机与 ASan/UBSan 测试；不阻塞、不分配堆，非 ISR。
// 堆档位：禁止区；全部输出经 web::JsonWriter 定长缓冲完成。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "AppConfig.hpp"
#include "app/BootFaults.hpp"
#include "board/HardwareReport.hpp"
#include "cellular/RtcmArbiter.hpp"
#include "core/Types.hpp"
#include "settings/Service.hpp"
#include "data/GnssFix.hpp"
#include "data/GnssOutput.hpp"
#include "def/GnssDef.hpp"
#include "def/GnssSubDef.hpp"
#include "def/NetDef.hpp"
#include "fw/Command.hpp"
#include "gnss/Controller.hpp"
#include "gnss/Types.hpp"
#include "modules/net/MqttProto.hpp"
#include "web_proto/Error.hpp"

namespace app::web_cfg {

/** `hello` 帧快照数据。 */
struct HelloSnapshot {
    std::string_view board{};
    std::string_view fw{};
    std::string_view btName{};
    std::string_view console{};
    bool factoryUnlocked = false;
    std::string_view setup{}; // 首次配置的触发原因；空表示正常启动，帧内省略。
};

/** `status.dev` 分组快照。 */
struct DevWebStatus {
    int32_t uptimeS = 0;
    int32_t heapFree = 0;
    int32_t heapMin = 0;
    int32_t heapLargest = 0;
    int32_t heapIntFree = 0;
    int32_t heapIntMin = 0;
    std::string_view reset{};

    friend constexpr bool operator==(const DevWebStatus &, const DevWebStatus &) = default;
};

/** `status.gnss` 分组快照（可省略字段带 has* 标记）。 */
struct GnssWebStatus {
    static constexpr size_t kModelBufBytes = 20U;

    std::string_view state{};
    std::array<char, kModelBufBytes> model{};
    std::array<char, ::gnss::kVersionLen> fw{};
    std::string_view fix{};
    int32_t sats = 0;
    int32_t haccMm = 0;
    int32_t hz = 0;
    bool hasModel = false;
    bool hasFw = false;
    bool hasSats = false;
    bool hasHacc = false;
    bool hasHz = false;

    friend constexpr bool operator==(const GnssWebStatus &, const GnssWebStatus &) = default;
};

/** `status.bt` 分组快照。 */
struct BtWebStatus {
    size_t whitelistCount = 0U;
    std::array<core::BtAddr, kMaxAlarms> whitelist{};

    friend constexpr bool operator==(const BtWebStatus &, const BtWebStatus &) = default;
};

/** kNet 实时快照中可公开的显示字段。 */
struct CellularWebStatus {
    std::array<char, cellular::kIpBytes> ip{};
    cellular::Phase phase = cellular::Phase::kOff;
    cellular::SimStatus sim = cellular::SimStatus::kUnknown;
    cellular::NtripState ntrip = cellular::NtripState::kIdle;
    uint8_t csq = cellular::kCsqUnknown;
    bool enablePending = false;

    friend constexpr bool operator==(const CellularWebStatus &,
                                     const CellularWebStatus &) = default;
};

/** `status.corr` 分组；未知龄期时无活动来源。 */
struct CorrectionWebStatus {
    cellular::RtcmSourceMode mode = cellular::RtcmSourceMode::kAuto;
    std::optional<cellular::RtcmSource> active{};
    uint32_t ageMs = 0U;
    uint32_t ntripBytes = 0U;
    uint32_t phoneBytes = 0U;
    uint32_t drops = 0U;

    friend constexpr bool operator==(const CorrectionWebStatus &,
                                     const CorrectionWebStatus &) = default;
};

/** `status.mqtt` 纯计数器变化的最小推送间隔（ms）。 */
inline constexpr uint32_t kMqttCounterThrottleMs = 5000U;

/** `status.mqtt` 状态枚举（对齐 ws-protocol.md）。 */
enum class MqttWebState : uint8_t {
    kOff,
    kIdle,
    kConnecting,
    kOnline,
    kBackoff,
    kClosing,
};

/** `status.mqtt` 分组快照。 */
struct MqttWebStatus {
    MqttWebState state = MqttWebState::kOff;
    int32_t err = 0;
    uint32_t pubOk = 0U;
    uint32_t pubFail = 0U;
    uint32_t rx = 0U;
    uint8_t warn = 0U;

    friend constexpr bool operator==(const MqttWebStatus &, const MqttWebStatus &) = default;
};

/** `status.fence` 分组快照。 */
struct FenceWebStatus {
    uint32_t setVer = 0U;
    uint32_t profileRev = 0U;
    uint8_t alarm = 2U;
    int8_t slot = -1;

    friend constexpr bool operator==(const FenceWebStatus &, const FenceWebStatus &) = default;
};

/** `status.hw` 分组快照（PN 空时省略，不可打印字符替换为 `?`）。 */
struct HwWebStatus {
    static constexpr size_t kPnMaxLen = board::pn::kFieldBytes;

    std::array<char, kPnMaxLen> pn{};
    uint8_t pnLen = 0U;
    uint8_t flags = 0U;
    board::ComponentState cellular = board::ComponentState::kNotInstalled;
    board::ComponentState oled = board::ComponentState::kNotInstalled;
    board::ComponentState radio = board::ComponentState::kNotInstalled;
    board::ComponentState tilt = board::ComponentState::kNotInstalled;
    uint32_t faults = 0U; // BootFault 掩码：启动失败而被跳过的组件

    friend constexpr bool operator==(const HwWebStatus &, const HwWebStatus &) = default;
};

/** 完整 `status` 帧快照，各组可独立差分。 */
struct StatusSnapshot {
    DevWebStatus dev{};
    GnssWebStatus gnss{};
    BtWebStatus bt{};
    CellularWebStatus net{};
    bool cellularSupported = false;
    std::optional<CorrectionWebStatus> corr{};
    std::optional<MqttWebStatus> mqtt{};
    FenceWebStatus fence{};
    std::optional<HwWebStatus> hw{};
};

/**
 * @brief 由原始 PN 字段与硬件比对结果构造网页 `status.hw` 快照
 * @param rawPn: 16 B 定长 PN 字段，遇首个 0 截断
 * @param report: `evaluate()` / `readHardwareReport()` 得到的比对结论
 * @param faults: 启动失败组件的 BootFault 掩码
 * @retval 清洗后的 `hw` 状态快照（不可打印 ASCII 替换为 `?`）
 * @note 纯函数，不阻塞、不分配堆，线程/ISR 安全。
 */
[[nodiscard]] HwWebStatus makeHwStatus(std::span<const uint8_t, board::pn::kFieldBytes> rawPn,
                                       const board::HardwareReport &report,
                                       uint32_t faults = 0U) noexcept;

/**
 * @brief 将 MQTT 内部状态与配置启用位映射为网页协议状态枚举
 * @param state: MqttClient 当前状态
 * @param enabled: mqtt.enable 配置开关
 * @retval 对应网页状态枚举
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] MqttWebState mqttWebState(mqtt::State state, bool enabled) noexcept;

/**
 * @brief 将网页 MQTT 状态枚举映射为 ws-protocol.md 规定的状态名
 * @param state: 网页 MQTT 状态枚举
 * @retval off/idle/connecting/online/backoff/closing 之一
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *mqttStateName(MqttWebState state) noexcept;

/**
 * @brief 判断本轮 status 帧是否应输出 mqtt 分组（关键字段变化即发，纯计数按 5 s 节流）
 * @param cur: 当前 MQTT 状态快照
 * @param prev: 上次已发给该客户端的 MQTT 状态快照指针，nullptr 表示首次全量
 * @param elapsedMs: 距上次向该客户端发送 mqtt 分组的毫秒数
 * @retval true 本轮应编码 mqtt 分组
 * @retval false 本轮省略 mqtt 分组
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] bool shouldSendMqttGroup(const std::optional<MqttWebStatus> &cur,
                                       const std::optional<MqttWebStatus> *prev,
                                       uint32_t elapsedMs) noexcept;

/**
 * @brief 将 GNSS 控制器状态映射为 ws-protocol.md §2 规定的状态名
 * @param state: 控制器内部状态枚举
 * @retval off/probing/configuring/running/failed/maintenance 之一
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *gnssStateName(::gnss::State state) noexcept;

/**
 * @brief 将 GNSS 定位解映射为 ws-protocol.md §2 规定的定位类型名
 * @param fix: 当前 GNSS 定位解快照
 * @retval none/single/dgps/float/fixed 之一
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] const char *gnssFixName(const ::gnss::Fix &fix) noexcept;

/**
 * @brief 编码 `hello` 文本帧
 * @param snap: 设备静态信息与当前会话解锁状态
 * @param service: 设置服务
 * @param caps: 同一版本的 GNSS 能力快照
 * @param gnssEnabled: GNSS 是否可用
 * @param[out] out: 输出缓冲（建议 >= web::kMaxJsonBytes）
 * @param cellularSupported: 板型是否具备蜂窝承载
 * @param[out] capsDeferred: 完整能力需要后续独立帧时置 true
 * @retval >0 编码后的 JSON 字节数
 * @retval 0 缓冲不足或编码失败
 * @note 不阻塞、不分配堆，单任务调用，非 ISR。
 */
[[nodiscard]] size_t buildHelloFrame(const HelloSnapshot &snap, const settings::Service &service,
                                     const settings::GnssCaps &caps, bool gnssEnabled,
                                     std::span<char> out, bool cellularSupported = false,
                                     bool *capsDeferred = nullptr) noexcept;

/**
 * @brief 编码 `config` 文本帧（扁平配置键 + 嵌套 `gga_gate` 对象）
 * @param service: 设置服务
 * @param[out] out: 输出缓冲
 * @retval >0 编码后的 JSON 字节数
 * @retval 0 缓冲不足或编码失败
 * @note 不阻塞、不分配堆，单任务调用，非 ISR。
 */
[[nodiscard]] size_t buildConfigFrame(const settings::Service &service,
                                      std::span<char> out) noexcept;

/** @brief 编码目录查询响应（周期均为毫秒）。 @param id: 请求编号。 @param st: 接收机快照。 @param config: 用户覆盖。 @param[out] out: 帧缓冲。 @retval 字节数，失败为 0。 */
[[nodiscard]] size_t buildGnssCatalogFrame(uint16_t id, const GnssStatus &st,
                                           const data::GnssOutConfig &config,
                                           std::span<char> out) noexcept;

/** @brief 编码更新后的能力帧。 @param service: 设置服务。 @param caps: 已发布快照。 @param gnssEnabled: GNSS 是否可用。 @param[out] out: 帧缓冲。 @param cellularSupported: 板型是否具备蜂窝承载。 @retval 字节数，失败为 0。 */
[[nodiscard]] size_t buildCapsFrame(const settings::Service &service,
                                    const settings::GnssCaps &caps, bool gnssEnabled,
                                    std::span<char> out, bool cellularSupported = false) noexcept;

/** @brief 构造独立的 4G 能力帧。 @param service: 设置服务。 @param[out] out: 输出。 @retval 帧长，失败时为零。 */
[[nodiscard]] size_t buildCellularCapsFrame(const settings::Service &service,
                                            std::span<char> out) noexcept;

/** @brief 映射设置服务错误码。 @param error: 服务状态。 @retval 网页协议错误码。 */
[[nodiscard]] web::ErrorCode fromSettingsError(settings::Error error) noexcept;

/**
 * @brief 编码 `status` 文本帧；prev 非空时仅输出发生变化的分组
 * @param cur: 当前状态快照
 * @param prev: 上次已发送给该客户端的快照；nullptr 表示首次全量发送
 * @param[out] out: 输出缓冲
 * @param mqttElapsedMs: 距上次向该客户端发送 mqtt 分组的毫秒数（用于计数器节流）
 * @param[out] mqttSent: 非空时写回本帧是否实际包含 mqtt 分组
 * @param[out] hwSent: 非空时写回本帧是否实际包含 hw 分组（帧超限时顺延至下一拍）
 * @retval >0 编码后的 JSON 字节数
 * @retval 0 各组均无变化，或输出缓冲不足
 * @note 不阻塞、不分配堆，单任务调用，非 ISR。
 */
[[nodiscard]] size_t buildStatusFrame(const StatusSnapshot &cur, const StatusSnapshot *prev,
                                      std::span<char> out,
                                      uint32_t mqttElapsedMs = kMqttCounterThrottleMs,
                                      bool *mqttSent = nullptr, bool *hwSent = nullptr) noexcept;

/**
 * @brief 编码 `sats` 遥测帧
 * @param table: 卫星表快照
 * @param nowMs: 当前单调时间（ms）
 * @param[out] out: 输出缓冲，失败时保留原内容
 * @retval 帧字节数，失败时为 0
 * @note 不阻塞、不分配堆，非 ISR。
 */
[[nodiscard]] size_t buildSatsFrame(const ::gnss::SatTable &table, uint32_t nowMs,
                                    std::span<char> out) noexcept;

/**
 * @brief 编码 `pos` 遥测帧
 * @param position: 定位与水平精度快照
 * @param nowMs: 当前单调时间（ms）
 * @param[out] out: 输出缓冲，失败时保留原内容
 * @retval 帧字节数，失败时为 0
 * @note 不阻塞、不分配堆，非 ISR。
 */
[[nodiscard]] size_t buildPosFrame(const data::GnssFix &position, uint32_t nowMs,
                                   std::span<char> out) noexcept;

/**
 * @brief 编码 `ack` 文本帧
 * @param id: 回显的请求 ID
 * @param error: kNone 输出 ok=true；其他输出 ok=false 与 err 字符串
 * @param[out] out: 输出缓冲
 * @retval >0 编码后的 JSON 字节数
 * @retval 0 缓冲不足或编码失败
 * @note 不阻塞、不分配堆，单任务调用，非 ISR。
 */
[[nodiscard]] size_t buildAckFrame(uint16_t id, web::ErrorCode error, std::span<char> out) noexcept;

/** @brief 编码源表成功应答。 @param id: 请求 ID。 @param mounts: kNet 源表快照。 @param[out] out: 帧缓冲。 @retval 帧长度，失败时为零。 @note 仅 kLink。 */
[[nodiscard]] size_t buildMountsAckFrame(uint16_t id, const cellular::NtripMounts &mounts,
                                         std::span<char> out) noexcept;

/**
 * @brief 编码 `bye` 文本帧
 * @param reason: 退出原因（"exit" / "idle" / "freset"）
 * @param[out] out: 输出缓冲
 * @retval >0 编码后的 JSON 字节数
 * @retval 0 缓冲不足或编码失败
 * @note 不阻塞、不分配堆，单任务调用，非 ISR。
 */
[[nodiscard]] size_t buildByeFrame(std::string_view reason, std::span<char> out) noexcept;

} // namespace app::web_cfg
