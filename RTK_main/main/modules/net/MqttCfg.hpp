// G6-2 MQTT 配置操作的有界交接与变更事件类型。无堆分配。
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "settings/CfgKeys.hpp"
#include "settings/Types.hpp"

namespace app::mqtt {

inline constexpr size_t kMaxCfgItems = 16U;
inline constexpr size_t kMaxCfgValueBytes = 320U;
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
    uint8_t code{};
    uint8_t errKey{};
    uint8_t errKind{}; // 0 无，1 key，2 group
    uint8_t errGroup{};
    uint8_t errOwner{};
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
    /** @brief 窥视待发布 dev.cfg 事件。 @retval 队列非空。 */
    bool (*peekEvent)(void *, CfgEvent &) noexcept {};
    /** @brief QoS 1 发布成功后确认队首事件。 @retval 无。 */
    void (*ackEvent)(void *, uint32_t) noexcept {};
};

/** @brief 取得固件配置端口，绑定当前 AppContext。 @retval 生命周期与固件相同的端口。 @note 启动后任意任务，非 ISR。 */
[[nodiscard]] CfgPort cfgPort() noexcept;

} // namespace app::mqtt
