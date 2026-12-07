// kLink 上的本地围栏执行、NVS 桥接、定位判定和指示器。
// 初始化可开 NVS 句柄；运行期只在 kLink 使用持久化后端，非 ISR。
#include "modules/fence/FenceModule.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include "app/PowerRequests.hpp"

#include "AppContext.hpp"
#include "NvsStore.h"
#include "def/IndicatorDef.hpp"
#include "esp_timer.h"
#include "fw/Log.hpp"
#include "modules/ca/CaStore.hpp"
#include "modules/fence/FenceWire.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "proto/AlarmCodec.hpp"
#include "proto/Bytes.hpp"
#include "rtos/EspStatus.hpp"

namespace app {
namespace {
using namespace fence;

constexpr uint16_t kList = 0x60U;
constexpr uint16_t kDetail = 0x61U;
constexpr uint16_t kControl = 0x62U;
#if RTK_GNSS_ENABLED
constexpr uint32_t kFixExpiryMs = 2000U;
#endif
constexpr uint32_t kAlarmRefreshMs = 25000U;
constexpr auto kFenceSource = indicator::Source::kFenceFirst;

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

/** @brief 写入或擦除并提交一个键。 @param key: 短键名。 @param data: 写入内容，空表示擦除。 @retval IO 结果。 */
fw::Status mutate(const char *key, std::span<const uint8_t> data) noexcept
{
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
    return error == ESP_ERR_NVS_NOT_FOUND ? fw::Status::kNotFound : rtos::fromEspErr(error);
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

/** @brief 读取单调时钟。 @retval 时间戳，单位为毫秒。 */
uint64_t uptime() noexcept
{
    // esp_timer_get_time 返回非负开机微秒。
    return static_cast<uint64_t>(esp_timer_get_time()) / 1000U;
}

#if RTK_GNSS_ENABLED
/** @brief 将 GNSS UTC 转为 Unix 毫秒，日期未知或冷启动默认年份（2080）时为 0。 @param utc: UTC 字段。 @retval 时间戳。 */
uint64_t gnssEpoch(const gnss::UtcTime &utc) noexcept
{
    if (utc.year < 2024U || utc.year >= 2080U || utc.month == 0U || utc.month > 12U ||
        utc.day == 0U || utc.day > 31U || utc.hour > 23U || utc.minute > 59U || utc.ms >= 60000U) {
        return 0U;
    }
    constexpr std::array<uint8_t, 12> kDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const uint32_t month = utc.month - 1U;
    const bool leap = utc.year % 4U == 0U;
    if (utc.day > kDays[month] + (month == 1U && leap ? 1U : 0U)) {
        return 0U;
    }
    // 1970–2099 的闰年不含被排除的世纪年份。
    uint64_t days = 365U * (utc.year - 1970U) + (utc.year - 1969U) / 4U + utc.day - 1U;
    for (size_t i = 0; i < month; ++i) {
        days += kDays[i] + (i == 1U && leap ? 1U : 0U);
    }
    return (days * 24U + utc.hour) * 3600000U + utc.minute * 60000U + utc.ms;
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
    taskENTER_CRITICAL(&queueMux_);
    const auto found = std::find(queue_.begin(), queue_.end(), nullptr);
    const bool available = found != queue_.end();
    if (available) {
        *found = &request;
    }
    taskEXIT_CRITICAL(&queueMux_);
    if (!available) {
        return fw::Status::kBusy;
    }
    if (xTaskGetCurrentTaskHandle() == owner) {
        // Web 和 Nav 在 kLink 上保留入队顺序，直接完成队列中的请求。
        drain();
    } else {
        const auto expiry = rtos::nowMs();
        while (!request.done.load(std::memory_order_acquire)) {
            if (rtos::nowMs() - expiry > 2000U) {
                taskENTER_CRITICAL(&queueMux_);
                const auto queued = std::find(queue_.begin(), queue_.end(), &request);
                const bool cancelled = queued != queue_.end();
                if (cancelled) {
                    std::move(queued + 1, queue_.end(), queued);
                    queue_.back() = nullptr;
                }
                taskEXIT_CRITICAL(&queueMux_);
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
        taskENTER_CRITICAL(&queueMux_);
        auto *request = queue_.front();
        if (request != nullptr) {
            std::move(queue_.begin() + 1, queue_.end(), queue_.begin());
            queue_.back() = nullptr;
        }
        taskEXIT_CRITICAL(&queueMux_);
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
        FenceResult &out;
    } args{op, out};
    return access(
        [](FenceModule &self, void *user) noexcept {
            // 回调与 Args 在同步 access 中成对绑定。
            const auto &a = *static_cast<Args *>(user);
            const uint8_t slot = a.op != nullptr ? a.op->slot : kNoSlot;
            const store::WriteGuard guard;
            if (!guard.active()) {
                a.out = {Code::kBusy, slot};
                return;
            }
            if (a.op == nullptr && !self.prepareNavWrite(self.navOperation_)) {
                a.out = {Code::kInvalid, kNoSlot};
                return;
            }
            const auto &operation = a.op != nullptr ? *a.op : self.navOperation_;
            const auto kind = operation.kind;
            a.out = self.store_.apply(operation, self.scratch(), self.time_.stamp(uptime()));
            if (a.op == nullptr) {
                self.navOperation_.record = {};
                self.navOperation_.name = {};
            }
            if (a.out.code == Code::kIo) {
                FW_LOGE(fw::TraceCat::kSys, "fence persistence failed slot=%u",
                        static_cast<unsigned>(a.out.slot));
                if (a.out.slot < kSlots && self.store_.list()[a.out.slot].count == 0U) {
                    self.status_.slots[a.out.slot] = {};
                    self.previous_[a.out.slot] = {};
                    self.dirty_ = true;
                }
            }
            if (a.out.code != Code::kOk) {
                return;
            }
            self.dirty_ = true;
            if (kind != Op::kProfile) {
                self.changed(a.out, operation.src, false);
                self.status_.slots[a.out.slot] = {};
                self.previous_[a.out.slot] = {};
                if (a.out.selfCrossing) {
                    FW_LOGW(fw::TraceCat::kSys, "fence self intersection slot=%u",
                            unsigned(a.out.slot));
                }
            }
            self.publishMqttSnapshot();
        },
        &args);
}

fence::Stamp FenceModule::setHostTime(uint64_t epochMs) noexcept
{
    const auto now = uptime();
    time_.setHostEpoch(epochMs, now);
    publishMqttSnapshot();
    return time_.stamp(now);
}

bool FenceModule::MqttMailbox::push(const mqtt::Event &event) noexcept
{
    if (!online || count >= events.size()) {
        return false;
    }
    events[(head + count) % events.size()] = event;
    ++count;
    return true;
}

void FenceModule::MqttMailbox::pop() noexcept
{
    head = static_cast<uint8_t>((head + 1U) % events.size()); // 环只有四项。
    --count;
}

mqtt::FencePort FenceModule::mqttPort(void (*wakeNet)() noexcept) noexcept
{
    wakeNet_ = wakeNet;
    return {this, &postMqtt, &connectMqtt, &disconnectMqtt, &ackMqtt, &snapshotMqtt};
}

std::optional<uint32_t> FenceModule::publishedSetVersion() noexcept
{
    taskENTER_CRITICAL(&queueMux_);
    const auto version = mqtt_.setVer;
    const bool readable = mqtt_.versionReadable;
    taskEXIT_CRITICAL(&queueMux_);
    return readable ? std::optional{version} : std::nullopt;
}

bool FenceModule::postMqtt(void *ctx, mqtt::Exchange &req) noexcept
{
    // 所有 MQTT 回调由 mqttPort 绑定到本 FenceModule 实例。
    auto &self = *static_cast<FenceModule *>(ctx);
    const auto owner = self.owner_.load(std::memory_order_acquire);
    if (owner == nullptr) {
        return false;
    }
    taskENTER_CRITICAL(&self.queueMux_);
    const bool free = self.mqtt_.pending == nullptr;
    if (free) {
        self.mqtt_.pending = &req;
        self.mqtt_.queuedSession = self.mqtt_.session;
    }
    taskEXIT_CRITICAL(&self.queueMux_);
    if (free) {
        static_cast<void>(xTaskNotifyGive(owner));
    }
    return free;
}

void FenceModule::connectMqtt(void *ctx) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&self.queueMux_);
    auto &mail = self.mqtt_;
    mail.online = true;
    if (mail.changed.kind != mqtt::EventKind::kNone && mail.push(mail.changed)) {
        mail.changed.kind = mqtt::EventKind::kNone;
    }
    taskEXIT_CRITICAL(&self.queueMux_);
}

void FenceModule::disconnectMqtt(void *ctx) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&self.queueMux_);
    auto &mail = self.mqtt_;
    ++mail.session;
    mail.online = false;
    while (mail.count != 0U) {
        const auto &event = mail.events[mail.head];
        if (event.kind == mqtt::EventKind::kChanged &&
            (mail.changed.kind == mqtt::EventKind::kNone || event.setVer > mail.changed.setVer)) {
            mail.changed = event;
        }
        mail.pop();
    }
    taskEXIT_CRITICAL(&self.queueMux_);
}

void FenceModule::ackMqtt(void *ctx, uint32_t ver) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&self.queueMux_);
    auto &mail = self.mqtt_;
    if (mail.count != 0U && mail.events[mail.head].kind == mqtt::EventKind::kChanged &&
        mail.events[mail.head].setVer == ver) {
        mail.pop();
    }
    if (mail.changed.setVer == ver) {
        mail.changed.kind = mqtt::EventKind::kNone;
    }
    taskEXIT_CRITICAL(&self.queueMux_);
}

void FenceModule::snapshotMqtt(void *ctx, mqtt::DeviceState &device, Stamp &stamp,
                               mqtt::Event *event) noexcept
{
    auto &self = *static_cast<FenceModule *>(ctx);
    taskENTER_CRITICAL(&self.queueMux_);
    auto &mail = self.mqtt_;
    device.setVer = mail.setVer;
    device.profileRev = mail.profileRev;
    stamp = mail.stamp;
    if (event != nullptr) {
        if (mail.count == 0U) {
            *event = mail.changed;
        } else {
            *event = mail.events[mail.head];
            if (event->kind != mqtt::EventKind::kChanged) {
                mail.pop();
            }
        }
    }
    taskEXIT_CRITICAL(&self.queueMux_);
}

void FenceModule::publishMqttSnapshot() noexcept
{
    const auto stamp = time_.stamp(uptime());
    const bool readable = store_.slotsReadable();
    taskENTER_CRITICAL(&queueMux_);
    mqtt_.stamp = stamp;
    mqtt_.setVer = store_.setVer();
    mqtt_.profileRev = store_.getProfile().rev;
    mqtt_.versionReadable = readable;
    taskEXIT_CRITICAL(&queueMux_);
    constexpr uint64_t kMillisPerSecond = 1000U;
    // uint64_t 毫秒除以 1000 后必定可用 int64_t 表示秒。
    ca::setTime(stamp.source == TimeSource::kUptime
                    ? ca::Epoch{}
                    : ca::Epoch{static_cast<int64_t>(stamp.ms / kMillisPerSecond)});
}

void FenceModule::changed(FenceResult result, Src source, bool batch) noexcept
{
    const auto stamp = time_.stamp(uptime());
    taskENTER_CRITICAL(&queueMux_);
    const mqtt::Event event{.stamp = stamp,
                            .ver = result.ver,
                            .setVer = result.setVer,
                            .slot = batch ? kNoSlot : result.slot,
                            .source = source,
                            .kind = mqtt::EventKind::kChanged};
    if (mqtt_.changed.kind != mqtt::EventKind::kNone || !mqtt_.push(event)) {
        mqtt_.changed = event;
    }
    mqtt_.setVer = result.setVer;
    taskEXIT_CRITICAL(&queueMux_);
}

void FenceModule::boundary(uint8_t slot, bool enter, Point point, Stamp stamp) noexcept
{
    const auto &entry = store_.list()[slot];
    const auto type = static_cast<uint8_t>(entry.type & 0x0fU); // 索引低半字节是档案类型。
    const auto warn = entry.type >> 4U;
    const auto &profile = store_.getProfile().entries[type];
    const bool alarm = profile.mode != 0U && (entry.flags & 1U) != 0U &&
                       ((enter && warn == 1U) || (!enter && warn == 2U));
    taskENTER_CRITICAL(&queueMux_);
    const bool accepted = mqtt_.push({.stamp = stamp,
                                      .position = point,
                                      .ver = entry.ver,
                                      .slot = slot,
                                      .type = type,
                                      .kind = mqtt::EventKind::kAlarm,
                                      .enter = enter,
                                      .alarm = alarm});
    // 已满时丢弃报警事件，保留覆盖后的围栏变更版本供重连对账。
    static_cast<void>(accepted);
    taskEXIT_CRITICAL(&queueMux_);
}

void FenceModule::serveMqtt(uint32_t nowMs) noexcept
{
    // 掉线与投递用同一临界区排序，NVS 操作全部在解锁后进行。
    taskENTER_CRITICAL(&queueMux_);
    auto *request = mqtt_.pending;
    mqtt_.pending = nullptr;
    const auto session = mqtt_.session;
    const bool oldRequest = mqtt_.queuedSession != session;
    taskEXIT_CRITICAL(&queueMux_);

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
        const auto now = uptime();
        const auto result = mqtt::execute(*request, store_, workspace_, nowMs, time_.stamp(now));
        if (request->timePresent &&
            (r.code == 0U || r.code == 5U || r.code == 6U || r.code >= 8U)) {
            // 32 位接收时刻只用于求有界时差，UTC 偏移基于完整开机时钟。
            const uint32_t age = nowMs - request->receivedMs;
            if (now >= age) {
                time_.setServerEpoch(request->epoch, now - age);
            }
        }
        if (result.code == Code::kOk) {
            if (r.op == mqtt::Op::kCommit && result.changed != 0U) {
                for (size_t i = 0U; i < kSlots; ++i) {
                    if ((result.changed & (1U << i)) != 0U) {
                        status_.slots[i] = {};
                        previous_[i] = {};
                    }
                }
                changed(result, Src::kMqtt, true);
                dirty_ = true;
            } else if (r.op == mqtt::Op::kPatch || r.op == mqtt::Op::kDel ||
                       (r.op == mqtt::Op::kPut && request->txn == 0U)) {
                status_.slots[result.slot] = {};
                previous_[result.slot] = {};
                changed(result, Src::kMqtt, false);
                dirty_ = true;
            } else if (r.op == mqtt::Op::kProfileSet) {
                dirty_ = true;
            }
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
    publishMqttSnapshot();
    request->done.store(true, std::memory_order_release);
    if (wakeNet_ != nullptr) {
        wakeNet_();
    }
}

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
    std::array<char, kNameBytes> name{};
    if (frame.type == proto::msg_type::kSet && navWriteId_ == 0U) {
        if (frame.msgId == kDetail) {
            return deferNavWrite(frame, deferred);
        }
        if (frame.msgId == kControl) {
            const auto code = navSetCode(frame.payload);
            if (code == NavSetCode::kPoint) {
                // 旧客户端可省略名称，但名称域的 16 字节必须全零。
                const bool unnamed = std::ranges::all_of(frame.payload.first<kNameBytes>(),
                                                         [](uint8_t byte) { return byte == 0U; });
                const bool matches =
                    unnamed || (navName(frame.payload, name) && name == navDraft_.name);
                return navResult(payload, matches && appendNavPoint());
            }
            if (code != NavSetCode::kInvalid && navName(frame.payload, name)) {
                if (code == NavSetCode::kStart) {
                    if (store_.find(name) == kNoSlot && store_.findFree() == kNoSlot) {
                        return navResult(payload, false);
                    }
                    navDraft_.name = name;
                    navDraft_.count = 0U;
                    navDraft_.enabled = frame.payload[16];
                    navDraft_.warnType = frame.payload[18];
                    navDraft_.outputs = navOutputs(frame.payload);
                    return navResult(payload, true);
                }
                if (code != NavSetCode::kFinish ||
                    (navDraft_.count >= 3U && navDraft_.name == name)) {
                    return deferNavWrite(frame, deferred);
                }
            }
        }
    }
    if (frame.msgId != kDetail || frame.type != proto::msg_type::kQuery ||
        !navName(frame.payload, name)) {
        return navResult(payload, false);
    }
    std::span<uint8_t> record;
    return fw::isOk(get(store_.find(name), record)) ? navDetail(record, payload)
                                                    : navResult(payload, false);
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
        !quantize(double(fix.latE9) * 1e-9, double(fix.lonE9) * 1e-9, point)) {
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
        auto record = std::span{workspace_}.first(input.size());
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
        op.enabled = navWritePayload_[16];
        op.warnType = navWritePayload_[18];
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
        auto bytes = record.subspan(kHeadBytes + i * kPointBytes);
        writeCoordinate(bytes.first<8>(), double(point.lat) * 1e-7);
        writeCoordinate(bytes.subspan<8, 8>(), double(point.lon) * 1e-7);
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
    if (nowMs - lastReadMs_ >= 1000U) {
        readCount_ = 0U;
    }
    // 相邻读相差不足一秒时，十项跨度小于 10 秒；可用低 16 位计算差值。
    const auto lowMs = static_cast<uint16_t>(nowMs & UINT16_MAX);
    if (readCount_ == readTimes_.size() &&
        static_cast<uint16_t>(lowMs - readTimes_[readHead_]) < 1000U) {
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

void FenceModule::publish(bool valid, uint32_t nowMs) noexcept
{
    uint8_t winner{kNoSlot};
    uint8_t winnerType{};
    uint8_t mask{};
    const auto &profile = store_.getProfile();
    uint16_t blink = kDefaultBlink;
    if (valid && store_.readable() && store_.profileReadable()) {
        for (uint8_t i = 0U; i < kSlots; ++i) {
            const auto &entry = store_.list()[i];
            const auto warn = entry.type >> 4U;
            const auto inside = status_.slots[i];
            const auto &settings = profile.entries[entry.type & 0x0fU];
            const auto profileMask = settings.outputs();
            const auto activeOutputs = (entry.flags >> 1U) & profileMask;
            if ((entry.flags & 1U) != 0U && profileMask != 0U &&
                ((warn == 1U && inside == Inside::kIn) || (warn == 2U && inside == Inside::kOut)) &&
                (winner == kNoSlot || warn < winnerType)) {
                winner = i;
                // 档案、记录标志和报警类型都已验证在 u8 范围内。
                winnerType = static_cast<uint8_t>(warn);
                mask = static_cast<uint8_t>(activeOutputs);
                blink = settings.blinkMs;
            }
        }
    }
    if (winner == kNoSlot) {
        if (status_.alarmSlot != kNoSlot) {
            indicator::stop(kFenceSource);
        }
        alarmPlaying_ = false;
    } else if (!alarmPlaying_ || winner != status_.alarmSlot || mask != alarmMask_ ||
               winnerType != alarmType_ || blink != alarmBlink_ ||
               nowMs - alarmStartMs_ >= kAlarmRefreshMs) {
        const auto pattern =
            winnerType == 1U ? indicator::PatternId::kFenceEnter : indicator::PatternId::kFenceExit;
        auto result = fw::Status::kInvalidArg;
        if (blink == kDefaultBlink || (mask & 1U) == 0U) {
            result = indicator::play(kFenceSource, pattern, mask);
        } else if (const auto *base = indicator::defaultPattern(pattern); base != nullptr) {
            auto spec = indicator::applyMask(*base, true, (mask & 4U) != 0U, (mask & 2U) != 0U);
            // 0 表示常亮；闪烁周期 100..2000 ms，奇数的额外毫秒留给熄灭段。
            spec.led.onMs = blink == 0U ? indicator::kMinPulseMs : blink / 2U;
            spec.led.offMs = blink - blink / 2U;
            result = indicator::play(kFenceSource, spec);
        }
        alarmPlaying_ = fw::isOk(result);
        if (alarmPlaying_) {
            alarmMask_ = mask;
            alarmType_ = winnerType;
            alarmBlink_ = blink;
            alarmStartMs_ = nowMs;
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
    const bool valid = fresh && quantize(double(fix.latE9) * 1e-9, double(fix.lonE9) * 1e-9, point);
    if (!valid) {
        status_.slots.fill(Inside::kUnknown);
        previous_.fill(Inside::kUnknown);
    } else if (newFix) {
        for (size_t n = 0; n < kSlots; ++n) {
            // 轮换首槽，读限额不足时不让后槽永久饥饿。
            const auto i = static_cast<uint8_t>((nextSlot_ + n) % kSlots);
            const auto here = locate(i, point, nowMs);
            if (here != Inside::kDeferred) {
                const auto prior = status_.slots[i];
                settle(status_.slots[i], previous_[i], here);
                const auto settled = status_.slots[i];
                if ((prior == Inside::kIn && settled == Inside::kOut) ||
                    (prior == Inside::kOut && settled == Inside::kIn)) {
                    const auto now = uptime();
                    boundary(i, settled == Inside::kIn, point,
                             time_.stamp(now >= age ? now - age : now));
                }
            }
        }
        nextSlot_ = static_cast<uint8_t>((nextSlot_ + 1U) % kSlots);
    }
    fixMs_ = fix.updateMs;
    publish(valid, nowMs);
#else
    publish(false, nowMs);
#endif
}

void FenceModule::poll(uint32_t nowMs) noexcept
{
    drain();
    serveMqtt(nowMs);
    update(nowMs);
    publishMqttSnapshot();
}
} // namespace app
