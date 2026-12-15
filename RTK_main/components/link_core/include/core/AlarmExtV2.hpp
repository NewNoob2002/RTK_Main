// 单台 RTK 的最小协议扩展钩子，只由 kLink 操作。业务字段归 BtLinkModule 独占。
// 冻结的 v1 组装无需链接 v2 编解码，产品启动时才绑定扩展编码器。
#pragma once
#include "core/Reply.hpp"
namespace core {
struct AlarmExtV2 {
    SessionHandle current{};
    std::optional<SessionHandle> peer{};
    bool force{};
    bool remote{};
    bool silentFence{}; // 本地围栏处于仅光/禁声态时，外置喇叭等级保持 0
    using Encoder = bool (*)(const proto::alarm::Status &, uint8_t, Reply &) noexcept;
    Encoder encode{};
    /** @brief 当前会话是否已握手。 @retval true 可用 v2。 */
    [[nodiscard]] bool active() const noexcept
    {
        return peer == current && encode != nullptr;
    }
    /** @brief 清理会话，防止句柄复用。 @param handle: 已失效句柄。 */
    void close(SessionHandle handle) noexcept
    {
        if (peer == handle) {
            peer.reset();
            force = false;
        }
    }
};
inline constinit AlarmExtV2 s_speaker{};
} // namespace core
