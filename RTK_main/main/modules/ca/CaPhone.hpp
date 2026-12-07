// 蓝牙 CA 命令适配和非实时作业入口。蓝牙协议状态由 kLink 独占。
#pragma once

#include "core/Reply.hpp"
#include "modules/ca/CaStore.hpp"

namespace app::ca {

inline constexpr uint16_t kPhoneCaId = 0x34U;

/** @brief 消费一个封存作业。 @note 仅证书工作任务或单线程主机测试。 */
void servicePhoneWork() noexcept;
/** @brief 处理 Nav 0x34 请求。 @param frame: PHONE 请求。 @param nowMs: 单调毫秒。
 * @param ctx: 路由上下文，未用。 @param[out] reply: 应答或等待钩子。
 * @retval 路由结果。 @note 仅 kLink；配置命令可按需分配事务缓冲或工作任务。 */
[[nodiscard]] core::DispatchResult phone(void *ctx, const proto::FrameView &frame, uint32_t nowMs,
                                         core::Reply &reply) noexcept;

} // namespace app::ca
