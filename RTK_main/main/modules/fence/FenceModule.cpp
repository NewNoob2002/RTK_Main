// kLink 上的本地围栏执行、NVS 桥接、定位判定和指示器。
// 初始化可开 NVS 句柄；运行期只在 kLink 使用持久化后端，非 ISR。
#include "modules/fence/FenceModule.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include "app/ConsoleProfile.hpp"
#include "app/PowerRequests.hpp"

#include "AppContext.hpp"
#include "NvsStore.h"
#include "def/IndicatorDef.hpp"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "fw/Log.hpp"
#include "modules/fence/FenceFault.hpp"
#include "modules/fence/FenceWire.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "proto/AlarmCodec.hpp"
#include "proto/Bytes.hpp"
#include "rtos/EspStatus.hpp"
#include "support/UtcTime.hpp"

namespace app {
namespace {
using namespace fence;

constexpr uint16_t kList = 0x60U;
constexpr uint16_t kDetail = 0x61U;
constexpr uint16_t kControl = 0x62U;
#if RTK_GNSS_ENABLED
constexpr uint32_t kFixExpiryMs = 2000U;
// 跨任务提交的最长等待；超时仍在队列中的请求被撤回。
constexpr uint32_t kSubmitWaitMs = 2000U;
#endif
constexpr uint32_t kAlarmRefreshMs = 25000U;
constexpr auto kFenceSource = indicator::Source::kFenceFirst;
// 围栏队列和 MQTT 邮箱的跨任务锁。FenceModule 仅 s_app.fence 一个实例；空闲值非零，放在成员里会把
// 整个 s_app 挤出 .bss，运行期初始化又依赖启动顺序（OLED 首帧可能早于围栏加载），故用文件级常量初值。
constinit portMUX_TYPE s_queue_mux = portMUX_INITIALIZER_UNLOCKED;

/** @brief 打开单次操作的围栏命名空间。 @param mode: 读或写。 @param handle: 输出句柄。 @retval IDF 状态。 */
esp_err_t open(nvs_open_mode_t mode, nvs_handle_t &handle) noexcept
{
    return nvs_open_from_partition(NVS_STORE_CFG_PARTITION, NVS_STORE_FENCE_NAMESPACE, mode,
                                   &handle);
}

/** @brief 从 NVS 读取有界 blob。 @param key: 短键名。 @param out: 目标。 @param size: 成功字节数。 @retval IO 结果。 */
fw::Status read(void *, const char *key, std::span<uint8_t> out, size_t &size) noexcept
{
    nvs_handle_t handle{};
    auto error = open(NVS_READONLY, handle);
    if (error == ESP_OK) {
        size = out.size();
        error = nvs_get_blob(handle, key, out.data(), &size);
        nvs_close(handle);
    }
    if (error == ESP_ERR_NVS_INVALID_LENGTH) {
        return fw::Status::kCorrupt;
    }
    return error == ESP_ERR_NVS_NOT_FOUND ? fw::Status::kNotFound : rtos::fromEspErr(error);
}

#if defined(ESP_PLATFORM)
/** @brief 让 kLink 永久停住等待物理断电；每秒打印标记并喂 TWDT。 @param when: 阶段。 @param key: 键名。 */
[[noreturn]] void holdForPowerCut(fence::fault::When when, const char *key) noexcept
{
    constexpr uint32_t kHaltLogMs = 1000U;
    const char *const stage = when == fence::fault::When::kBefore ? "before" : "after";
    for (;;) {
        FW_LOGW(fw::TraceCat::kSys, "FENCE_FAULT_HALT %s key=%s", stage, key);
        // 未订阅 TWDT 时返回错误无害：停住本就是等待断电。
        if (esp_task_wdt_reset() != ESP_OK) {
            FW_LOGW(fw::TraceCat::kSys, "fence fault: kLink not on TWDT");
        }
        vTaskDelay(pdMS_TO_TICKS(kHaltLogMs));
    }
}
#endif

/**
 * @brief DEV 断电注入：命中设定的写入阶段即让 kLink 原地停住，等待物理断电，不再返回。
 * @param when: 写入前或提交后。 @param key: 正在写的键。
 * @note 仅 ESP 平台 DEV 档位生效；停住期间喂任务看门狗，避免 TWDT 复位把断电窗口变成软复位。
 */
void haltAt(fence::fault::When when, const char *key) noexcept
{
#if defined(ESP_PLATFORM)
    if constexpr (kConsoleProfile == ConsoleProfile::kDev) {
        if (fence::fault::take(when, key)) {
            holdForPowerCut(when, key);
        }
    }
#else
    (void)when;
    (void)key;
#endif
}

/** @brief 写入或擦除并提交一个键。 @param key: 短键名。 @param data: 写入内容，空表示擦除。 @retval IO 结果。 */
fw::Status mutate(const char *key, std::span<const uint8_t> data) noexcept
{
    haltAt(fence::fault::When::kBefore, key);
    nvs_handle_t handle{};
    auto error = open(NVS_READWRITE, handle);
    if (error == ESP_OK) {
        error = data.empty() ? nvs_erase_key(handle, key)
                             : nvs_set_blob(handle, key, data.data(), data.size());
        if (error == ESP_OK) {
            error = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    const auto status =
        error == ESP_ERR_NVS_NOT_FOUND ? fw::Status::kNotFound : rtos::fromEspErr(error);
    if (fw::isOk(status)) {
        haltAt(fence::fault::When::kAfter, key);
    }
    return status;
}

/** @brief 写入并提交 blob。 @param key: 短键名。 @param data: 序列化数据。 @retval IO 结果。 */
fw::Status write(void *, const char *key, std::span<const uint8_t> data) noexcept
{
    return mutate(key, data);
}

/** @brief 擦除并提交单槽。 @param key: 短键名。 @retval IO 结果。 */
fw::Status erase(void *, const char *key) noexcept
{
    return mutate(key, {});
}

#if RTK_CELLULAR_ENABLED
/** @brief 判断 MQTT 结果是否已进入执行，可用其请求时刻校准 UTC。 @param code: 线路结果码。 @retval 可用时为真。 */
bool acceptedTime(uint8_t code) noexcept
{
    const auto value = static_cast<Code>(code);
    return value == Code::kOk || value == Code::kBusy || value == Code::kIo ||
           value >= Code::kTxnInvalid;
}
#endif

/** @brief 读取单调时钟。 @retval 时间戳，单位为毫秒。 */
uint64_t uptime() noexcept
{
    // esp_timer_get_time 返回非负开机微秒。
    return static_cast<uint64_t>(esp_timer_get_time()) / kUsPerMsec;
}

#if RTK_GNSS_ENABLED
/** @brief 将 GNSS UTC 转为 Unix 毫秒。 @param utc: UTC 字段。 @retval 非法或未知的 UTC 返回 0。 @note 纯函数，线程及 ISR 安全。 */
uint64_t gnssEpoch(const gnss::UtcTime &utc) noexcept
{
    if (utc.ms >= kMsPerMin) {
        return 0U;
    }
    // 已校验分钟内毫秒，拆出的秒数至多 59，余数至多 999。
    const auto sec = static_cast<uint8_t>(utc.ms / kMsPerSec);
    // 同上，余数小于 1000，u16 足够表示。
    const auto msec = static_cast<uint16_t>(utc.ms % kMsPerSec);
    return utcToEpochMs(utc.year, utc.month, utc.day, utc.hour, utc.minute, sec, msec);
}

#endif

/** @brief 生成 Nav 统一两字节操作结果。 @param payload: 至少两字节。 @param ok: 是否成功。 @retval 有效长度。 */
size_t navResult(std::span<uint8_t> payload, bool ok) noexcept
{
    if (payload.size() < 2U) {
        return 0U;
    }
    payload[0] = ok ? 1U : 2U;
    payload[1] = payload[0];
    return 2U;
}
} // namespace

fw::Result FenceModule::init() noexcept
{
    status_.alarmSlot = fence::kNoSlot;
#if RTK_CELLULAR_ENABLED
    mqtt_.nextAlarmSeq = 1U;
#endif
    alarmBlink_ = fence::kDefaultBlink;
    const auto loaded = store_.load({nullptr, &read, &write, &erase}, scratch());
    if (!fw::isOk(loaded)) {
        FW_LOGW(fw::TraceCat::kSys, "fence NVS load: %s", fw::toString(loaded));
    }
    std::array<fence::LogEntry, 1> last{};
    if (store_.log(last) != 0U) {
        FW_LOGW(fw::TraceCat::kSys, "fence rejected invalid stored slots, see fence log");
    }
    publishMqttSnapshot();
    return fw::Result::kOk;
}

fw::Result FenceModule::start() noexcept
{
    owner_.store(xTaskGetCurrentTaskHandle(), std::memory_order_release);
    return fw::Result::kOk;
}

fw::Status FenceModule::access(void (*action)(FenceModule &, void *) noexcept, void *user) noexcept
{
    const auto owner = owner_.load(std::memory_order_acquire);
    if (owner == nullptr || action == nullptr) {
        return fw::Status::kInvalidState;
    }
    Request request{action, user};
    taskENTER_CRITICAL(&s_queue_mux);
    const auto found = std::find(queue_.begin(), queue_.end(), nullptr);
    const bool available = found != queue_.end();
    if (available) {
        *found = &request;
    }
    taskEXIT_CRITICAL(&s_queue_mux);
    if (!available) {
        return fw::Status::kBusy;
    }
    if (xTaskGetCurrentTaskHandle() == owner) {
        // Web 和 Nav 在 kLink 上保留入队顺序，直接完成队列中的请求。
        drain();
    } else {
        const auto expiry = rtos::nowMs();
        while (!request.done.load(std::memory_order_acquire)) {
            if (rtos::nowMs() - expiry > kSubmitWaitMs) {
                taskENTER_CRITICAL(&s_queue_mux);
                const auto queued = std::find(queue_.begin(), queue_.end(), &request);
                const bool cancelled = queued != queue_.end();
                if (cancelled) {
                    std::move(std::next(queued), queue_.end(), queued);
                    queue_.back() = nullptr;
                }
                taskEXIT_CRITICAL(&s_queue_mux);
                if (cancelled) {
                    return fw::Status::kTimeout;
                }
                // 已执行的请求借用调用方数据，只能等 NVS 返回后释放。
            }
            vTaskDelay(1U);
        }
    }
    return fw::Status::kOk;
}

void FenceModule::drain() noexcept
{
    for (size_t i = 0U; i < queue_.size(); ++i) {
        taskENTER_CRITICAL(&s_queue_mux);
        auto *request = queue_.front();
        if (request != nullptr) {
            std::move(std::next(queue_.begin()), queue_.end(), queue_.begin());
            queue_.back() = nullptr;
        }
        taskEXIT_CRITICAL(&s_queue_mux);
        if (request == nullptr) {
            return;
        }
        request->action(*this, request->user);
        request->done.store(true, std::memory_order_release);
    }
}

fw::Status FenceModule::submit(const FenceOp &op, FenceResult &out) noexcept
{
    return submitWrite(&op, out);
}

fw::Status FenceModule::submitWrite(const FenceOp *op, FenceResult &out) noexcept
{
    const power::SettingAdmission admitted;
    if (!admitted.admitted()) {
        return fw::Status::kBusy;
    }
    struct Args {
        const FenceOp *op;
        FenceResult *out;
    } args{op, &out};
    return access(
        [](FenceModule &self, void *user) noexcept {
            // 回调与 Args 在同步 access 中成对绑定。
            const auto &a = *static_cast<Args *>(user);
            *a.out = self.runWrite(a.op);
        },
        &args);
}

FenceResult FenceModule::runWrite(const FenceOp *op) noexcept
{
    const store::WriteGuard guard;
    if (!guard.active()) {
        return {Code::kBusy, op != nullptr ? op->slot : kNoSlot};
    }
    if (op == nullptr && !prepareNavWrite(navOperation_)) {
        return {Code::kInvalid, kNoSlot};
    }
    const auto &operation = op != nullptr ? *op : navOperation_;
    const auto kind = operation.kind;
    const auto source = operation.src;
    const FenceResult out = store_.apply(operation, scratch(), time_.stamp(uptime()));
    if (op == nullptr) {
        navOperation_.record = {};
        navOperation_.name = {};
    }
    if (out.code == Code::kIo) {
        FW_LOGE(fw::TraceCat::kSys, "fence persistence failed slot=%u",
                static_cast<unsigned>(out.slot));
        if (out.slot < kSlots && store_.list()[out.slot].count == 0U) {
            resetSlotState(out.slot);
        }
    }
    if (out.code != Code::kOk) {
        return out;
    }
    dirty_ = true;
    if (kind != Op::kProfile) {
        recordSlotWrite(out, source);
    }
    publishMqttSnapshot();
    return out;
}

void FenceModule::recordSlotWrite(const FenceResult &out, Src source) noexcept
{
    changed(out, source, false);
    resetSlotState(out.slot);
    if (out.selfCrossing) {
        FW_LOGW(fw::TraceCat::kSys, "fence self intersection slot=%u", unsigned(out.slot));
    }
}

void FenceModule::resetSlotState(uint8_t slot) noexcept
{
    status_.slots[slot] = {};
    previous_[slot] = {};
    crossingMs_[slot] = 0U;
    // 槽位范围 0..9，移位与掩码无损。
    crossingMask_ = static_cast<uint16_t>(crossingMask_ & ~(1U << slot));
    dirty_ = true;
}

fence::Stamp FenceModule::setHostTime(uint64_t epochMs) noexcept
{
    const auto now = uptime();
    time_.setHostEpoch(epochMs, now);
    publishMqttSnapshot();
    return time_.stamp(now);
}

std::optional<uint32_t> FenceModule::publishedSetVersion() noexcept
{
#if RTK_CELLULAR_ENABLED
    taskENTER_CRITICAL(&s_queue_mux);
    const auto version = mqtt_.setVer;
    const bool readable = mqtt_.versionReadable;
    taskEXIT_CRITICAL(&s_queue_mux);
    return readable ? std::optional{version} : std::nullopt;
#else
    return std::nullopt;
#endif
}

#if RTK_CELLULAR_ENABLED
mqtt::FencePort FenceModule::mqttPort(void (*wakeNet)() noexcept) noexcept
{
    wakeNet_ = wakeNet;
    return {this, &postMqtt, &connectMqtt, &disconnectMqtt, &ackMqtt, &ackAlarmMqtt, &snapshotMqtt};
}

bool FenceModule::postMqtt(void *ctx, mqtt::Exchange &req) noexcept
{
    // 所有 MQTT 回调由 mqttPort 绑定到本 FenceModule 实例。
    auto &self = *static_cast<FenceModule *>(ctx);
    const auto owner = self.owner_.load(std::memory_order_acquire);
    if (owner == nullptr) {
        return false;
    }
    taskENTER_CRITICAL(&s_queue_mux);
    const bool free = self.mqtt_.pending == nullptr;
    if (free) {
        self.mqtt_.pending = &req;
        self.mqtt_.queuedSession = self.mqtt_.session;
    }
    taskEXIT_CRITICAL(&s_queue_mux);
    if (free) {
        static_cast<void>(xTaskNotifyGive(owner));
    }
    return free;
}

void FenceModule::connectMqtt(void *ctx) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&s_queue_mux);
    self.mqtt_.online = true;
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::disconnectMqtt(void *ctx) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&s_queue_mux);
    ++self.mqtt_.session;
    self.mqtt_.online = false;
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::ackMqtt(void *ctx, uint32_t ver) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&s_queue_mux);
    auto &mail = self.mqtt_;
    if (mail.changed.pending && mail.changed.setVer == ver) {
        mail.changed.pending = false;
    }
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::ackAlarmMqtt(void *ctx, uint32_t seq) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&s_queue_mux);
    auto &mail = self.mqtt_;
    if (mail.count != 0U && mail.events[mail.head].seq == seq) {
        mail.pop();
    }
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::snapshotMqtt(void *ctx, mqtt::DeviceState &device, Stamp &stamp,
                               mqtt::Event *event) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&s_queue_mux);
    auto &mail = self.mqtt_;
    device.setVer = mail.setVer;
    device.profileRev = mail.profileRev;
    stamp = mail.stamp;
    if (event != nullptr) {
        if (mail.changed.pending) {
            *event = {.stamp = {mail.changed.ms, mail.changed.timeSource},
                      .ver = mail.changed.ver,
                      .setVer = mail.changed.setVer,
                      .slot = mail.changed.slot,
                      .source = mail.changed.source,
                      .kind = mqtt::EventKind::kChanged};
        } else if (mail.count != 0U) {
            const auto &e = mail.events[mail.head];
            *event = {.stamp = {e.ms, e.timeSource},
                      .position = e.position,
                      .ver = e.ver,
                      .seq = e.seq,
                      .slot = e.slot,
                      .type = e.type,
                      .kind = mqtt::EventKind::kAlarm,
                      .enter = (e.flags & 1U) != 0U,
                      .alarm = (e.flags & 2U) != 0U};
        } else {
            *event = {};
        }
    }
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::publishMqttSnapshot() noexcept
{
    const uint64_t nowUptime = uptime();
    const auto stamp = time_.stamp(nowUptime);
    const bool readable = store_.slotsReadable();
    taskENTER_CRITICAL(&s_queue_mux);
    mqtt_.stamp = stamp;
    mqtt_.setVer = store_.setVer();
    mqtt_.profileRev = store_.getProfile().rev;
    mqtt_.versionReadable = readable;
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::changed(FenceResult result, Src source, bool batch) noexcept
{
    const auto stamp = time_.stamp(uptime());
    taskENTER_CRITICAL(&s_queue_mux);
    mqtt_.changed = {.ms = stamp.ms,
                     .ver = result.ver,
                     .setVer = result.setVer,
                     .slot = batch ? kNoSlot : result.slot,
                     .source = source,
                     .timeSource = stamp.source,
                     .pending = true};
    mqtt_.setVer = result.setVer;
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::boundary(uint8_t slot, bool enter, Point point, Stamp stamp) noexcept
{
    const auto &entry = store_.list()[slot];
    const auto type = static_cast<uint8_t>(entry.type & kLowNibble); // 索引低半字节是档案类型。
    const auto warn = entry.type >> 4U;
    const auto &profile = store_.getProfile().entries[type];
    const bool alarm = profile.mode != 0U && (entry.flags & 1U) != 0U &&
                       ((enter && warn == 1U) || (!enter && warn == 2U));
    const auto flags = static_cast<uint8_t>((enter ? 1U : 0U) | (alarm ? 2U : 0U));
    taskENTER_CRITICAL(&s_queue_mux);
    mqtt_.pushAlarm({.ms = stamp.ms,
                     .position = point,
                     .ver = entry.ver,
                     .slot = slot,
                     .type = type,
                     .timeSource = stamp.source,
                     .flags = flags});
    taskEXIT_CRITICAL(&s_queue_mux);
}

void FenceModule::serveMqtt(uint32_t nowMs) noexcept
{
    // 掉线与投递用同一临界区排序，NVS 操作全部在解锁后进行。
    taskENTER_CRITICAL(&s_queue_mux);
    auto *request = mqtt_.pending;
    mqtt_.pending = nullptr;
    const auto session = mqtt_.session;
    const bool oldRequest = mqtt_.queuedSession != session;
    taskEXIT_CRITICAL(&s_queue_mux);

    const bool disconnected = mqtt_.servedSession != session;
    if (request == nullptr && !store_.needsExpiry(nowMs, disconnected)) {
        mqtt_.servedSession = session;
        return;
    }
    const power::SettingAdmission admitted;
    const store::WriteGuard guard;
    if (guard.active()) {
        store_.expire(nowMs, disconnected);
        mqtt_.servedSession = session;
    }
    if (request == nullptr) {
        return;
    }
    auto &r = request->reply;
    if (oldRequest) {
        const bool transaction = request->txn != 0U;
        // 未执行的旧会话请求不能影响后续会话。
        r.code = static_cast<uint8_t>(transaction ? Code::kTxnInvalid : Code::kBusy);
    } else if (!admitted.admitted() || !guard.active()) {
        r.code = static_cast<uint8_t>(Code::kBusy); // 关机写入门控已关闭。
    } else {
        executeMqtt(*request, nowMs);
    }
    publishMqttSnapshot();
    request->done.store(true, std::memory_order_release);
    if (wakeNet_ != nullptr) {
        wakeNet_();
    }
}

void FenceModule::executeMqtt(mqtt::Exchange &request, uint32_t nowMs) noexcept
{
    const auto now = uptime();
    const auto result = mqtt::execute(request, store_, workspace_, nowMs, time_.stamp(now));
    if (request.timePresent && acceptedTime(request.reply.code)) {
        // 32 位接收时刻只用于求有界时差，UTC 偏移基于完整开机时钟。
        const uint32_t age = nowMs - request.receivedMs;
        if (now >= age) {
            time_.setServerEpoch(request.epoch, now - age);
        }
    }
    if (result.code == Code::kOk) {
        applyMqttOk(request, result);
    } else if (result.code == Code::kIo) {
        dirty_ = true;
        if (!store_.readable()) {
            status_.slots.fill({});
            previous_.fill({});
        } else if (result.slot < kSlots && store_.list()[result.slot].count == 0U) {
            status_.slots[result.slot] = {};
            previous_[result.slot] = {};
        }
    }
}

void FenceModule::applyMqttOk(const mqtt::Exchange &request, const FenceResult &result) noexcept
{
    const auto op = request.reply.op;
    if (op == mqtt::Op::kCommit && result.changed != 0U) {
        for (size_t i = 0U; i < kSlots; ++i) {
            if ((result.changed & (1U << i)) != 0U) {
                status_.slots[i] = {};
                previous_[i] = {};
            }
        }
        changed(result, Src::kMqtt, true);
        dirty_ = true;
    } else if (op == mqtt::Op::kPatch || op == mqtt::Op::kDel ||
               (op == mqtt::Op::kPut && request.txn == 0U)) {
        status_.slots[result.slot] = {};
        previous_[result.slot] = {};
        changed(result, Src::kMqtt, false);
        dirty_ = true;
    } else if (op == mqtt::Op::kProfileSet) {
        dirty_ = true;
    }
}
#endif // RTK_CELLULAR_ENABLED

fw::Status FenceModule::get(uint8_t slot, std::span<uint8_t> &record) noexcept
{
    return store_.get(slot, scratch(), record);
}

size_t FenceModule::nav(const proto::FrameView &frame, std::span<uint8_t> payload,
                        core::DeferredHook &deferred) noexcept
{
    if (frame.msgId == kList && frame.type == proto::msg_type::kQuery) {
        return navList(store_.list(), payload);
    }
    if (frame.type == proto::msg_type::kSet && navWriteId_ == 0U) {
        if (frame.msgId == kDetail) {
            return deferNavWrite(frame, deferred);
        }
        if (frame.msgId == kControl) {
            return navControl(frame, payload, deferred);
        }
    }
    std::array<char, kNameBytes> name{};
    if (frame.msgId != kDetail || frame.type != proto::msg_type::kQuery ||
        !navName(frame.payload, name)) {
        return navResult(payload, false);
    }
    std::span<uint8_t> record;
    return fw::isOk(get(store_.find(name), record)) ? navDetail(record, payload)
                                                    : navResult(payload, false);
}

size_t FenceModule::navControl(const proto::FrameView &frame, std::span<uint8_t> payload,
                               core::DeferredHook &deferred) noexcept
{
    std::array<char, kNameBytes> name{};
    const auto code = navSetCode(frame.payload);
    if (code == NavSetCode::kPoint) {
        // 旧客户端可省略名称，但名称域的 16 字节必须全零。
        const bool unnamed = std::ranges::all_of(frame.payload.first<kNameBytes>(),
                                                 [](uint8_t byte) { return byte == 0U; });
        const bool matches = unnamed || (navName(frame.payload, name) && name == navDraft_.name);
        return navResult(payload, matches && appendNavPoint());
    }
    if (code == NavSetCode::kInvalid || !navName(frame.payload, name)) {
        return navResult(payload, false);
    }
    if (code == NavSetCode::kStart) {
        if (store_.find(name) == kNoSlot && store_.findFree() == kNoSlot) {
            return navResult(payload, false);
        }
        navDraft_.name = name;
        navDraft_.count = 0U;
        navDraft_.enabled = frame.payload[navset::kEnabled];
        navDraft_.warnType = frame.payload[navset::kWarn];
        navDraft_.outputs = navOutputs(frame.payload);
        return navResult(payload, true);
    }
    if (code != NavSetCode::kFinish || (navDraft_.count >= kMinPoints && navDraft_.name == name)) {
        return deferNavWrite(frame, deferred);
    }
    // 控制帧不是 0x61 查询，未命中的分支统一回失败。
    return navResult(payload, false);
}

bool FenceModule::appendNavPoint() noexcept
{
#if RTK_GNSS_ENABLED
    if (navDraft_.name[0] == '\0' || navDraft_.count == kMaxPoints) {
        return false;
    }
    const auto fix = appContext().data.gnssFix.read().fix;
    Point point{};
    if (!fix.valid || rtos::nowMs() - fix.updateMs > kFixExpiryMs ||
        !quantize(double(fix.latE9) * kE9ToDeg, double(fix.lonE9) * kE9ToDeg, point)) {
        return false;
    }
    if (navDraft_.count == 0U || navDraft_.points[navDraft_.count - 1U] != point) {
        navDraft_.points[navDraft_.count++] = point;
    }
    return true;
#else
    return false;
#endif
}

size_t FenceModule::deferNavWrite(const proto::FrameView &frame,
                                  core::DeferredHook &deferred) noexcept
{
    // LinkService 暂停本会话接收，借用解析器中的载荷至完成或取消。
    navWritePayload_ = frame.payload;
    navWriteId_ = frame.msgId;
    deferred = {
        this,
        [](void *ctx, uint32_t, core::Reply &reply) noexcept {
            // 回调与此 FenceModule 实例绑定。
            static_cast<FenceModule *>(ctx)->finishNavWrite(reply);
            return true;
        },
        [](void *ctx) noexcept {
            // 释放解析器借用。草稿与连接无关，可在重连后继续或重试。
            auto &self = *static_cast<FenceModule *>(ctx);
            self.navWritePayload_ = {};
            self.navWriteId_ = 0U;
        },
    };
    return 0U;
}

bool FenceModule::prepareNavWrite(FenceOp &op) noexcept
{
    op = {Op::kPut, Src::kBt, kNoSlot};
    if (navWriteId_ == kDetail) {
        const auto input = navImport(navWritePayload_);
        if (input.empty() || input.size() > kRecordBytes + kPointBytes) {
            return false;
        }
        const auto record = std::span{workspace_}.first(input.size());
        std::memcpy(record.data(), input.data(), input.size());
        if (!normalizeNavCoordinates(record)) {
            return false;
        }
        op.record = record;
        return true;
    }
    // 0x62 操作码已在登记延迟写之前校验。
    const auto code = static_cast<NavSetCode>(navWritePayload_[kNavSetCodeOffset]);
    if (code == NavSetCode::kFinish) {
        op.record = encodeNavDraft();
        return true;
    }
    // 按名修改/删除在写队列内寻址，前面的命令可能改名或复用槽。
    op.name = navWritePayload_.first(kNameBytes);
    if (code == NavSetCode::kPatch) {
        op.kind = Op::kPatch;
        op.enabled = navWritePayload_[navset::kEnabled];
        op.warnType = navWritePayload_[navset::kWarn];
        op.outputs = navOutputs(navWritePayload_);
    } else {
        op.kind = Op::kDel;
    }
    return true;
}

std::span<const uint8_t> FenceModule::encodeNavDraft() noexcept
{
    // 前缀和 scratch 可能重叠；apply 先校验，再用 memmove 搬到持久化记录位置。
    const auto record = std::span{workspace_}.first(kHeadBytes + navDraft_.count * kPointBytes);
    proto::ByteWriter header{record.first<kHeadBytes>()};
    header.fixedStr({navDraft_.name.data(), kNameBytes}, kNameBytes);
    header.u8(navDraft_.enabled);
    header.u8(navDraft_.outputs & 1U);
    header.u8((navDraft_.outputs >> 2U) & 1U);
    header.u8((navDraft_.outputs >> 1U) & 1U);
    header.u8(navDraft_.warnType);
    header.u8(navDraft_.count);
    header.zeros(2U);
    for (size_t i = 0U; i < navDraft_.count; ++i) {
        const auto point = navDraft_.points[i];
        const auto bytes = record.subspan(kHeadBytes + i * kPointBytes);
        writeCoordinate(bytes.first<kCoordBytes>(), double(point.lat) * kE7ToDeg);
        writeCoordinate(bytes.subspan<kCoordBytes, kCoordBytes>(), double(point.lon) * kE7ToDeg);
    }
    return record;
}

void FenceModule::finishNavWrite(core::Reply &reply) noexcept
{
    FenceResult result{};
    const auto submitted = submitWrite(nullptr, result);
    const bool ok = fw::isOk(submitted) && result.code == Code::kOk;
    if (ok && navWriteId_ == kControl && navSetCode(navWritePayload_) == NavSetCode::kFinish) {
        navDraft_.name[0] = '\0';
        navDraft_.count = 0U;
    }
    const uint8_t code = ok ? 1U : 2U;
    const std::array payload{code, code};
    if (!fw::isOk(proto::buildFrame(reply.buf, navWriteId_, proto::sender::kDevice,
                                    proto::msg_type::kSetRes, payload, reply.len))) {
        reply.len = 0U;
    }
    navWritePayload_ = {};
    navWriteId_ = 0U;
}

/**
 * @brief 先按包围盒过滤，再从 NVS 逐秒限速读取。
 * @param slot: 槽号。
 * @param point: 定点经纬度。
 * @param nowMs: 单调开机时间。
 * @retval 判定结果，限速时返回 kDeferred。
 * @note 仅 kLink，非 ISR。
 */
Inside FenceModule::locate(uint8_t slot, Point point, uint32_t nowMs) noexcept
{
    const auto &meta = store_.list()[slot];
    if (meta.count == 0U || (meta.flags & 1U) == 0U) {
        return Inside::kUnknown;
    }
    if (crossesMeridian(meta.box)) {
        return Inside::kUnsupported;
    }
    if (!meta.box.contains(point)) {
        return Inside::kOut;
    }
    if (nowMs - lastReadMs_ >= kMsPerSec) {
        readCount_ = 0U;
    }
    // 相邻读相差不足一秒时，十项跨度小于 10 秒；可用低 16 位计算差值。
    const auto lowMs = static_cast<uint16_t>(nowMs & UINT16_MAX);
    // 同上，16 位无符号差值衡量 10 秒内间隔。
    const auto deltaMs = static_cast<uint16_t>(lowMs - readTimes_[readHead_]);
    if (readCount_ == readTimes_.size() && deltaMs < kMsPerSec) {
        return Inside::kDeferred;
    }
    readTimes_[readHead_] = lowMs;
    lastReadMs_ = nowMs;
    // 环固定十项，循环下标可由 u8 表示。
    readHead_ = static_cast<uint8_t>((readHead_ + 1U) % readTimes_.size());
    if (readCount_ < readTimes_.size()) {
        ++readCount_;
    }
    const int64_t begin = esp_timer_get_time();
    std::span<uint8_t> record;
    const auto result = get(slot, record);
    const int64_t elapsed = esp_timer_get_time() - begin;
    // 单次运行期 NVS IO 远小于 u32 微秒，仍饱和防范围溢出。
    status_.maxReadUs = std::max(
        status_.maxReadUs, static_cast<uint32_t>(std::clamp<int64_t>(elapsed, 0, UINT32_MAX)));
    ++status_.reads;
    return fw::isOk(result) ? fence::locate(record.subspan(kHeadBytes), meta.count, meta.box, point)
                            : Inside::kUnknown;
}

FenceModule::Alarm FenceModule::selectAlarm(bool valid) const noexcept
{
    Alarm alarm{};
    if (!valid || !store_.readable() || !store_.profileReadable()) {
        return alarm;
    }
    const auto &profile = store_.getProfile();
    for (uint8_t i = 0U; i < kSlots; ++i) {
        const auto &entry = store_.list()[i];
        const auto warn = entry.type >> kNibbleBits;
        const auto inside = status_.slots[i];
        const auto &settings = profile.entries[entry.type & kLowNibble];
        const auto profileMask = settings.outputs();
        const auto activeOutputs = (entry.flags >> kFlagLedBit) & profileMask;
        const bool triggered = (warn == kWarnEnter && inside == Inside::kIn) ||
                               (warn == kWarnExit && inside == Inside::kOut);
        if ((entry.flags & 1U) != 0U && activeOutputs != 0U && triggered &&
            (alarm.slot == kNoSlot || warn < alarm.type)) {
            // 档案、记录标志和报警类型都已验证在 u8 范围内。
            alarm = {i, static_cast<uint8_t>(warn), static_cast<uint8_t>(activeOutputs),
                     settings.blinkMs};
        }
    }
    return alarm;
}

void FenceModule::playAlarm(const Alarm &alarm, uint32_t nowMs) noexcept
{
    const auto pattern = alarm.type == kWarnEnter ? indicator::PatternId::kFenceEnter
                                                  : indicator::PatternId::kFenceExit;
    const uint8_t mask = alarm.mask;
    const uint16_t blink = alarm.blink;
    auto result = fw::Status::kInvalidArg;
    // 掩码位与 Slot::flags 的输出位一一对应（右移 kFlagLedBit 后）：bit0 LED、bit1 马达、bit2 蜂鸣。
    constexpr uint8_t kLedBit = 1U;
    constexpr uint8_t kMotorBit = 1U << (kFlagMotorBit - kFlagLedBit);
    constexpr uint8_t kBeepBit = 1U << (kFlagBeepBit - kFlagLedBit);
    if (blink == kDefaultBlink || (mask & kLedBit) == 0U) {
        result = indicator::play(kFenceSource, pattern, mask);
    } else if (const auto *base = indicator::defaultPattern(pattern); base != nullptr) {
        auto spec =
            indicator::applyMask(*base, true, (mask & kBeepBit) != 0U, (mask & kMotorBit) != 0U);
        // 0 表示常亮；闪烁周期 100..2000 ms，奇数的额外毫秒留给熄灭段。
        spec.led.onMs = blink == 0U ? indicator::kMinPulseMs : blink / 2U;
        spec.led.offMs = blink - blink / 2U;
        result = indicator::play(kFenceSource, spec);
    }
    alarmPlaying_ = fw::isOk(result);
    if (alarmPlaying_) {
        alarmMask_ = mask;
        alarmType_ = alarm.type;
        alarmBlink_ = blink;
        alarmStartMs_ = nowMs;
    }
}

namespace {
/** @brief 构造供 Indicator 与 BtLink 共用的围栏单写快照。
 * @param store: 围栏短索引存储。 @param winner: 赢家槽号。 @param warnType: 报警类型。
 * @param activeOutputs: 有效输出掩码。 @param valid: 当前定位是否有效。
 * @retval 构造好的定长围栏快照。 @note 仅 kLink。 */
FenceAlarmSnapshot makeFenceSnapshot(const FenceStore &store, uint8_t winner, uint8_t warnType,
                                     uint8_t activeOutputs, bool valid) noexcept
{
    constexpr uint8_t kBeepBit = 1U << (kFlagBeepBit - kFlagLedBit);
    FenceAlarmSnapshot snap{};
    snap.fixValid = valid;
    if (!store.readable()) {
        return snap;
    }
    const auto &list = store.list();
    snap.hasEnabledFence = std::any_of(list.begin(), list.end(),
                                       [](const auto &entry) { return (entry.flags & 1U) != 0U; });
    if (winner >= list.size() || (list[winner].flags & 1U) == 0U) {
        return snap;
    }
    const auto &entry = list[winner];
    const auto profileIdx = static_cast<uint8_t>(entry.type & kLowNibble); // 低四位 0..15。
    snap.hasAlarm = true;
    snap.slot = winner;
    snap.warnType = warnType;
    snap.activeOutputs = activeOutputs;
    snap.audible = (activeOutputs & kBeepBit) != 0U;
    snap.sound = store.profileReadable() ? store.getProfile().entries[profileIdx].sound : 0U;
    static_assert(kNameBytes <= FenceAlarmSnapshot::kNameBytes);
    for (size_t i = 0U; i < entry.name.size() && entry.name[i] != '\0'; ++i) {
        const char ch = entry.name[i];
        snap.name[i] = (ch >= ' ' && ch <= '~') ? ch : '?';
    }
    return snap;
}
} // namespace

void FenceModule::publish(bool valid, uint32_t nowMs) noexcept
{
    const Alarm alarm = selectAlarm(valid);
    const uint8_t winner = alarm.slot;
    appContext().data.fenceAlarm.write(
        makeFenceSnapshot(store_, winner, alarm.type, alarm.mask, valid));
    if (winner == kNoSlot) {
        if (status_.alarmSlot != kNoSlot) {
            indicator::stop(kFenceSource);
        }
        alarmPlaying_ = false;
        alarmTriggerPending_ = false;
    } else if (!alarmPlaying_ || winner != status_.alarmSlot || alarm.mask != alarmMask_ ||
               alarm.type != alarmType_ || alarm.blink != alarmBlink_ ||
               nowMs - alarmStartMs_ >= kAlarmRefreshMs) {
        // 首播失败保留触发，周期刷新失败后的重试不重复计数。
        alarmTriggerPending_ |= winner != status_.alarmSlot || alarm.type != alarmType_;
        playAlarm(alarm, nowMs);
        if (alarmTriggerPending_ && alarmPlaying_) {
            alarmTriggerPending_ = false;
            const uint32_t doneMs = rtos::nowMs();
            // 单调毫秒模差在半周期内有效，负差表示定位时间略晚。
            const auto elapsed = static_cast<int32_t>(doneMs - fixMs_);
            status_.lastAlarmLatencyMs =
                elapsed > 0 ? static_cast<uint32_t>(elapsed) : 0U; // 正数范围不超过 INT32_MAX。
            status_.maxAlarmLatencyMs =
                std::max(status_.maxAlarmLatencyMs, status_.lastAlarmLatencyMs);
            const bool hasCross = (crossingMask_ & (1U << winner)) != 0U;
            // 相邻两帧与输出间隔远小于 32 s，用低 16 位有符号差避免回绕并节省静态内存。
            const auto doneLow = static_cast<uint16_t>(doneMs & UINT16_MAX);
            // 按低 16 位掩码截断后无损转 uint16_t。
            const auto fixLow = static_cast<uint16_t>(fixMs_ & UINT16_MAX);
            const uint16_t firstLow = hasCross ? crossingMs_[winner] : fixLow;
            // 半周期 32767 ms 内模差转 int16_t 可区分正向耗时与时钟略晚。
            const auto crossElapsed = static_cast<int16_t>(doneLow - firstLow);
            status_.lastCrossingLatencyMs =
                crossElapsed > 0 ? static_cast<uint32_t>(crossElapsed) : 0U;
            status_.maxCrossingLatencyMs =
                std::max(status_.maxCrossingLatencyMs, status_.lastCrossingLatencyMs);
            ++status_.alarmTriggers;
        }
    }
    status_.alarmSlot = winner;
    status_.alarmState = !valid              ? proto::alarm::kStateNoFix
                         : winner == kNoSlot ? proto::alarm::kStateNormal
                                             : proto::alarm::kStateAlert;
    if (appContext().radioMode == RadioMode::kBluetooth) {
        appContext().bt_link.setFenceState(status_.alarmState);
    } else {
        const uint8_t level = status_.alarmState == proto::alarm::kStateAlert ? 2U : 0U;
        appContext().data.alarmState.write({status_.alarmState, level, false});
    }
}

/**
 * @brief 消费定位快照，去重并更新报警。
 * @param nowMs: 执行器的单调时间，取定位后再采样。
 * @note 仅 kLink，非 ISR。
 */
void FenceModule::update(uint32_t nowMs) noexcept
{
#if RTK_GNSS_ENABLED
    const auto fix = appContext().data.gnssFix.read().fix;
    nowMs = rtos::nowMs();
    const uint32_t age = nowMs - fix.updateMs;
    const uint64_t epoch = fix.updateMs != fixMs_ ? gnssEpoch(fix.utc) : 0U;
    if (epoch != 0U && fix.updateMs != 0U && age <= kFixExpiryMs) {
        const uint64_t current = uptime();
        if (current >= age) {
            time_.setGnssEpoch(epoch, current - age);
        }
    }
    const bool fresh = fix.valid && age <= kFixExpiryMs;
    const bool newFix = fix.updateMs != fixMs_;
    const bool changedValidity = fresh == (status_.alarmState == proto::alarm::kStateNoFix);
    const bool refreshAlarm = status_.alarmSlot != kNoSlot &&
                              (!alarmPlaying_ || nowMs - alarmStartMs_ >= kAlarmRefreshMs);
    if (!newFix && !dirty_ && !changedValidity && !refreshAlarm) {
        return;
    }
    dirty_ = false;
    Point point{};
    const bool valid =
        fresh && quantize(double(fix.latE9) * kE9ToDeg, double(fix.lonE9) * kE9ToDeg, point);
    if (!valid) {
        status_.slots.fill(Inside::kUnknown);
        previous_.fill(Inside::kUnknown);
        crossingMs_.fill(0U);
        crossingMask_ = 0U;
    } else if (newFix) {
        evaluateSlots(point, fix.updateMs, nowMs, age);
    }
    fixMs_ = fix.updateMs;
    publish(valid, nowMs);
#else
    publish(false, nowMs);
#endif
}

void FenceModule::evaluateSlots(Point point, uint32_t fixUpdateMs, uint32_t nowMs,
                                uint32_t age) noexcept
{
    for (size_t n = 0; n < kSlots; ++n) {
        // 轮换首槽，读限额不足时不让后槽永久饥饿。
        const auto i = static_cast<uint8_t>((nextSlot_ + n) % kSlots);
        const auto here = locate(i, point, nowMs);
        if (here == Inside::kDeferred) {
            continue;
        }
        const auto prior = status_.slots[i];
        const auto slotBit = static_cast<uint16_t>(1U << i); // 槽号 0..9，左移无损。
        if (here == prior || here == Inside::kUnknown || here == Inside::kUnsupported) {
            crossingMs_[i] = 0U;
            crossingMask_ = static_cast<uint16_t>(crossingMask_ & ~slotBit); // 清除单槽位无损。
        } else if (here != previous_[i]) {
            // 首次越界定位帧低 16 位毫秒；连续第二帧确认后保留该起点用于端到端时延统计。
            crossingMs_[i] = static_cast<uint16_t>(fixUpdateMs & UINT16_MAX);
            crossingMask_ = static_cast<uint16_t>(crossingMask_ | slotBit); // 置单槽位无损。
        }
        settle(status_.slots[i], previous_[i], here);
        const auto settled = status_.slots[i];
        if ((prior == Inside::kIn && settled == Inside::kOut) ||
            (prior == Inside::kOut && settled == Inside::kIn)) {
            const auto now = uptime();
            boundary(i, settled == Inside::kIn, point, time_.stamp(now >= age ? now - age : now));
        }
    }
    // 槽位总数 kSlots 在 uint8_t 范围内，取模结果安全。
    nextSlot_ = static_cast<uint8_t>((nextSlot_ + 1U) % kSlots);
}

void FenceModule::poll(uint32_t nowMs) noexcept
{
    drain();
    serveMqtt(nowMs);
    update(nowMs);
    publishMqttSnapshot();
}
} // namespace app
