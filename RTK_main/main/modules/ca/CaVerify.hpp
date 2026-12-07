// PEM 校验的内部接口。调用方须独占输入缓冲，非实时任务使用。
#pragma once

#include "modules/ca/CaStore.hpp"

namespace app::ca {

struct Certificate {
    Info info{};
    int64_t from{};    ///< 所有证书最晚的生效时间。
    int64_t through{}; ///< 所有证书最早的到期时间。
};

/** @brief 校验摘要、PEM、CA 属性和日期。 @param pem: PEM 后附一个可写字节。
 * @param now: 可靠 Unix 秒。 @param crc: 可选传输 CRC32。 @param expected: 可选 SHA-256。
 * @param[out] cert: 通过校验的证书摘要。 @retval 首个失败步骤的结果或 kOk。
 * @note 非实时任务，SDK X.509 解析器内部使用临时堆。 */
[[nodiscard]] Result verify(std::span<uint8_t> pem, Epoch now, std::optional<uint32_t> crc,
                            const Hash *expected, Certificate &cert) noexcept;
/** @brief 计算当前证书状态。 @param cert: 已验证摘要。 @param now: 可靠 Unix 秒。
 * @retval 当前状态。 @note 纯计算，任意任务可调用。 */
[[nodiscard]] State stateOf(const Certificate &cert, Epoch now) noexcept;

} // namespace app::ca
