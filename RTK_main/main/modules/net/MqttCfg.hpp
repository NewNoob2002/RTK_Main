// G6-2 MQTT 配置操作的有界交接与变更事件类型。无堆分配。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "modules/net/MqttConfig.hpp"
#include "settings/CfgKeys.hpp"
#include "settings/Types.hpp"

namespace app::mqtt {

inline constexpr size_t kMaxCfgItems = 16U;
inline constexpr size_t kMaxCfgValueBytes = settings::kMaxCfgValueBytes;
inline constexpr size_t kCfgEventCapacity = 8U;
inline constexpr uint8_t kCfgCodeOk = 0U;
inline constexpr uint8_t kCfgCodeBadRequest = 1U;
inline constexpr uint8_t kCfgCodeUnsupported = 2U;
inline constexpr uint8_t kCfgCodeRange = 3U;
inline constexpr uint8_t kCfgCodeBusy = 5U;
inline constexpr uint8_t kCfgCodeStorage = 6U;
inline constexpr uint8_t kCfgCodeUnauthorized = 7U;
inline constexpr uint8_t kCfgCodeConflict = 9U;
inline constexpr uint8_t kCfgCodeTooLarge = 10U;
inline constexpr uint8_t kCfgCodeApplyFail = 67U;
// cfg.get 缓存键表中的虚拟只读键编号，避开 KeyId 0..55。
inline constexpr uint8_t kCfgPairPhone = 0xFEU;
inline constexpr uint8_t kCfgPairFactory = 0xFDU;

/** 承载组失败原因（ADR-0030 §5）。 */
enum class CfgApplyReason : uint8_t { kNone, kPdp, kTls, kMqtt, kTimeout, kStorage, kAborted };

/** @brief 取得失败原因线格式文本。 @param reason: 原因。 @retval 静态文本，成功时为空串。 @note 纯函数。 */
[[nodiscard]] constexpr const char *cfgReasonName(CfgApplyReason reason) noexcept
{
    switch (reason) {
    case CfgApplyReason::kPdp:
        return "pdp";
    case CfgApplyReason::kTls:
        return "tls";
    case CfgApplyReason::kMqtt:
        return "mqtt";
    case CfgApplyReason::kTimeout:
        return "timeout";
    case CfgApplyReason::kStorage:
        return "storage";
    case CfgApplyReason::kAborted:
        return "aborted";
    case CfgApplyReason::kNone:
    default:
        return "";
    }
}

/** @brief 把线路原因文本折为枚举。 @param text: 原因文本。 @retval 枚举值。 @note 纯函数。 */
[[nodiscard]] inline CfgApplyReason cfgReasonOf(std::string_view text) noexcept
{
    if (text == "pdp") {
        return CfgApplyReason::kPdp;
    }
    if (text == "tls") {
        return CfgApplyReason::kTls;
    }
    if (text == "mqtt") {
        return CfgApplyReason::kMqtt;
    }
    if (text == "timeout") {
        return CfgApplyReason::kTimeout;
    }
    if (text == "storage") {
        return CfgApplyReason::kStorage;
    }
    if (text == "aborted") {
        return CfgApplyReason::kAborted;
    }
    return CfgApplyReason::kNone;
}

struct CfgItem {
    settings::KeyId id{};
    uint16_t offset{};
    uint8_t len{};
};

struct CfgRequest {
    std::array<CfgItem, kMaxCfgItems> items{};
    std::array<char, kMaxCfgValueBytes> values{};
    uint32_t ifRev{};
    uint16_t valueBytes{};
    uint8_t count{};
    bool hasIfRev{};
};

struct CfgOutcome {
    uint32_t cfgRev{};
    uint32_t generation{};
    uint8_t code{};
    uint8_t errKey{};
    uint8_t errKind{}; // 0 无，1 key，2 group
    uint8_t errGroup{};
    uint8_t errOwner{};
    bool staged{};
};

struct CfgWork {
    CfgRequest request{};
    CfgOutcome outcome{};
    std::atomic<bool> done{};
};

struct CfgEvent {
    uint32_t seq{};
    uint32_t cfgRev{};
    settings::CfgGroup group{};
    settings::Caller src{};
    CfgApplyReason reason{};
    bool hasApplied{};
    bool applied{};
};

/** @brief 承载组候选提交/回滚交接作业。 @note kNet 持有到 done；kLink 结算后写回。 */
struct BearerWork {
    uint32_t generation{};
    CfgApplyReason reason{};
    std::atomic<bool> done{};
    bool apply{};
    bool ok{};

    /** @brief 清空上一次结算结果。 @note 仅 kNet，提交新作业前调用。 */
    void reset() noexcept
    {
        generation = 0U;
        reason = CfgApplyReason::kNone;
        done.store(false, std::memory_order_relaxed);
        apply = false;
        ok = false;
    }
};

struct CfgPort {
    void *ctx{};
    /** @brief 将已通过协议校验的整单配置交给 kLink 提交。 @retval 已占用唯一交接槽。 */
    bool (*post)(void *, CfgWork &) noexcept {};
    /** @brief 读取当前已提交值。 @retval 该键可读。 */
    bool (*get)(void *, settings::KeyId, settings::Value &) noexcept {};
    /** @brief 查询当前取值域。 @retval 已找到键定义。 */
    bool (*domain)(void *, settings::KeyId, settings::Domain &) noexcept {};
    /** @brief 读取配对策略虚拟只读键。 @retval 读取成功。 */
    bool (*pairPolicy)(void *, bool &, bool &) noexcept {};
    /** @brief 读取当前 cfg_rev。 @retval 跨重启配置序号。 */
    uint32_t (*cfgRev)(void *) noexcept {};
    /** @brief 读取已暂存的承载组候选。 @param[out] generation: 候选代次。 @param[out] out: MQTT 候选配置。 @param[out] netChanged: net.* 是否变化。 @param[out] mqttChanged: mqtt.* 是否变化。 @retval 存在匹配候选。 */
    bool (*bearerConfig)(void *, uint32_t &, Config &, bool &, bool &) noexcept {};
    /** @brief 交承载组正式提交或回滚到 kLink。 @param work: 保持到 done 的作业。 @retval 已占用交接槽。 */
    bool (*settleBearer)(void *, BearerWork &) noexcept {};
    /** @brief 窥视待发布 dev.cfg 事件。 @retval 队列非空。 */
    bool (*peekEvent)(void *, CfgEvent &) noexcept {};
    /** @brief QoS 1 发布成功后确认队首事件。 @retval 无。 */
    void (*ackEvent)(void *, uint32_t) noexcept {};
};

/** @brief 取得固件配置端口，绑定当前 AppContext。 @retval 生命周期与固件相同的端口。 @note 启动后任意任务，非 ISR。 */
[[nodiscard]] CfgPort cfgPort() noexcept;

} // namespace app::mqtt
