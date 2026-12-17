// CA 独立 NVS 命名空间与单一事务缓冲。任意任务可查摘要，非实时任务独占 NVS 写。
// 堆档位：第 3 档。证书配置、启动读取和 UFS 缓存未命中共用一个限量暂存区。
#include "modules/ca/CaStore.hpp"

#include <algorithm>
#include <new>
#include <utility>

#include "NvsStore.h"
#include "fw/Log.hpp"
#include "modules/ca/CaVerify.hpp"
#include "modules/net/StagedApply.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "nvs.h"
#include "proto/Bytes.hpp"
#include "rtos/CriticalSection.hpp"

namespace app::ca {
namespace {
constexpr auto kNamespace = "ca";
constexpr uint8_t kVersion = 1;
constexpr int32_t kPhoneTimeoutMs = 30000;
constexpr std::array kTargets{Target::kMqtt, Target::kNtrip, Target::kHttp};

struct Slot {
    Certificate cert{};
    Result result{};
    /// 曾在可信时间下判定过期；仅运行态 RAM，不写 NVS。可信时间丢失后据此保持过期，防止回落 time_unknown 复活。
    bool expiredSticky{};
};

struct Upload {
    uint8_t *data{};
    Owner owner{};
    Target target{};
    size_t total{};
    size_t used{};
    uint32_t lastMs{};
    bool sealed{};
};

constinit portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
constinit std::array<Slot, kTargets.size()> s_slots{};
constinit Upload s_upload{};
constinit Epoch s_time{};
constinit std::array<uint32_t, kTargets.size()> s_revisions{};
constinit Slot s_candidate{};

/** @brief 验证目标编号。 @param target: CA 目标。 @retval 合法目标时为真。 */
bool valid(Target target) noexcept
{
    return target >= Target::kMqtt && target <= Target::kHttp;
}

/** @brief 找到目标缓存。 @param target: 已验证目标。 @retval 对应缓存。 @note 持 s_mux。 */
Slot &slotFor(Target target) noexcept
{
    return s_slots[static_cast<size_t>(target) - 1U];
}

/** @brief 找到目标修订号。 @param target: 已验证目标。 @retval 修订号引用。 @note 持 s_mux。 */
uint32_t &revisionFor(Target target) noexcept
{
    return s_revisions[static_cast<size_t>(target) - 1U];
}

/** @brief 按可信时间刷新槽位的过期粘滞标记。 @param slot: 目标槽位。 @param now: 可信 UTC 秒，空表示失去时源。
 * @note 持 s_mux。有时间时：晚于 through 置位，处于有效期内清除；失去时源时保持原值。 */
void refreshSticky(Slot &slot, Epoch now) noexcept
{
    if (!now || slot.cert.info.size == 0U) {
        return;
    }
    if (*now > slot.cert.through) {
        slot.expiredSticky = true;
    } else if (stateOf(slot.cert, now) == State::kValid) {
        slot.expiredSticky = false;
    }
}

/** @brief 发布操作结果，只递增该目标的修订号。 @param target: 已验证目标。
 * @param slot: 新摘要及状态。 @note 持 s_mux。 */
void publish(Target target, const Slot &slot) noexcept
{
    auto &dst = slotFor(target);
    dst = slot;
    dst.expiredSticky = false; // 新证书从头判定，不继承旧证书的过期记忆
    refreshSticky(dst, s_time);
    ++revisionFor(target);
}

/** @brief 抢占全局事务所有权。 @param owner: 新所有者。 @retval 是否抢占成功。 @note 非 ISR。 */
bool claim(Owner owner) noexcept
{
    const rtos::CriticalSection lock{s_mux};
    if (s_upload.owner != Owner::kNone) {
        return false;
    }
    s_upload.owner = owner;
    return true;
}

/** @brief 结束独占事务，先在锁外释放缓冲。 @param bytes: 已摘下的缓冲或空指针。 @note 非 ISR。 */
void release(const uint8_t *bytes) noexcept
{
    delete[] bytes;
    const rtos::CriticalSection lock{s_mux};
    s_upload = {};
}

/** @brief 独占并按 PEM 长度分配事务缓冲。 @param upload: 上传元数据及长度。 @retval 分配结果。 */
Result allocate(Upload upload) noexcept
{
    if (upload.target == Target::kMqtt && app::mqtt::staged::anyBusy()) {
        return Result::kBusy;
    }
    if (!claim(upload.owner)) {
        return Result::kBusy;
    }
    // 记录头和 PEM 复用缓冲，最后一字节供解析器补 NUL。占位期间只有分配方能发布缓冲。
    upload.data = new (std::nothrow) uint8_t[kHeaderSize + upload.total + 1U];
    const rtos::CriticalSection lock{s_mux};
    s_upload = upload.data != nullptr ? upload : Upload{};
    return s_upload.data != nullptr ? Result::kOk : Result::kStorage;
}

/** @brief 取得独占记录缓冲。 @param upload: 已分配的事务。 @retval 记录和 NUL 哨兵。 */
std::span<uint8_t> buffer(const Upload &upload) noexcept
{
    return {upload.data, kHeaderSize + upload.total + 1U};
}

/** @brief 计算槽位证书状态，失去时源时已知过期的证书保持过期。 @param slot: 槽位。 @param now: 可信 UTC 秒。
 * @retval 证书状态。 @note 持 s_mux。 */
State stateWithSticky(const Slot &slot, Epoch now) noexcept
{
    const auto state = stateOf(slot.cert, now);
    return state == State::kTimeUnknown && slot.expiredSticky ? State::kExpired : state;
}

/** @brief 检查缓存中的目标证书。 @param target: 已验证目标。 @retval 当前状态，读取失败视为过期。
 * @note 持 s_mux。 */
State slotStateLocked(Target target) noexcept
{
    const auto &slot = slotFor(target);
    return slot.result == Result::kOk ? stateWithSticky(slot, s_time) : State::kExpired;
}

/** @brief 以指定模式打开 CA 命名空间。 @param mode: 读写模式。
 * @param[out] handle: NVS 句柄。 @retval IDF 状态。 */
esp_err_t open(nvs_open_mode_t mode, nvs_handle_t &handle) noexcept
{
    return nvs_store_open_cfg(kNamespace, mode, &handle);
}

/** @brief 将存储错误映射到 CA 结果。 @param error: IDF 状态。 @retval CA 结果。 */
Result fromNvs(esp_err_t error) noexcept
{
    if (error == ESP_OK) {
        return Result::kOk;
    }
    return error == ESP_ERR_NVS_NOT_FOUND ? Result::kNotFound : Result::kStorage;
}

/** @brief 读取并解码单条记录。 @param handle: NVS 句柄。 @param target: 已验证目标。
 * @param[out] blob: 记录缓冲。 @param[out] meta: 记录头元数据。 @retval 读取结果。 */
Result read(nvs_handle_t handle, Target target, std::span<uint8_t> blob, Info &meta) noexcept
{
    size_t size = blob.size();
    const auto error = nvs_get_blob(handle, nameOf(target), blob.data(), &size);
    if (error != ESP_OK) {
        return fromNvs(error);
    }
    if (size > blob.size()) {
        return Result::kStorage;
    }
    proto::ByteReader reader{blob.first(size)};
    if (reader.u8() != kVersion || reader.u8() != 0U) {
        return Result::kStorage;
    }
    meta.size = reader.u16();
    const auto hash = reader.take(meta.hash.size());
    meta.notAfter = reader.u32();
    if (!reader.ok() || meta.size == 0U || meta.size != reader.remaining()) {
        return Result::kStorage;
    }
    std::ranges::copy(hash, meta.hash.begin());
    return Result::kOk;
}

/** @brief 独立加载一个持久化槽，暂存区随本槽释放。 @param handle: 只读 NVS 句柄。
 * @param target: 已验证目标。 @retval 校验后的槽摘要。 @note 启动证书任务。 */
Slot loadSlot(nvs_handle_t handle, Target target) noexcept
{
    size_t size{};
    const auto error = nvs_get_blob(handle, nameOf(target), nullptr, &size);
    if (error != ESP_OK) {
        return {.result = fromNvs(error)};
    }
    if (size <= kHeaderSize || size > kBlobSize) {
        return {.result = Result::kStorage};
    }
    auto *const bytes = new (std::nothrow) uint8_t[size + 1U];
    if (bytes == nullptr) {
        return {.result = Result::kStorage};
    }
    Info meta{};
    Slot slot{};
    const std::span blob{bytes, size + 1U};
    if (read(handle, target, blob.first(size), meta) != Result::kOk ||
        verify(blob.subspan(kHeaderSize, meta.size + 1U), {}, {}, &meta.hash, slot.cert) !=
            Result::kOk ||
        meta.notAfter != slot.cert.info.notAfter) {
        slot = {.result = Result::kStorage};
    }
    delete[] bytes;
    return slot;
}

/** @brief 写入或擦除单条 NVS 记录。 @param key: 正式槽或暂存槽键。
 * @param blob: 完整记录，空表示擦除。 @return NVS 操作结果。 @note 非实时任务。 */
Result persist(const char *key, std::span<const uint8_t> blob) noexcept
{
    const store::WriteGuard guard;
    if (!guard.active()) {
        return Result::kStorage;
    }
    nvs_handle_t handle{};
    auto error = open(NVS_READWRITE, handle);
    if (error == ESP_OK) {
        error = blob.empty() ? nvs_erase_key(handle, key)
                             : nvs_set_blob(handle, key, blob.data(), blob.size());
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return fromNvs(error);
}

/** @brief 产生上传结束日志。 @param target: CA 目标。 @param hash: 已持久化摘要。
 * @note 非实时任务，只输出摘要前缀。 */
void logImport(Target target, const Hash &hash) noexcept
{
    constexpr int kPrefixChars = 16;
    const auto hex = hexOf(hash);
    FW_LOGI(fw::TraceCat::kSys, "ca: %s imported sha256=%.*s", nameOf(target), kPrefixChars,
            hex.data());
}
} // namespace

const char *nameOf(Result result) noexcept
{
    constexpr std::array kNames{"ok",      "busy",    "size",     "transaction",
                                "digest",  "not_pem", "not_ca",   "expired",
                                "storage", "target",  "not_found"};
    return kNames[static_cast<size_t>(result)];
}

void setTime(Epoch now) noexcept
{
    const rtos::CriticalSection lock{s_mux};
    s_time = now;
    for (auto &slot : s_slots) {
        refreshSticky(slot, now);
    }
}

Epoch time() noexcept
{
    const rtos::CriticalSection lock{s_mux};
    return s_time;
}

void load() noexcept
{
    if (!claim(Owner::kLoad)) {
        return;
    }
    nvs_handle_t handle{};
    const auto result = fromNvs(open(NVS_READONLY, handle));
    for (const auto target : kTargets) {
        const auto slot = result == Result::kOk ? loadSlot(handle, target) : Slot{.result = result};
        const rtos::CriticalSection lock{s_mux};
        publish(target, slot.result == Result::kNotFound ? Slot{} : slot);
    }
    if (result == Result::kOk) {
        nvs_close(handle);
    }
    // 正式槽是启动时唯一信任来源。
    constexpr const char *kMqttNewKeyName = "mqtt_new";
    static_assert(std::string_view{kMqttNewKeyName} == kMqttNewKey);
    static_cast<void>(persist(kMqttNewKeyName, {}));
    release(nullptr);
}

Result info(Target target, Epoch now, Info &out) noexcept
{
    if (!valid(target)) {
        return Result::kTarget;
    }
    const rtos::CriticalSection lock{s_mux};
    const auto &slot = slotFor(target);
    out = slot.cert.info;
    out.state = stateWithSticky(slot, now);
    return slot.result;
}

State mqttState() noexcept
{
    return slotState(Target::kMqtt);
}

State slotState(Target target) noexcept
{
    if (!valid(target)) {
        return State::kNone;
    }
    const rtos::CriticalSection lock{s_mux};
    return slotStateLocked(target);
}

MqttCa mqttCa() noexcept
{
    return slotCa(Target::kMqtt);
}

SlotCa slotCa(Target target) noexcept
{
    if (!valid(target)) {
        return {};
    }
    const rtos::CriticalSection lock{s_mux};
    const auto &meta = slotFor(target).cert.info;
    return {meta.hash, revisionFor(target), meta.size, slotStateLocked(target)};
}

std::optional<MqttCa> candidate() noexcept
{
    const rtos::CriticalSection lock{s_mux};
    const auto &info = s_candidate.cert.info;
    if (info.size == 0U) {
        return {};
    }
    return MqttCa{info.hash, revisionFor(Target::kMqtt), info.size,
                  stateOf(s_candidate.cert, s_time)};
}

std::span<const uint8_t> candidatePem() noexcept
{
    const rtos::CriticalSection lock{s_mux};
    if (s_candidate.cert.info.size == 0U) {
        return {};
    }
    return buffer(s_upload).subspan(kHeaderSize, s_upload.total);
}

Result settleCandidate(bool apply) noexcept
{
    std::span<const uint8_t> blob;
    Slot slot;
    bool eligible{};
    {
        const rtos::CriticalSection lock{s_mux};
        if (s_candidate.cert.info.size == 0U) {
            return Result::kTransaction;
        }
        slot = s_candidate;
        blob = buffer(s_upload).first(kHeaderSize + s_upload.total);
        eligible = usable(stateOf(slot.cert, s_time));
    }
    auto result = Result::kOk;
    if (apply) {
        result = eligible ? persist(nameOf(Target::kMqtt), blob) : Result::kExpired;
    }
    constexpr const char *kMqttNewKeyName = "mqtt_new";
    static_assert(std::string_view{kMqttNewKeyName} == kMqttNewKey);
    static_cast<void>(persist(kMqttNewKeyName, {}));
    {
        const rtos::CriticalSection lock{s_mux};
        if (apply && result == Result::kOk) {
            publish(Target::kMqtt, slot);
        }
        s_candidate = {};
    }
    cancel(Owner::kRemote, true);
    if (apply && result == Result::kOk) {
        logImport(Target::kMqtt, slot.cert.info.hash);
    }
    return result;
}

void dropCandidate() noexcept
{
    {
        const rtos::CriticalSection lock{s_mux};
        s_candidate = {};
    }
    cancel(Owner::kRemote, true);
}

Result acquireMqttPem(uint32_t revision, std::span<const uint8_t> &pem) noexcept
{
    return acquirePem(Target::kMqtt, Owner::kMqtt, revision, pem);
}

void releaseMqttPem() noexcept
{
    releasePem(Owner::kMqtt);
}

Result acquirePem(Target target, Owner owner, uint32_t revision,
                  std::span<const uint8_t> &pem) noexcept
{
    if (!valid(target) ||
        !(owner == Owner::kMqtt || owner == Owner::kHttpProbe || owner == Owner::kNtrip)) {
        return Result::kTarget;
    }
    // 先在同一临界区取得缓存快照，空槽、过期和版本冲突不占用事务缓冲。
    Hash hash{};
    size_t size{};
    {
        const rtos::CriticalSection lock{s_mux};
        const auto &slot = slotFor(target);
        if (slot.result != Result::kOk || slot.cert.info.size == 0U) {
            return Result::kNotFound;
        }
        if (!usable(slotStateLocked(target))) {
            return Result::kExpired;
        }
        if (revisionFor(target) != revision) {
            return Result::kTransaction;
        }
        hash = slot.cert.info.hash;
        size = slot.cert.info.size;
    }
    auto result = allocate({.owner = owner, .total = size});
    if (result != Result::kOk) {
        return result;
    }
    // 快照与占用缓冲之间可能有其他通道换证，占用后版本不变即保证记录不再被改写。
    {
        const rtos::CriticalSection lock{s_mux};
        if (revisionFor(target) != revision) {
            result = Result::kTransaction;
        }
    }
    Info meta{};
    const auto blob = buffer(s_upload);
    if (result == Result::kOk) {
        nvs_handle_t handle{};
        result = fromNvs(open(NVS_READONLY, handle));
        if (result == Result::kOk) {
            result = read(handle, target, blob.first(blob.size() - 1U), meta);
            nvs_close(handle);
        }
    }
    if (result == Result::kOk) {
        const rtos::CriticalSection lock{s_mux};
        if (!usable(slotStateLocked(target))) {
            result = Result::kExpired;
        } else if (hash != meta.hash || size != meta.size) {
            result = Result::kStorage;
        }
    }
    if (result == Result::kOk) {
        pem = blob.subspan(kHeaderSize, meta.size);
    } else {
        releasePem(owner);
    }
    return result;
}

void releasePem(Owner owner) noexcept
{
    if (owner == Owner::kMqtt || owner == Owner::kHttpProbe || owner == Owner::kNtrip) {
        cancel(owner);
    }
}

Result begin(Owner owner, Target target, size_t total, uint32_t nowMs) noexcept
{
    if (!valid(target)) {
        return Result::kTarget;
    }
    if (total == 0U || total > kMaxPem) {
        return Result::kSize;
    }
    expire(nowMs);
    return allocate({.owner = owner, .target = target, .total = total, .lastMs = nowMs});
}

Result append(Owner owner, size_t offset, std::span<const uint8_t> bytes, uint32_t nowMs) noexcept
{
    expire(nowMs);
    const rtos::CriticalSection lock{s_mux};
    if (s_upload.owner != owner || s_upload.data == nullptr || s_upload.sealed ||
        offset != s_upload.used || bytes.empty() || bytes.size() > s_upload.total - s_upload.used) {
        return Result::kTransaction;
    }
    std::ranges::copy(bytes, buffer(s_upload).subspan(kHeaderSize + offset).begin());
    s_upload.used += bytes.size();
    s_upload.lastMs = nowMs;
    return Result::kOk;
}

Result seal(Owner owner, uint32_t nowMs) noexcept
{
    expire(nowMs);
    const rtos::CriticalSection lock{s_mux};
    if (s_upload.owner != owner || s_upload.data == nullptr || s_upload.sealed ||
        s_upload.total != s_upload.used) {
        return Result::kTransaction;
    }
    s_upload.sealed = true;
    return Result::kOk;
}

/** @brief MQTT CA 写入/删除的 RAII 互斥守卫，确保任意退出路径均释放声明。 */
struct MqttCaMutateGuard final {
    bool held{};
    bool ok{true};

    /** @brief 按目标非阻塞申请互斥槽位。 @param target: CA 目标。 */
    explicit MqttCaMutateGuard(Target target) noexcept
    {
        if (target == Target::kMqtt) {
            held = app::mqtt::staged::tryClaimCaMutate();
            ok = held;
        }
    }
    MqttCaMutateGuard(const MqttCaMutateGuard &) = delete;
    MqttCaMutateGuard &operator=(const MqttCaMutateGuard &) = delete;

    /** @brief 析构时释放已持有的 MQTT CA 互斥槽位。 */
    ~MqttCaMutateGuard() noexcept
    {
        if (held) {
            app::mqtt::staged::releaseCaMutate();
        }
    }
};

Result finish(Epoch now, std::optional<uint32_t> crc, const Hash *hash, Info &out) noexcept
{
    Upload upload{};
    {
        const rtos::CriticalSection lock{s_mux};
        upload = s_upload;
    }
    const MqttCaMutateGuard mutateGuard{upload.target};
    if (!mutateGuard.ok) {
        cancel(upload.owner, true);
        return Result::kBusy;
    }
    const bool stage = upload.owner == Owner::kRemote && upload.target == Target::kMqtt;
    Slot slot{};
    const auto blob = buffer(upload);
    auto result = verify(blob.subspan(kHeaderSize, upload.total + 1U), now, crc, hash, slot.cert);
    if (result == Result::kOk) {
        const auto &meta = slot.cert.info;
        proto::ByteWriter header{blob.first<kHeaderSize>()};
        header.u8(kVersion);
        header.u8(0);
        header.u16(meta.size);
        header.bytes(meta.hash);
        header.u32(meta.notAfter);
        constexpr const char *kMqttNewKeyName = "mqtt_new";
        static_assert(std::string_view{kMqttNewKeyName} == kMqttNewKey);
        result = persist(stage ? kMqttNewKeyName : nameOf(upload.target),
                         blob.first(kHeaderSize + meta.size));
    }
    if (result == Result::kOk) {
        const rtos::CriticalSection lock{s_mux};
        if (stage) {
            s_candidate = slot;
        } else {
            publish(upload.target, slot);
        }
        out = slot.cert.info;
    }
    if (stage && result == Result::kOk) {
        return result;
    }
    cancel(upload.owner, true);
    if (result == Result::kOk) {
        logImport(upload.target, out.hash);
    }
    return result;
}

void cancel(Owner owner, bool sealed) noexcept
{
    const uint8_t *bytes{};
    {
        const rtos::CriticalSection lock{s_mux};
        if (s_upload.owner == owner && (sealed || !s_upload.sealed)) {
            bytes = std::exchange(s_upload.data, nullptr);
        }
    }
    if (bytes != nullptr) {
        release(bytes);
    }
}

void expire(uint32_t nowMs) noexcept
{
    const uint8_t *bytes{};
    {
        const rtos::CriticalSection lock{s_mux};
        // 30 s 小于半周期。跨任务的较早快照不能令较新的分片超时。
        if (s_upload.owner == Owner::kPhone && !s_upload.sealed &&
            static_cast<int32_t>(nowMs - s_upload.lastMs) >= kPhoneTimeoutMs) {
            bytes = std::exchange(s_upload.data, nullptr);
        }
    }
    if (bytes != nullptr) {
        release(bytes);
    }
}

Result erase(Target target) noexcept
{
    if (!valid(target)) {
        return Result::kTarget;
    }
    const MqttCaMutateGuard mutateGuard{target};
    if (!mutateGuard.ok) {
        return Result::kBusy;
    }
    if (!claim(Owner::kDelete)) {
        return Result::kBusy;
    }
    const auto result = persist(nameOf(target), {});
    const rtos::CriticalSection lock{s_mux};
    if (result == Result::kOk) {
        publish(target, {});
    }
    s_upload = {};
    return result;
}

} // namespace app::ca
