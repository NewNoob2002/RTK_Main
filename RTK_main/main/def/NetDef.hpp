// 4G 联网模块跨模块共享类型（ADR-0021 / N1）：net.* 配置只读视图与控制台命令邮箱常量。
// 纯值类型，无 IDF/硬件依赖；不分配堆，线程安全由 DataCenter 槽的锁保证。
// 堆档位：禁止区；本文件不分配堆。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "cellular/LinkFsm.hpp"
#include "cellular/NtripTypes.hpp"
#include "modules/net/HttpProbe.hpp"
#include "modules/net/MqttProto.hpp"

namespace app {

/**
 * net.* 设置的只读视图（kStorage 写、控制台/设置后端读）；密码不进入视图，只暴露是否已设置。
 * enable 表示已提交的开关，enableToken 非零表示等待 PDP 激活。
 */
struct NetConfigView {
    bool enable = false;
    bool passSet = false;
    uint8_t auth = 0U;
    bool available = false; // 板型含 kCellular（否则 net.* 写被拒绝）
    std::array<char, cellular::LinkConfig::kFieldBytes> apn{};
    std::array<char, cellular::LinkConfig::kFieldBytes> user{};
    uint32_t enableToken = 0U;
    uint32_t enableRevision = 0U; // 区分重复开关请求和 APN 等其他更新。
    bool navProbeAllowed = true;  // 启动及 Nav 关闭后允许查询唤醒，主动关闭时禁止。
};

/** NetModule 命令 verb（仅 DEV 控制台；net.* 配置由 StorageModule 持久化，不经 kNet）。 */
enum class NetVerb : uint8_t {
    kPowerOn = 0U,  // DEV：net power on（强制上电，仍受低电量/配网/已分配约束）
    kPowerOff = 1U, // DEV：net power off（优雅关机并保持关闭）
    kReset = 2U,    // DEV：net reset（手动 L3）
    kNtripConnect,
    kNtripDisconnect,
    kNtripTable,
    kMqttConnect,
    kMqttDisconnect,
    kHttpProbe, // DEV：http probe，参数经 DataCenter 的 httpRequest 槽传递
    kHttpAbort, // DEV：http abort
};

/**
 * @brief 取得 NetVerb 的命令编号
 * @param value: 命令动词
 * @retval 与枚举底层值相同的 uint8_t
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t verb(NetVerb value) noexcept
{
    return static_cast<uint8_t>(value);
}

/** net.apn/user/pass 文本最大字符数（不含结尾 0），与 settings::kNetTextMaxBytes 一致。 */
inline constexpr size_t kNetTextMaxChars = cellular::LinkConfig::kFieldBytes - 1U;

/** 控制台 AT 透传邮箱容量（命令/响应文本，含结尾 0）。 */
inline constexpr size_t kNetAtCmdBytes = 96U;
inline constexpr size_t kNetAtRspBytes = 192U;

inline constexpr uint8_t kAutoApnAuth = 0xFFU; // 默认按用户名选择认证。

/** APN 运行快照，含凭据。仅 StorageModule 写、kNet 读。 */
struct ApnConfig {
    std::array<char, cellular::LinkConfig::kFieldBytes> apn{};
    std::array<char, cellular::LinkConfig::kFieldBytes> user{};
    std::array<char, cellular::LinkConfig::kFieldBytes> pass{};
    bool configured = false;
    uint8_t auth = kAutoApnAuth;
};

/** APN 组写暂存，与 NTRIP 组写共用命令凭据。 */
struct ApnPatch {
    ApnConfig value{};
    uint32_t token = 0U;
    uint8_t mask = 0U;
    // 只有 Nav 组写同时携带 APN 和运行期开关。
    bool hasEnable = false;
    bool enable = false;
};

/** kStorage 单写的事务暂存，命令内只带凭据。 */
struct NtripPatch {
    cellular::NtripConfig value{};
    uint32_t token = 0U;
    uint16_t mask = 0U;
};
inline constexpr uint16_t kNtripRev2Patch = 1U << 9U;
inline constexpr uint16_t kNtripTlsPatch = 1U << 8U;
// 仅手机 0x12 v1 在组写令牌持有期间补入，与基础字段同次提交（无独立设置键）。
inline constexpr uint16_t kNtripCaCustomPatch = 1U << 10U;
/** 0x12 v1 扩展位：tls/rev2/ca_custom 可与基础字段同组提交。 */
inline constexpr uint16_t kNtripPhoneExtPatch =
    kNtripTlsPatch | kNtripRev2Patch | kNtripCaCustomPatch;

// 低 8 位对应注册表中的 MQTT 键，第 8 位用于 Nav CA 选择。
inline constexpr uint16_t kMqttClientIdPatch = 1U << 6U;
inline constexpr uint16_t kMqttUserPatch = 1U << 7U;
inline constexpr uint16_t kMqttCaCustomPatch = 1U << 8U;
// 承载组字段：host/port/tls/pass/client_id/user（不含 enable 与 report 的 interval）。
inline constexpr uint16_t kMqttBearerPatch =
    (1U << 1U) | (1U << 2U) | (1U << 3U) | (1U << 4U) | kMqttClientIdPatch | kMqttUserPatch;

/** MQTT 组写暂存，经事务令牌移交到 kLink 的 Storage 命令。 */
struct MqttPatch {
    mqtt::Config value{};
    uint32_t token = 0U;
    uint16_t mask = 0U;
};

/** 控制台或蓝牙 0x32 经 DataCenter 交给 kNet 的 HTTP(S) 探测请求；token 与 NetVerb::kHttpProbe 配对。 */
struct HttpProbeRequest {
    std::array<char, http::kMaxUrlBytes + 1U> url{};
    uint32_t token{};
    bool readBody{};
    bool tls{true};
    bool useCa{true};
};

/** 最近一次掉线的开机时刻及各服务相对该时刻的耗时，未恢复用 UINT32_MAX。 */
struct NetRecovery {
    uint32_t downMs{};
    uint32_t pdpMs{UINT32_MAX};
    uint32_t streamMs{UINT32_MAX};
    uint32_t mqttMs{UINT32_MAX};
    bool valid{};
    bool hadPdp{};
    bool hadStream{};
    bool hadMqtt{};

    /**
     * @brief 按下降沿开启新样本，未掉线的服务耗时为零。
     * @param now: 单调毫秒。
     * @param pdp: 当前配置已就绪。
     * @param stream: NTRIP 已串流。
     * @param online: MQTT 已上线。
     * @retval 样本有更新，需发布。
     * @note 仅 kNet；毫秒差按无符号回绕计算。
     */
    [[nodiscard]] bool observe(uint32_t now, bool pdp, bool stream, bool online) noexcept
    {
        if (pdp == hadPdp && stream == hadStream && online == hadMqtt) {
            return false;
        }
        if ((hadPdp && !pdp) || (hadStream && !stream) || (hadMqtt && !online)) {
            *this = {.downMs = now, .valid = true};
        }
        hadPdp = pdp;
        hadStream = stream;
        hadMqtt = online;
        if (!valid) {
            return true; // 首次上线只保存边沿基准。
        }
        const uint32_t elapsed = now - downMs;
        if (pdp && pdpMs == UINT32_MAX) {
            pdpMs = elapsed;
        }
        if (stream && streamMs == UINT32_MAX) {
            streamMs = elapsed;
        }
        if (online && mqttMs == UINT32_MAX) {
            mqttMs = elapsed;
        }
        return true;
    }
};

/** kNet 单写的只读状态，不携带凭据。 */
struct NtripStatus {
    const char *waitReason = nullptr; // 仅指向静态字符串，空指针表示尚未发布。
    uint32_t remainingMs = 0U;
    uint32_t silentCount = 0U;
    uint32_t configRev = 0U; // kNet 实际应用的配置版本，合并等待期间仍属于旧会话。
    uint32_t bytes = 0U;
    uint32_t blocks = 0U;
    uint32_t lastDataMs = 0U;
    uint32_t lastGgaMs = 0U;
    uint32_t tableMounts = 0U;         // 最近一次成功拉表的总条数
    uint32_t tableSkippedLong = 0U;    // 其中因名称过长（>16 字符）跳过的条数
    uint32_t tableSkippedInvalid = 0U; // 其中因名称含空白或不可见字符跳过的条数
    cellular::NtripState state = cellular::NtripState::kIdle;
    cellular::NtripError error = cellular::NtripError::kNone;
    uint16_t casterCode = 0U; // 最近一次 caster 状态码（0x12 v1 偏移 119），未收到为 0
    bool valid = false;
    bool ggaSent = false;
};

} // namespace app
