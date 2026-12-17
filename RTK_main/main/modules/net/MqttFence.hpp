// MQTT 围栏请求、结果和 kNet/kLink 交接接口。无堆分配。
#pragma once

#include <atomic>
#include <optional>

#include "modules/fence/FenceStore.hpp"
#include "modules/net/MqttCfg.hpp"

namespace app::mqtt {

inline constexpr size_t kRxBytes = 1500U;
// GGA 在异常控制字符全部转义时仍有足够输出空间。
inline constexpr size_t kTxBytes = 1024U;
struct DeviceState {
    std::string_view fix = "none";
    uint8_t alarm = 0U;
    uint32_t setVer{};
    uint32_t profileRev{};
    std::optional<bool> netRtk{};
    // v1.1 结构化遥测与状态扩展（无效或未知时省略）。
    bool posValid{};
    int32_t latE7{};
    int32_t lonE7{};
    int32_t altMm{};
    uint8_t sats{};
    std::optional<uint8_t> soc{};
    std::optional<bool> charging{};
    std::optional<uint8_t> csq{};
    std::optional<uint32_t> uptimeS{};
    std::optional<bool> remoteAlarm{};
};

/**
 * @brief 判定 1e-7 度定点经纬度是否落在 v1.1 协议范围内
 * @param latE7: 纬度，合法范围 [-900000000, 900000000]
 * @param lonE7: 经度，合法范围 [-1800000000, 1800000000]
 * @retval true 两者均在范围内
 * @note 纯函数；越界位置不得写入遥测。
 */
[[nodiscard]] constexpr bool positionInRange(int32_t latE7, int32_t lonE7) noexcept
{
    constexpr int32_t kMaxLatE7 = 900000000;
    constexpr int32_t kMaxLonE7 = 1800000000;
    return latE7 >= -kMaxLatE7 && latE7 <= kMaxLatE7 && lonE7 >= -kMaxLonE7 && lonE7 <= kMaxLonE7;
}

inline constexpr uint32_t kMaxPage = 1367U;
inline constexpr size_t kPageBytes = 3U * ((kTxBytes - 152U) / 4U);
inline constexpr uint64_t kMaxEpoch = (uint64_t{1U} << 53U) - 1U;

enum class Op : uint8_t {
    kCaps,
    kStatus,
    kList,
    kGet,
    kPut,
    kPatch,
    kDel,
    kBegin,
    kCommit,
    kAbort,
    kProfileGet,
    kProfileSet,
    kProfileList,
    kAlarmRemote,
    kCaGet,
    kCaSet,
    kCaReset,
    kCfgKeys,
    kCfgGet,
    kCfgSet,
    kUnknown
};
enum class EventKind : uint8_t { kNone, kChanged, kAlarm, kBoot, kNet, kCfg };

struct Event {
    fence::Stamp stamp{};
    fence::Point position{};
    uint32_t ver{};
    uint32_t setVer{};
    uint32_t seq{};
    uint8_t slot{fence::kNoSlot};
    uint8_t type{};
    fence::Src source{};
    EventKind kind{};
    bool enter{};
    bool alarm{};
    uint32_t cfgRev{};
    settings::CfgGroup cfgGroup{};
    settings::Caller cfgSrc{};
    CfgApplyReason cfgReason{};
    bool cfgHasApplied{};
    bool cfgApplied{};
};

/** 紧凑报警档案项（4 B），复用 Reply 联合体以零增量缓存全表应答。 */
struct CompactProfile {
    uint16_t blinkMs{};
    uint8_t mode{};
    uint8_t soundMotor{}; // bit0..6: sound, bit7: motor
};
static_assert(sizeof(CompactProfile) == 4U);

// dev.status 中 soc/csq 未知时的线路取值。
inline constexpr uint8_t kStatusUnknown = 0xFFU;

/** dev.status 的可选运维字段，复用 Reply 联合体。 */
struct StatusExtra {
    uint32_t uptimeS{};
    uint8_t soc{kStatusUnknown};
    uint8_t csq{kStatusUnknown};
    uint8_t flags{}; // bit0:uptime bit1:hasChg bit2:chg bit3:hasRtk bit4:rtk bit5:hasRem bit6:rem
};

struct SlotSummary {
    std::array<uint32_t, fence::kSlots> versions{};
    std::array<uint32_t, fence::kSlots> crcs{};
};

struct Reply {
    union {
        SlotSummary slots{};
        std::array<CompactProfile, fence::kTypes> profiles;
        StatusExtra status;
        std::array<uint8_t, kMaxCfgItems> cfgKeys;
    };
    uint32_t setVer{};
    uint32_t ver{};
    uint32_t cfgRev{};
    uint16_t mask{};
    uint16_t page{};
    uint16_t pages{};
    uint16_t size{};
    fence::AlarmProfileEntry profile{};
    Op op{Op::kUnknown};
    uint8_t code{};
    uint8_t slot{};
    uint8_t fix{};
    uint8_t alarm{};
    uint8_t errKey{};
    uint8_t errKind{};
    uint8_t errGroup{};
    uint8_t errOwner{};
    bool hasIfVer{};
    bool staged{};
};

struct Exchange {
    fence::FenceOp edit{};
    Reply reply{};
    std::span<char> pageData{};
    std::array<char, fence::kNameBytes> name{};
    uint64_t epoch{};
    uint32_t receivedMs{};
    uint32_t txn{};
    uint32_t id{};
    std::atomic<bool> done{};
    bool timePresent{};
    bool replay{};
};

struct FencePort {
    void *ctx{};
    /** @brief 将共享交换区交给存储任务。 @retval 已入队。 @note kNet；直到 done 前保持数据有效。 */
    bool (*post)(void *, Exchange &) noexcept {};
    /** @brief 启用当前会话的事件队列。 @retval 无。 @note kNet；订阅完成时调用。 */
    void (*connected)(void *) noexcept {};
    /** @brief 关闭当前事务会话。 @retval 无。 @note kNet；不等待 NVS。 */
    void (*disconnect)(void *) noexcept {};
    /** @brief 确认已发布的变更通知。 @note kNet；只清除相同版本。 @retval 无。 */
    void (*ackChanged)(void *, uint32_t) noexcept {};
    /** @brief 确认已发布的进出栏报警事件。 @note kNet；仅在 QoS 1 PUBACK 后弹出队首。 @retval 无。 */
    void (*ackAlarm)(void *, uint32_t) noexcept {};
    /** @brief 复制当前版本、时钟与下一条事件。 @note kNet；仅窥视队首，不提前出队。 @retval 无。 */
    void (*snapshot)(void *, DeviceState &, fence::Stamp &, Event *) noexcept {};
};

/** @brief 在存储所有者任务中执行已解析操作。 @param req: 交换区。 @param store: 围栏存储。 @param scratch: 存储工作区。 @param now: 单调毫秒。 @param stamp: 日志时钟。 @retval 写入结果及变更位图。 @note 仅 kLink。 */
[[nodiscard]] fence::FenceResult execute(Exchange &req, fence::FenceStore &store,
                                         std::span<uint8_t> scratch, uint32_t now,
                                         fence::Stamp stamp) noexcept;

} // namespace app::mqtt
