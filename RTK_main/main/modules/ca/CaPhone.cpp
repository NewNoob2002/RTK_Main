// 蓝牙 0x34 适配。kLink 仅收片和查询摘要，证书工作任务负责校验和 Flash。
// 堆档位：第 3 档。END/DELETE 使用单次工作任务，栈和 TCB 自删除后由 Idle 回收。
#include "modules/ca/CaPhone.hpp"

#if defined(ESP_PLATFORM)
#include "modules/ca/CaDiag.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

#include "proto/Bytes.hpp"
#include "rtos/CriticalSection.hpp"

namespace app::ca {
namespace {
enum class Command : uint8_t { kInfo, kBegin, kData, kEnd, kDelete };
enum class Phase : uint8_t { kIdle, kQueued, kRunning, kDone, kCancelled, kAbandoned };
constexpr size_t kMaxFragment = 512;
constexpr size_t kInfoReplyBytes = 105;
constexpr size_t kEndReplyBytes = 1U + Hash{}.size();

struct Work {
    Command command{};
    Target target{};
    uint32_t crc{};
};

constinit uint32_t s_phone_crc{}; // 仅 kLink，引用 BEGIN 的 CRC32。
constinit portMUX_TYPE s_work_mux = portMUX_INITIALIZER_UNLOCKED;
constinit Phase s_phase{};
constinit Work s_work{};
constinit Hash s_hash{};
constinit Result s_result{};

#if defined(ESP_PLATFORM)
constexpr size_t kWorkerStackBytes = 4096U;

/** @brief 执行一次证书作业后自删除。 @param arg: 未使用。 @note core 0 非实时任务。 */
void worker(void *) noexcept
{
    servicePhoneWork();
#if defined(RTK_CA_DIAG)
    diag::noteStack(diag::s_samples.workerStackFree); // 自删除前的栈高水位
#endif
    vTaskDelete(nullptr);
}
#endif

/** @brief 组装 0x34 帧。 @param type: 应答类型。 @param bytes: 载荷。
 * @param[out] reply: 应答。 @retval 路由结果。 @note 仅 kLink。 */
core::DispatchResult frameReply(uint8_t type, std::span<const uint8_t> bytes,
                                core::Reply &reply) noexcept
{
    return fw::isOk(proto::buildFrame(reply.buf, kPhoneCaId, proto::sender::kDevice, type, bytes,
                                      reply.len))
               ? core::DispatchResult::kReply
               : core::DispatchResult::kNoReply;
}

/** @brief 生成无附加数据应答。 @param type: 应答类型。 @param result: 操作结果。
 * @param[out] reply: 应答。 @retval 路由结果。 @note 仅 kLink。 */
core::DispatchResult codeReply(uint8_t type, Result result, core::Reply &reply) noexcept
{
    const std::array bytes{static_cast<uint8_t>(result)};
    return frameReply(type, bytes, reply);
}

/** @brief 生成摘要应答。 @param target: CA 目标。 @param[out] reply: 应答。
 * @retval 路由结果。 @note 仅 kLink。 */
core::DispatchResult infoReply(Target target, core::Reply &reply) noexcept
{
    Info meta{};
    const auto result = info(target, time(), meta);
    constexpr auto kType = proto::msg_type::kQueryRes;
    if (result != Result::kOk) {
        return codeReply(kType, result, reply);
    }
    const Date date = meta.size == 0U ? Date{} : dateOf(meta.notAfter);
    const std::string_view cn{meta.cn.data()};
    std::array<uint8_t, kInfoReplyBytes> bytes{};
    proto::ByteWriter out{bytes};
    out.u8(static_cast<uint8_t>(result));
    out.u8(static_cast<uint8_t>(meta.state));
    out.u16(meta.size);
    out.bytes(meta.hash);
    out.u16(date.year);
    out.u8(date.month);
    out.u8(date.day);
    // CN 缓冲最多 64 个 UTF-8 字节。
    out.u8(static_cast<uint8_t>(cn.size()));
    out.fixedStr(cn, cn.size());
    return frameReply(kType, out.written(), reply);
}

/** @brief 轮询后台作业。 @param[out] reply: 应答。 @retval 作业已完成。 @note 仅 kLink。 */
bool poll(void *, uint32_t, core::Reply &reply) noexcept
{
    std::array<uint8_t, kEndReplyBytes> bytes{};
    proto::ByteWriter out{bytes};
    {
        const rtos::CriticalSection lock{s_work_mux};
        if (s_phase != Phase::kDone) {
            return false;
        }
        out.u8(static_cast<uint8_t>(s_result));
        if (s_result == Result::kOk && s_work.command == Command::kEnd) {
            out.bytes(s_hash);
        }
        s_phase = Phase::kIdle;
    }
    static_cast<void>(frameReply(proto::msg_type::kSetRes, out.written(), reply));
    return true;
}

/** @brief 会话或延迟回复失效。 @note 仅 kLink；已开始的原子写完成后回收。 */
void abandon(void *) noexcept
{
    bool cancelUpload{};
    {
        const rtos::CriticalSection lock{s_work_mux};
        if (s_phase == Phase::kQueued) {
            cancelUpload = s_work.command == Command::kEnd;
            s_phase = Phase::kCancelled; // 旧任务须先消费取消状态，不能执行下一个会话的请求。
        } else if (s_phase == Phase::kRunning) {
            s_phase = Phase::kAbandoned;
        } else if (s_phase == Phase::kDone) {
            s_phase = Phase::kIdle;
        }
    }
    if (cancelUpload) {
        cancel(Owner::kPhone, true);
    }
}

/** @brief 投递 END 或 DELETE。 @param work: 后台作业。 @param nowMs: 单调毫秒。
 * @param[out] reply: 等待钩子或错误应答。 @retval 路由结果。 @note 仅 kLink。 */
core::DispatchResult startWork(Work work, uint32_t nowMs, core::Reply &reply) noexcept
{
    bool busy{};
    {
        const rtos::CriticalSection lock{s_work_mux};
        busy = s_phase != Phase::kIdle;
    }
    if (busy) {
        return codeReply(proto::msg_type::kSetRes, Result::kBusy, reply);
    }
    if (work.command == Command::kEnd) {
        const auto result = seal(Owner::kPhone, nowMs);
        if (result != Result::kOk) {
            return codeReply(proto::msg_type::kSetRes, result, reply);
        }
    }
    {
        // 只有 kLink 能将空邮箱置为待执行，封口时无需同时持有两把锁。
        const rtos::CriticalSection lock{s_work_mux};
        s_work = work;
        s_phase = Phase::kQueued;
    }
#if defined(ESP_PLATFORM)
    // 栈和 TCB 只在配置命令期间分配，创建任务时不持有 s_work_mux。
    constexpr BaseType_t kWorkerCore = 0;
    constexpr UBaseType_t kWorkerPriority = tskIDLE_PRIORITY + 1U;
    if (xTaskCreatePinnedToCore(&worker, "ca", kWorkerStackBytes, nullptr, kWorkerPriority, nullptr,
                                kWorkerCore) != pdPASS) {
        {
            const rtos::CriticalSection lock{s_work_mux};
            s_phase = Phase::kIdle;
        }
        if (work.command == Command::kEnd) {
            cancel(Owner::kPhone, true);
        }
        return codeReply(proto::msg_type::kSetRes, Result::kStorage, reply);
    }
#endif
    reply.deferred = {nullptr, &poll, &abandon, true};
    return core::DispatchResult::kDeferred;
}

/** @brief 收取上传声明。 @param reader: BEGIN 参数。 @param nowMs: 单调毫秒。
 * @retval 事务结果。 @note 仅 kLink。 */
Result beginPhone(proto::ByteReader &reader, uint32_t nowMs) noexcept
{
    // 协议字节转目标枚举，begin 验证合法值后才访问存储。
    const auto target = static_cast<Target>(reader.u8());
    const auto size = reader.u16();
    const auto crc = reader.u32();
    if (!reader.ok() || reader.remaining() != 0U) {
        return Result::kTransaction;
    }
    const auto result = begin(Owner::kPhone, target, size, nowMs);
    if (result == Result::kOk) {
        s_phone_crc = crc;
    }
    return result;
}

/** @brief 收取数据分片，拒绝无效分片并中止未封存上传。 @param reader: DATA 参数。
 * @param nowMs: 单调毫秒。 @retval 事务结果。 @note 仅 kLink。 */
Result appendPhone(proto::ByteReader &reader, uint32_t nowMs) noexcept
{
    const auto offset = reader.u16();
    const auto size = reader.u16();
    auto result = Result::kTransaction;
    if (reader.ok() && size != 0U && size <= kMaxFragment && size == reader.remaining()) {
        result = append(Owner::kPhone, offset, reader.take(size), nowMs);
    }
    if (result == Result::kTransaction) {
        cancel(Owner::kPhone);
    }
    return result;
}
} // namespace

void servicePhoneWork() noexcept
{
    Work work{};
    {
        const rtos::CriticalSection lock{s_work_mux};
        if (s_phase == Phase::kCancelled) {
            s_phase = Phase::kIdle;
        }
        if (s_phase != Phase::kQueued) {
            return;
        }
        s_phase = Phase::kRunning;
        work = s_work;
    }
    Info meta{};
    const auto result = work.command == Command::kEnd ? finish(time(), work.crc, nullptr, meta)
                                                      : erase(work.target);
    const rtos::CriticalSection lock{s_work_mux};
    if (s_phase == Phase::kAbandoned) {
        s_phase = Phase::kIdle;
    } else {
        s_phase = Phase::kDone;
        s_result = result;
        s_hash = meta.hash;
    }
}

core::DispatchResult phone(void *, const proto::FrameView &frame, uint32_t nowMs,
                           core::Reply &reply) noexcept
{
    proto::ByteReader reader{frame.payload};
    // 子命令字节转枚举，switch 处理未知值。
    const auto command = static_cast<Command>(reader.u8());
    if (frame.type == proto::msg_type::kQuery) {
        if (reader.ok() && command == Command::kInfo && reader.remaining() == 1U) {
            return infoReply(static_cast<Target>(reader.u8()), reply);
        }
        return codeReply(proto::msg_type::kQueryRes, Result::kTransaction, reply);
    }
    if (frame.type != proto::msg_type::kSet) {
        return core::DispatchResult::kDenied;
    }
    constexpr auto kType = proto::msg_type::kSetRes;
    switch (command) {
    case Command::kBegin:
        return codeReply(kType, beginPhone(reader, nowMs), reply);
    case Command::kData:
        return codeReply(kType, appendPhone(reader, nowMs), reply);
    case Command::kEnd:
        if (reader.ok() && reader.remaining() == 0U) {
            return startWork({.command = command, .crc = s_phone_crc}, nowMs, reply);
        }
        break;
    case Command::kDelete:
        if (reader.remaining() == 1U) {
            // 由 erase 校验协议目标，非法值不会访问存储。
            return startWork({.command = command, .target = static_cast<Target>(reader.u8())},
                             nowMs, reply);
        }
        break;
    case Command::kInfo:
    default:
        break;
    }
    return codeReply(kType, Result::kTransaction, reply);
}

} // namespace app::ca
