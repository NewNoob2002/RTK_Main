// 从 MQTT 交换区执行围栏操作并复制有界应答。
// 由持久化所有者 kLink 调用，可执行 NVS；不等待 kNet。
#include "modules/net/MqttFence.hpp"

#include <algorithm>
#include <cstring>

namespace app::mqtt {
namespace {
using namespace fence;

/** @brief 读取一个记录页到交换区。 @param req: 借出的交换区。 @param store: 存储。 @param scratch: 槽缓冲。 @retval 业务结果。 */
FenceResult getPage(Exchange &req, const FenceStore &store, std::span<uint8_t> scratch) noexcept
{
    auto &reply = req.reply;
    const auto &slot = store.list()[req.edit.slot];
    FenceResult result{Code::kOk, req.edit.slot, slot.ver, store.setVer()};
    if (req.edit.ifVer && *req.edit.ifVer != slot.ver) {
        result.code = Code::kVersionConflict;
        return result;
    }
    if (slot.count == 0U) {
        result.code = Code::kNotFound;
        return result;
    }
    std::span<uint8_t> record;
    if (!fw::isOk(store.get(req.edit.slot, scratch, record))) {
        result.code = Code::kIo;
        return result;
    }
    const size_t pages = (record.size() + kPageBytes - 1U) / kPageBytes;
    if (reply.page >= pages) {
        result.code = Code::kOutOfRange;
        return result;
    }
    const size_t offset = reply.page * kPageBytes;
    const auto page = record.subspan(offset, std::min(record.size() - offset, kPageBytes));
    if (page.size() > req.pageData.size()) {
        result.code = Code::kIo;
        return result;
    }
    if (req.replay && reply.ver == slot.ver) {
        result.setVer = reply.setVer;
    }
    std::memcpy(req.pageData.data(), page.data(), page.size());
    // 页数和页长分别受定义的最大页数及单包大小限制。
    reply.pages = static_cast<uint16_t>(pages);
    reply.size = static_cast<uint16_t>(page.size());
    reply.slots.crcs[0] = slot.crc;
    return result;
}

/** @brief 复制槽索引中的版本和 CRC。 @param reply: 输出。 @param store: 只读短索引。 */
void list(Reply &reply, const FenceStore &store) noexcept
{
    reply.mask = 0U;
    for (size_t i = 0U; i < kSlots; ++i) {
        const auto &slot = store.list()[i];
        reply.slots.versions[i] = slot.ver;
        if (slot.count != 0U) {
            reply.mask |= static_cast<uint16_t>(1U << i); // 仅 10 槽。
            reply.slots.crcs[i] = slot.crc;
        }
    }
}

/** @brief 压缩复制全部 16 条报警档案。 @param reply: 输出。 @param store: 存储。 */
void listProfiles(Reply &reply, const FenceStore &store) noexcept
{
    const auto &table = store.getProfile();
    for (size_t i = 0U; i < kTypes; ++i) {
        const auto &entry = table.entries[i];
        // sound 上限远小于 127，motor 为 0/1，压缩进单字节无损。
        const uint8_t soundMotor =
            static_cast<uint8_t>((entry.sound & 0x7fU) | (entry.motor != 0U ? 0x80U : 0U));
        reply.profiles[i] = {entry.blinkMs, entry.mode, soundMotor};
    }
}
/** @brief 执行单条经前置校验的围栏存储操作。 @param req: 交换请求与应答缓冲。 @param store: 围栏存储。 @param scratch: 临时 IO 缓冲。 @param now: 单调毫秒。 @param stamp: 日志时间戳。 @retval 存储执行结果。 */
FenceResult dispatchFenceOp(Exchange &req, FenceStore &store, std::span<uint8_t> scratch,
                            uint32_t now, Stamp stamp) noexcept
{
    auto &r = req.reply;
    const auto &op = req.edit;
    FenceResult result{Code::kOk, op.slot, 0U, store.setVer()};
    switch (r.op) {
    case Op::kList:
        list(r, store);
        break;
    case Op::kGet:
        result = getPage(req, store, scratch);
        break;
    case Op::kPut:
        if (req.txn == 0U) {
            result = store.apply(op, scratch, stamp);
        } else {
            result = store.stage(req.txn, op, scratch, now);
            if (result.code == Code::kOk) {
                result.ver = req.txn;
                result.slot = op.slot;
                r.mask = 1U;
            }
        }
        break;
    case Op::kPatch:
    case Op::kDel:
    case Op::kProfileSet:
        result = store.apply(op, scratch, stamp);
        break;
    case Op::kBegin:
        if (!op.ifVer.has_value()) {
            result.code = Code::kInvalid;
            break;
        }
        result = store.begin(req.txn, *op.ifVer, op.slot, now);
        result.ver = req.txn;
        break;
    case Op::kCommit:
        result = store.commit(req.txn, scratch, now, stamp);
        if (result.code == Code::kOk) {
            list(r, store);
            r.mask = result.changed;
        }
        break;
    case Op::kAbort:
        result = store.abort(req.txn, now);
        result.ver = req.txn;
        break;
    case Op::kProfileGet:
        r.profile = store.getProfile().entries[op.slot];
        result.ver = store.getProfile().rev;
        break;
    case Op::kProfileList:
        listProfiles(r, store);
        result.ver = store.getProfile().rev;
        break;
    default:
        result.code = Code::kInvalid;
        break;
    }
    return result;
}
} // namespace

FenceResult execute(Exchange &req, FenceStore &store, std::span<uint8_t> scratch, uint32_t now,
                    Stamp stamp) noexcept
{
    auto &r = req.reply;
    const auto &op = req.edit;
    FenceResult result{Code::kOk, op.slot, 0U, store.setVer()};
    if (r.op == Op::kCaps || r.op == Op::kStatus || r.op == Op::kAlarmRemote) {
        return result;
    }
    if (r.op == Op::kPut) {
        result.code = validateRecord(op.record, r.slots.crcs[0]);
        if (result.code != Code::kOk) {
            // 失效的线路记录不能用于校时，即使存储当前不可访问。
            r.code = static_cast<uint8_t>(result.code);
            return result;
        }
    }
    if (!store.readable() || (r.op == Op::kList && !store.slotsReadable()) ||
        (r.op == Op::kGet && !store.slotsReadable(op.slot)) ||
        ((r.op == Op::kProfileGet || r.op == Op::kProfileList) && !store.profileReadable())) {
        // Code 枚举底层为 uint8_t，窄化安全。
        r.code = static_cast<uint8_t>(Code::kIo);
        return {Code::kIo};
    }
    result = dispatchFenceOp(req, store, scratch, now, stamp);
    // 枚举值均在 uint8_t 范围内。
    r.code = static_cast<uint8_t>(result.code == Code::kFull ? Code::kOutOfRange : result.code);
    r.ver = result.ver;
    r.setVer = result.setVer;
    return result;
}
} // namespace app::mqtt
