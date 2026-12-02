// kLink 上的本地围栏执行、NVS 桥接、定位判定和指示器。
// 初始化可开 NVS 句柄；运行期只在 kLink 使用持久化后端，非 ISR。
#include "modules/fence/FenceModule.hpp"

#include <algorithm>
#include <array>
#include "app/PowerRequests.hpp"

#include "AppContext.hpp"
#include "NvsStore.h"
#include "def/IndicatorDef.hpp"
#include "esp_timer.h"
#include "fw/Log.hpp"
#include "modules/fence/FenceWire.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "proto/AlarmCodec.hpp"
#include "rtos/EspStatus.hpp"

namespace app {
namespace {
using namespace fence;

constexpr uint16_t kList = 0x60U;
constexpr uint16_t kDetail = 0x61U;
constexpr uint16_t kDelete = 0x62U;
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
    return rtos::fromEspErr(error);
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
/** @brief 将 GNSS UTC 转为 Unix 毫秒，日期未知时为 0。 @param utc: UTC 字段。 @retval 时间戳。 */
uint64_t gnssEpoch(const gnss::UtcTime &utc) noexcept
{
    if (utc.year < 2000U || utc.year > 2099U || utc.month == 0U || utc.month > 12U ||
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
    const power::SettingAdmission admitted;
    if (!admitted.admitted()) {
        return fw::Status::kBusy;
    }
    struct Args {
        const FenceOp &op;
        FenceResult &out;
    } args{op, out};
    return access(
        [](FenceModule &self, void *user) noexcept {
            // 回调与 Args 在同步 access 中成对绑定。
            const auto &a = *static_cast<Args *>(user);
            const store::WriteGuard guard;
            if (!guard.active()) {
                a.out = {Code::kBusy, a.op.slot};
                return;
            }
            a.out = self.store_.apply(a.op, self.scratch(), self.time_.stamp(uptime()));
            if (a.out.code == Code::kIo) {
                FW_LOGE(fw::TraceCat::kSys, "fence persistence failed slot=%u",
                        static_cast<unsigned>(a.out.slot));
                if (a.out.slot < kSlots && self.store_.list()[a.out.slot].count == 0U) {
                    self.status_.slots[a.out.slot] = {};
                    self.previous_[a.out.slot] = {};
                    self.dirty_ = true;
                }
            }
            if (a.out.code == Code::kOk) {
                self.dirty_ = true;
            }
            if (a.out.code == Code::kOk && a.op.kind != Op::kProfile) {
                self.status_.slots[a.out.slot] = {};
                self.previous_[a.out.slot] = {};
                if (a.out.selfCrossing) {
                    FW_LOGW(fw::TraceCat::kSys, "fence self intersection slot=%u",
                            unsigned(a.out.slot));
                }
            }
        },
        &args);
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
    if (frame.type == proto::msg_type::kSet &&
        (frame.msgId == kDetail ||
         (frame.msgId == kDelete && navName(frame.payload, true, name))) &&
        navWriteId_ == 0U) {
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
                // 断连或无法登记时释放借用，由同一个 kLink 任务执行。
                auto &self = *static_cast<FenceModule *>(ctx);
                self.navWritePayload_ = {};
                self.navWriteId_ = 0U;
            },
        };
        return 0U;
    }
    if (frame.msgId != kDetail || frame.type != proto::msg_type::kQuery ||
        !navName(frame.payload, false, name)) {
        return navResult(payload, false);
    }
    std::span<uint8_t> record;
    return fw::isOk(get(store_.find(name), record)) ? navDetail(record, payload)
                                                    : navResult(payload, false);
}

void FenceModule::finishNavWrite(core::Reply &reply) noexcept
{
    FenceOp operation{Op::kPut, Src::kBt, kNoSlot};
    if (navWriteId_ == kDelete) {
        // 查名与擦除同一队列操作执行，前面的命令可能改名或复用槽。
        operation = {Op::kDel, Src::kBt, kNoSlot};
        operation.name = navWritePayload_.first(kNameBytes);
    } else {
        operation.record = navImport(navWritePayload_);
    }
    FenceResult result{};
    const auto submitted = submit(operation, result);
    const uint8_t code = fw::isOk(submitted) && result.code == Code::kOk ? 1U : 2U;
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
    const auto profile = store_.getProfile();
    if (valid) {
        for (uint8_t i = 0U; i < kSlots; ++i) {
            const auto &entry = store_.list()[i];
            const auto warn = entry.type >> 4U;
            const auto inside = status_.slots[i];
            const auto profileMask = profile.outputs[entry.type & 0x0fU];
            const auto activeOutputs = (entry.flags >> 1U) & profileMask;
            if ((entry.flags & 1U) != 0U && profileMask != 0U &&
                ((warn == 1U && inside == Inside::kIn) || (warn == 2U && inside == Inside::kOut)) &&
                (winner == kNoSlot || warn < winnerType)) {
                winner = i;
                // 档案、记录标志和报警类型都已验证在 u8 范围内。
                winnerType = static_cast<uint8_t>(warn);
                mask = static_cast<uint8_t>(activeOutputs);
            }
        }
    }
    if (winner == kNoSlot) {
        if (status_.alarmSlot != kNoSlot) {
            indicator::stop(kFenceSource);
        }
        alarmPlaying_ = false;
    } else if (!alarmPlaying_ || winner != status_.alarmSlot || mask != alarmMask_ ||
               winnerType != alarmType_ || nowMs - alarmStartMs_ >= kAlarmRefreshMs) {
        const auto result = indicator::play(kFenceSource,
                                            winnerType == 1U ? indicator::PatternId::kFenceEnter
                                                             : indicator::PatternId::kFenceExit,
                                            mask);
        alarmPlaying_ = fw::isOk(result);
        if (alarmPlaying_) {
            alarmMask_ = mask;
            alarmType_ = winnerType;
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
                settle(status_.slots[i], previous_[i], here);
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
    update(nowMs);
}
} // namespace app
