// CA 存储和上传事务。短临界区保护摘要及会话，证书解析和 NVS 操作在非实时任务执行。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace app::ca {

inline constexpr size_t kMaxPem = 4096;
inline constexpr size_t kHeaderSize = 40;
inline constexpr size_t kBlobSize = kHeaderSize + kMaxPem;
inline constexpr std::string_view kMqttNewKey = "mqtt_new";
inline constexpr size_t kMaxCnBytes = 64;

using Hash = std::array<uint8_t, 32>;
using HexHash = std::array<char, Hash{}.size() * 2U + 1U>;
using Epoch = std::optional<int64_t>;
enum class Target : uint8_t { kInvalid, kMqtt, kNtrip, kHttp };
enum class State : uint8_t { kNone, kValid, kExpired, kTimeUnknown };
enum class Result : uint8_t {
    kOk,
    kBusy,
    kSize,
    kTransaction,
    kDigest,
    kNotPem,
    kNotCa,
    kExpired,
    kStorage,
    kTarget,
    kNotFound,
};
enum class Owner : uint8_t {
    kNone,
    kHttp,
    kPhone,
    kDelete,
    kLoad,
    kMqtt,
    kRemote,
    kHttpProbe,
    kNtrip
};

struct Info {
    Hash hash{};
    std::array<char, kMaxCnBytes + 1U> cn{};
    uint32_t notAfter{};
    uint16_t size{};
    State state{};
};

struct Date {
    uint16_t year{};
    uint8_t month{};
    uint8_t day{};
};

struct SlotCa {
    Hash hash{};
    uint32_t revision{};
    uint16_t size{};
    State state{};
};
using MqttCa = SlotCa;

/** @brief 解析目标键。 @param name: 目标键。 @retval 对应目标或 kInvalid。 */
[[nodiscard]] Target targetOf(std::string_view name) noexcept;
/** @brief 取得目标键。 @param target: CA 目标。 @retval 键名，非法时为空串。 */
[[nodiscard]] const char *nameOf(Target target) noexcept;
/** @brief 取得结果文本。 @param result: CA 操作结果。 @retval 静态文本。 */
[[nodiscard]] const char *nameOf(Result result) noexcept;
/** @brief 取得状态文本。 @param state: CA 状态。 @retval 静态文本。 */
[[nodiscard]] const char *nameOf(State state) noexcept;
/** @brief 编码摘要。 @param hash: 原始摘要。 @retval 以 NUL 结尾的小写十六进制。 */
[[nodiscard]] HexHash hexOf(const Hash &hash) noexcept;
/** @brief 分解 UTC 时间。 @param seconds: Unix 秒。 @retval UTC 日期。 */
[[nodiscard]] Date dateOf(uint32_t seconds) noexcept;

/** @brief 更新证书校验时钟。 @param now: SystemModule 仲裁的可靠 Unix 秒，未知时为空。
 * @note 仅 kLink。有时间时刷新各槽的过期粘滞标记；失去时源时，已判过期的证书保持 kExpired，不回落 kTimeUnknown。 */
void setTime(Epoch now) noexcept;
/** @brief 读取证书校验时钟。 @retval 可靠 Unix 秒。 @note 任意任务，非 ISR。 */
[[nodiscard]] Epoch time() noexcept;

/** @brief 重读所有持久化摘要。 @note 仅启动或独立测试，可能阻塞。 */
void load() noexcept;
/** @brief 查询摘要。 @param target: CA 目标。 @param now: 可靠 Unix 秒，未知时为空。
 * @param[out] out: 当前摘要。 @retval 查询结果。 @note 任意任务，非 ISR。 */
[[nodiscard]] Result info(Target target, Epoch now, Info &out) noexcept;
/** @brief 查询 MQTT CA 状态。 @retval 当前状态。 @note 任意任务，非 ISR。 */
[[nodiscard]] State mqttState() noexcept;
/** @brief 查询指定目标 CA 的可用状态。 @param target: CA 目标。
 * @retval 当前状态；槽读取失败视为过期，非法目标为 kNone。 @note 任意任务，非 ISR。 */
[[nodiscard]] State slotState(Target target) noexcept;
/** @brief 读取 MQTT 文件元数据及版本。 @retval 同一版本的快照。 @note 仅 kNet 或启动任务。 */
[[nodiscard]] MqttCa mqttCa() noexcept;
/** @brief 读取指定目标的文件元数据及版本。 @param target: CA 目标。
 * @retval 同一临界区内的快照，非法目标为空快照。 @note 任意任务，非 ISR。 */
[[nodiscard]] SlotCa slotCa(Target target) noexcept;
/** @brief 读取待试连证书摘要。 @return 无候选时为空。 @note 任意任务，非 ISR。 */
[[nodiscard]] std::optional<MqttCa> candidate() noexcept;
/** @brief 借用已暂存的 PEM。 @return 直到结算前可用于 AT 上传的字节。 @note 仅 kNet；试连结束后须等 AT 释放。 */
[[nodiscard]] std::span<const uint8_t> candidatePem() noexcept;
/** @brief 结算暂存证书并释放上传事务。 @param apply 是否写入正式槽。 @return 提升结果；清理失败由启动恢复。 @note 仅证书工作任务，AT 已释放借用。 */
[[nodiscard]] Result settleCandidate(bool apply) noexcept;
/** @brief 放弃 RAM 中的候选。 @note 无法创建清理任务时使用，启动时擦除暂存键。 */
void dropCandidate() noexcept;
/** @brief 判断已导入的证书能否用作信任锚。 @param state: 当前状态。 @retval 可用。 */
[[nodiscard]] constexpr bool usable(State state) noexcept
{
    return state == State::kValid || state == State::kTimeUnknown;
}
/** @brief 独占事务缓冲并读出匹配版本的 MQTT PEM。 @param revision: 列表查询使用的版本。
 * @param[out] pem: 借用的 PEM，成功后须归还。 @retval 借用结果。 @note 仅 kNet，可阻塞。 */
[[nodiscard]] Result acquireMqttPem(uint32_t revision, std::span<const uint8_t> &pem) noexcept;
/** @brief 结束 MQTT 对事务缓冲的借用。 @note 仅 kNet，AT 不再读取 PEM 后调用。 */
void releaseMqttPem() noexcept;
/** @brief 独占事务缓冲并读出匹配版本的指定目标 PEM。 @param target: CA 目标。
 * @param owner: 借用方，仅 kMqtt、kHttpProbe 或 kNtrip。 @param revision: 查询快照使用的版本。
 * @param[out] pem: 借用的 PEM，成功后须经 releasePem 归还。
 * @retval kOk 成功；kTarget 目标或借用方非法；kNotFound 空槽；kExpired 证书不可用；
 * kTransaction 版本已变；kBusy 事务缓冲被占用；kStorage 持久化记录与缓存不符。
 * @note 仅 kNet，可阻塞于 NVS；占用时立即返回 kBusy，由调用方退避重试。 */
[[nodiscard]] Result acquirePem(Target target, Owner owner, uint32_t revision,
                                std::span<const uint8_t> &pem) noexcept;
/** @brief 结束借用，仅释放属于 owner 的事务缓冲。 @param owner: 借用方，仅 kMqtt、kHttpProbe 或 kNtrip。
 * @note 仅 kNet，AT 不再读取 PEM 后调用；其他所有者的事务不受影响。 */
void releasePem(Owner owner) noexcept;
/** @brief 创建上传事务。 @param owner: HTTP 或蓝牙。 @param target: CA 目标。
 * @param total: 期望字节数。 @param nowMs: 单调时间。 @retval 创建结果。 @note 非实时配置命令。 */
[[nodiscard]] Result begin(Owner owner, Target target, size_t total, uint32_t nowMs) noexcept;
/** @brief 追加连续分片。 @param owner: HTTP 或蓝牙。 @param offset: 分片起点。
 * @param bytes: 本片内容。 @param nowMs: 单调时间。 @retval 追加结果。 @note 非 ISR。 */
[[nodiscard]] Result append(Owner owner, size_t offset, std::span<const uint8_t> bytes,
                            uint32_t nowMs) noexcept;
/** @brief 保留完整事务以便在非实时任务验证和持久化。 @param owner: HTTP 或蓝牙。
 * @param nowMs: 单调时间。 @retval 事务结果。 @note 非 ISR。 */
[[nodiscard]] Result seal(Owner owner, uint32_t nowMs) noexcept;
/** @brief 验证封存事务并持久化；远程 MQTT 目标只写暂存槽。 @param now: 可靠 Unix 秒。 @param crc: 可选传输 CRC32。
 * @param hash: 可选预期 SHA-256。 @param[out] out: 已提交摘要。 @retval 提交结果。
 * @note 调用方独占封存事务，非实时任务，可能阻塞。 */
[[nodiscard]] Result finish(Epoch now, std::optional<uint32_t> crc, const Hash *hash,
                            Info &out) noexcept;
/** @brief 取消上传事务。 @param owner: HTTP 或蓝牙。
 * @param sealed: 仅在确认封存事务的提交尚未开始时为真。 @note 非 ISR。 */
void cancel(Owner owner, bool sealed = false) noexcept;
/** @brief 丢弃闲置的蓝牙事务。 @param nowMs: 单调时间。 @note 非 ISR。 */
void expire(uint32_t nowMs) noexcept;
/** @brief 删除持久化证书。 @param target: CA 目标。 @retval 删除结果。
 * @note 非实时任务，可能阻塞。 */
[[nodiscard]] Result erase(Target target) noexcept;

} // namespace app::ca
