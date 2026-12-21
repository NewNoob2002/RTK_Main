// 链路模块跨模块共享类型与命令动词定义（拆自原 AppData.hpp 与 app_ids.hpp）。
// 只含类型与枚举定义，无运行期状态；由链路模块与其命令共用，线程/ISR 安全。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "AppConfig.hpp"
#include "core/LinkService.hpp"
#include "DevProtoAlarmV2.h"

namespace app {

/** 链路模块命令动词（由 fw::Command 的 arg 携带）。 */
/** kWhitelistAdd/kWhitelistDel 的 args 为 6 字节 MAC（core::kAddrLen）。 */
enum class LinkVerb : uint8_t {
    kAlarmSet,
    kAlarmClear,
    kPair,
    kWhitelistClear,
    kWhitelistAdd,
    kWhitelistDel,
    kPairClose,
    kSpeakerTest
};

/**
 * @brief 读取命令动词的数值编号
 * @param value: 待转换或写入的值
 * @retval 与枚举底层值相同的 uint8_t 动词
 * @note 纯函数，线程/ISR 安全。
 */
[[nodiscard]] constexpr uint8_t verb(LinkVerb value) noexcept
{
    return static_cast<uint8_t>(value);
}

/** 单个会话的快照，供 status 展示；纯数据。 */
struct SessionSnapshot {
    bool used = false;
    core::SessionHandle handle = 0;
    core::Role role = core::Role::kNone;
    core::BtAddr addr{};
};
/** 链路策略、配对状态与白名单的快照；经 DataCenter 共享。 */
struct LinkStatus {
    core::Policy policy = policyFromConfig();
    bool pairing = false;
    size_t whitelistCount = 0;
    std::array<core::BtAddr, kMaxAlarms> whitelist{};
    uint32_t snapshotMs = 0;
};
/** 当前会话表的快照。 */
struct Sessions {
    size_t count = 0;
    std::array<SessionSnapshot, kMaxSessions> entries{};
};
/** 报警状态快照（测试覆盖优先）。 */
struct AlarmState {
    uint8_t state = 0;
    uint8_t level = 0;
    bool override = false;
};
/** 最近一次收到的心跳；present=false 表示尚无。 */
struct Heartbeat {
    bool present = false;
    proto::alarm::Heartbeat value{};
};

/** 外置报警器链路状态（手机 0x45 @1、网页 spk.link 同值）。 */
enum class SpeakerLink : uint8_t { kNone = 0U, kOffline = 1U, kOnlineV1 = 2U, kOnlineV2 = 3U };
/** 生效参数来源（手机 0x45 @9、网页 spk.params_src 同值）。 */
enum class SpeakerParamsSrc : uint8_t {
    kUnknown = 0U,   // P2 未显式设置，也尚未回读到喇叭参数
    kSpeaker = 1U,   // 沿用喇叭：0xB3 QUERY 回读值
    kP2Pending = 2U, // P2 显式设置，尚未下发或未收到 ACK
    kP2Acked = 3U,   // P2 显式设置，喇叭已 ACK
};
inline constexpr uint8_t kSpeakerUnknown = 0xFFU;

/**
 * @brief 外置报警器只读状态快照：kLink 单写（变化时写），手机 0x45、网页、控制台只读。
 * @note 离线时电量/本地状态/供电标志为 0xFF，身份与参数保留最近一次连接的值。
 */
struct SpeakerSnapshot {
    SpeakerLink link = SpeakerLink::kNone;
    core::BtAddr mac{};                   // 当前或最近一次连接的喇叭，从未连接为全 0
    uint8_t proto = 0U;                   // HELLO proto_ver，0 未知
    uint16_t caps = 0U;                   // HELLO caps
    uint8_t tones = 0U;                   // HELLO tone_count，0 未知
    std::array<char, SPK_FW_LEN> fw{};    // HELLO fw_version，不足补 0，不保证 NUL 结尾
    std::array<char, 16U> serial{};       // HELLO serial，不足补 0，不保证 NUL 结尾
    std::array<char, 16U> pn{};           // HELLO 扩展 PN，不足补 0，不保证 NUL 结尾
    std::array<char, 16U> hw{};           // HELLO 扩展硬件版本，不足补 0，不保证 NUL 结尾
    bool identValid = false;              // 是否收到合法 70 B HELLO 扩展（ext_ver >= 1）
    uint8_t battery = kSpeakerUnknown;    // 心跳 [2]
    uint8_t localState = kSpeakerUnknown; // 心跳 [3]
    uint8_t powerFlags = kSpeakerUnknown; // 心跳 [4]（v2）
    bool heartbeatValid = false;          // 本次在线会话收到过心跳
    uint32_t heartbeatMs = 0U;            // 最近一次心跳的单调毫秒
    spk_params_t params = SPK_DEFAULTS;   // 生效参数（来源见 paramsSrc）
    SpeakerParamsSrc paramsSrc = SpeakerParamsSrc::kUnknown;
    uint8_t level = 0U;              // 最近下发的 0x40 level，离线为 0
    uint8_t sound = kSpeakerUnknown; // 最近下发的 0x40 sound，0xFF 无
    bool provisioned = false;        // HELLO 扩展 flags bit0：产品信息是否已产测写入
};
/** 链路服务统计 + 驱动异步字节发送统计；纯数据快照。 */
struct LinkStats : core::LinkStats {
    uint32_t parserCrcErrors = 0;
    uint32_t parserLengthErrors = 0;
    uint32_t txAccepted = 0;  // 字节，接纳到驱动环
    uint32_t txCompleted = 0; // 字节，真实 WRITE_EVT 成功
    uint32_t txCancelled = 0; // 字节，关闭/取消
    uint32_t txErrors = 0;
    uint32_t txCong = 0;
    uint32_t txHighWater = 0; // 字节
    uint32_t txPaused = 0;
    uint32_t txAnonWriteFail = 0;
    uint32_t txStrayWrite = 0;
    uint32_t txInflight = 0;
    uint32_t evtDropped = 0;
    uint32_t rxWakeCalls = 0;
    std::array<uint32_t, kMaxSessions> rxUsed{};
    std::array<uint32_t, kMaxSessions> rxHighWater{};
    std::array<uint32_t, kMaxSessions> rxDroppedBytes{};
    std::array<uint32_t, kMaxSessions> rxEvents{};
    std::array<uint32_t, kMaxSessions> rxDropEvents{};
};

} // namespace app
