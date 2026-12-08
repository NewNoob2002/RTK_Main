// CA3 请求与证书工作任务交接。kNet 持有交换区直到任务完成。
#pragma once

#include <atomic>

#include "modules/ca/CaStore.hpp"

namespace app::mqtt {

inline constexpr size_t kCaPageBytes = 768U;
inline constexpr uint32_t kCaTimeoutMs = 60000U;

enum class CaCommand : uint8_t { kGet, kSet, kReset, kApply, kDiscard };

struct CaRequest {
    ca::Hash hash{};
    std::span<const uint8_t> data{};
    uint32_t received{};
    uint16_t size{};
    uint8_t page{};
    CaCommand command{};
    ca::Target target{};
};

struct CaWork {
    CaRequest request{};
    ca::Info *query{}; // 仅同步 kGet 写入调用方的应答缓存。
    ca::Result result{};
    std::atomic<bool> done{};
};

struct CaPort {
    /** @brief 处理请求，kGet 同步写入 query。 @retval true 工作任务在途，完成后发布 done；false 已同步完成。 */
    bool (*request)(CaWork &) noexcept {};
    /** @brief 检查分片空闲超时或撤销未封存上传。 @retval 无。 */
    void (*expire)(uint32_t now, bool disconnected) noexcept {};
    /** @brief 读取候选摘要。 @retval 空表示没有已暂存候选。 */
    std::optional<ca::MqttCa> (*candidate)() noexcept {};
    /** @brief 借用候选 PEM。 @retval 结算前有效的只读视图。 */
    std::span<const uint8_t> (*pem)() noexcept {};
};

/** @brief 绑定本机证书存储。 @return kNet 使用的端口。 */
[[nodiscard]] CaPort caPort() noexcept;

} // namespace app::mqtt
