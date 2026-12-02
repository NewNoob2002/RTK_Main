// 围栏索引、槽 CRC、写入和掉电恢复。
// 仅存储所有者任务调用；后端操作可以阻塞，非 ISR。
#include "modules/fence/FenceStore.hpp"

#include <algorithm>
#include <cstring>

#include "proto/Bytes.hpp"
#include "proto/Frame.hpp"

namespace app::fence {
namespace {
constexpr const char *kMeta = "meta";
constexpr const char *kPending = "pending";
constexpr std::array kKeys{"s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9"};
constexpr size_t kBlobHead = kBlobBytes - kRecordBytes;
constexpr size_t kMetaSize = 12U + kTypes + 4U * kSlots;
constexpr uint8_t kLayout = 1U;

/** @brief UTF-8 首字节长度。 @param lead: 首字节。 @retval 字节数，非法为零。 */
size_t utf8Width(uint8_t lead) noexcept
{
    if (lead < 0x80U) {
        return 1U;
    }
    if (lead >= 0xc2U && lead <= 0xdfU) {
        return 2U;
    }
    if (lead >= 0xe0U && lead <= 0xefU) {
        return 3U;
    }
    return lead >= 0xf0U && lead <= 0xf4U ? 4U : 0U;
}

/** @brief 校验记录并提取元数据。 @param record: 头部和坐标。 @param out: 校验成功时填充。 @param normalize: 是否允许尾随首点去重。 @param legacy: 是否忽略旧 App 保留字节。 @retval 持久化大小，无效为零。 */
size_t inspect(std::span<const uint8_t> record, Slot &out, bool normalize,
               bool legacy = false) noexcept
{
    if (record.size() < kHeadBytes || !normalizeName(record.first(kNameBytes), out.name)) {
        return 0U;
    }
    size_t count = record[21];
    if (count < 3U || count > kMaxPoints + (normalize ? 1U : 0U) ||
        record.size() != kHeadBytes + count * kPointBytes || record[16] > 1U || record[17] > 1U ||
        record[18] > 1U || record[19] > 1U || (record[20] != 1U && record[20] != 2U) ||
        (!legacy && record[22] >= kTypes)) {
        return 0U;
    }

    const auto points = record.subspan(kHeadBytes);
    Point first{};
    Point last{};
    if (!readPoint(points, 0U, first)) {
        return 0U;
    }
    for (size_t i = 1U; i < count; ++i) {
        if (!readPoint(points, i, last)) {
            return 0U;
        }
    }
    if (normalize && first == last) {
        --count;
    }
    if (count < 3U || count > kMaxPoints) {
        return 0U;
    }
    out.box = bounds(points, count);
    // 点数和位域已检查，窄化安全。
    out.count = static_cast<uint8_t>(count);
    out.flags = static_cast<uint8_t>(record[16] | (record[17] << 1U) | (record[19] << 2U) |
                                     (record[18] << 3U));
    out.type = static_cast<uint8_t>((record[20] << 4U) | (legacy ? 0U : record[22]));
    return kHeadBytes + count * kPointBytes;
}

/** @brief 校验带 CRC 的槽数据。 @param scratch: 外供缓冲。 @param length: IO 实际读取长度。 @param record: 记录视图。 @param ver: 槽版本。 @param src: 可选写入方输出。 @retval 校验结果。 */
fw::Status decodeSlot(std::span<uint8_t> scratch, size_t length, std::span<uint8_t> &record,
                      uint32_t &ver, Src *src) noexcept
{
    if (length < kBlobHead || length > scratch.size()) {
        return fw::Status::kCorrupt;
    }
    proto::ByteReader reader{scratch.first(kBlobHead)};
    ver = reader.u32();
    const uint8_t source = reader.u8();
    reader.skip(3U);
    const uint32_t crc = reader.u32();
    record = scratch.subspan(kBlobHead, length - kBlobHead);
    if (source > static_cast<uint8_t>(Src::kConsole) || ver == 0U || crc != proto::crc32(record)) {
        return fw::Status::kCorrupt;
    }
    if (src != nullptr) {
        // 来源字节已检查枚举范围。
        *src = static_cast<Src>(source);
    }
    return fw::Status::kOk;
}
} // namespace

bool normalizeName(std::span<const uint8_t> input, std::array<char, kNameBytes> &out) noexcept
{
    out.fill(0);
    size_t end = 0U;
    while (end < input.size() && end < out.size() && input[end] != 0U) {
        ++end;
    }
    size_t pos = 0U;
    while (pos < end) {
        const uint8_t lead = input[pos];
        const size_t width = utf8Width(lead);
        if (width == 0U) {
            return false;
        }
        const size_t available = std::min(width, end - pos);
        for (size_t i = 1U; i < available; ++i) {
            const uint8_t value = input[pos + i];
            if (value < 0x80U || value > 0xbfU ||
                (i == 1U &&
                 ((lead == 0xe0U && value < 0xa0U) || (lead == 0xedU && value > 0x9fU) ||
                  (lead == 0xf0U && value < 0x90U) || (lead == 0xf4U && value > 0x8fU)))) {
                return false;
            }
        }
        if (available != width) {
            // 只有 16 B 字段的硬边界允许丢弃残缺字符。
            return end == out.size() && pos != 0U;
        }
        std::memcpy(out.data() + pos, input.data() + pos, width);
        pos += width;
    }
    return pos != 0U;
}

fw::Status FenceStore::load(Backend backend, std::span<uint8_t> scratch) noexcept
{
    *this = {};
    backend_ = backend;
    profile_.outputs.fill(kAllOutputs);
    if (scratch.size() < kBlobBytes || !backend.read || !backend.write || !backend.erase) {
        return fw::Status::kInvalidArg;
    }
    size_t length{};
    auto result = backend.read(backend.ctx, kMeta, scratch, length);
    if (fw::isOk(result) && length == kMetaSize && scratch[0] == kLayout) {
        proto::ByteReader reader{scratch.first(length)};
        reader.skip(4U);
        setVer_ = reader.u32();
        profile_.rev = reader.u32();
        for (auto &mask : profile_.outputs) {
            mask = reader.u8() & kAllOutputs;
        }
        for (auto &slot : slots_) {
            slot.ver = reader.u32();
        }
    } else if (result != fw::Status::kNotFound) {
        return fw::isOk(result) ? fw::Status::kCorrupt : result;
    }

    const uint32_t diskSetVer = setVer_;
    uint32_t pendingSet{};
    uint32_t pendingVer{};
    uint8_t pendingSlot{kNoSlot};
    bool pendingDelete{};
    result = backend.read(backend.ctx, kPending, scratch, length);
    if (fw::isOk(result) && length == 10U) {
        proto::ByteReader reader{scratch.first(length)};
        pendingSet = reader.u32();
        pendingVer = reader.u32();
        pendingSlot = reader.u8();
        pendingDelete = reader.u8() != 0U;
    } else if (result != fw::Status::kNotFound) {
        return fw::isOk(result) ? fw::Status::kCorrupt : result;
    }

    uint64_t sum{};
    for (uint8_t i = 0U; i < kSlots; ++i) {
        Slot meta{};
        std::span<uint8_t> record;
        length = 0U;
        result = backend.read(backend.ctx, kKeys[i], scratch, length);
        if (fw::isOk(result)) {
            result = decodeSlot(scratch, length, record, meta.ver, &meta.src);
        }
        if (fw::isOk(result) && inspect(record, meta, false) != 0U && meta.ver >= slots_[i].ver) {
            slots_[i] = meta;
        } else if (result == fw::Status::kCorrupt || fw::isOk(result)) {
            append({}, Src::kBoot, Op::kReject, {Code::kInvalid, i, slots_[i].ver, setVer_});
        } else if (result != fw::Status::kNotFound) {
            return result;
        }
        // intent 先于槽写入；只有实际槽变更与 intent 匹配，才恢复全局版本。
        if (pendingSlot == i && pendingSet > setVer_ &&
            ((pendingDelete && result == fw::Status::kNotFound) ||
             (!pendingDelete && slots_[i].count != 0U && slots_[i].ver == pendingVer))) {
            slots_[i].ver = pendingVer;
            setVer_ = pendingSet;
        }
        sum += slots_[i].ver;
    }
    // 各槽持久化累计版本是全局版本的保守下界，饱和避免回绕。
    setVer_ = std::max(setVer_, static_cast<uint32_t>(std::min<uint64_t>(sum, UINT32_MAX)));
    if (setVer_ != diskSetVer) {
        // 新 intent 可覆盖旧 intent 前，必须先把本次恢复出的删除版本持久化。
        const auto repaired = writeMeta(setVer_, profile_, kNoSlot, 0U);
        if (!fw::isOk(repaired)) {
            return repaired;
        }
    }
    ready_ = true;
    return fw::Status::kOk;
}

fw::Status FenceStore::writeMeta(uint32_t ver, const Profile &profile, uint8_t slot,
                                 uint32_t slotVer) noexcept
{
    std::array<uint8_t, kMetaSize> bytes{};
    proto::ByteWriter writer{bytes};
    writer.u8(kLayout);
    writer.zeros(3U);
    writer.u32(ver);
    writer.u32(profile.rev);
    writer.bytes(profile.outputs);
    for (size_t i = 0U; i < slots_.size(); ++i) {
        writer.u32(i == slot ? slotVer : slots_[i].ver);
    }
    return backend_.write(backend_.ctx, kMeta, writer.written());
}

FenceResult FenceStore::setProfile(Src src, const std::array<uint8_t, kTypes> &outputs,
                                   std::optional<uint32_t> ifRev, Stamp stamp) noexcept
{
    FenceResult result{Code::kInvalid, kNoSlot, profile_.rev, setVer_};
    if (src > Src::kConsole || (src == Src::kMqtt && !ifRev)) {
        return result;
    }
    if (!ready_ || writesFrozen_) {
        result.code = Code::kIo;
        return result;
    }
    if (ifRev && *ifRev != profile_.rev) {
        result.code = Code::kVersionConflict;
        append(stamp, src, Op::kReject, result);
    } else if (profile_.rev < UINT32_MAX &&
               std::ranges::all_of(outputs, [](uint8_t mask) { return mask <= kAllOutputs; })) {
        const Profile next{outputs, profile_.rev + 1U};
        if (fw::isOk(writeMeta(setVer_, next, kNoSlot, 0U))) {
            profile_ = next;
            result.code = Code::kOk;
            result.ver = next.rev;
        } else {
            result.code = Code::kIo;
        }
        append(stamp, src, Op::kProfile, result);
    }
    return result;
}

FenceResult FenceStore::setProfileEntry(const FenceOp &op, Stamp stamp) noexcept
{
    if (op.slot >= kTypes) {
        return {Code::kInvalid, op.slot, profile_.rev, setVer_};
    }
    auto outputs = profile_.outputs;
    outputs[op.slot] = op.outputs;
    return setProfile(op.src, outputs, op.ifVer, stamp);
}

FenceResult FenceStore::apply(const FenceOp &op, std::span<uint8_t> scratch, Stamp stamp) noexcept
{
    FenceResult result{Code::kInvalid, op.slot, 0U, setVer_};
    if (op.src > Src::kConsole || op.kind > Op::kProfile || (op.src == Src::kMqtt && !op.ifVer)) {
        return result;
    }
    if (!ready_ || writesFrozen_) {
        result.code = Code::kIo;
        return result;
    }
    if (op.kind == Op::kProfile) {
        return setProfileEntry(op, stamp);
    }
    const bool byName = op.slot == kNoSlot && (op.kind == Op::kDel || op.kind == Op::kPatch);
    if (byName) {
        std::array<char, kNameBytes> name{};
        if (!normalizeName(op.name, name)) {
            return result;
        }
        result.slot = find(name);
        if (result.slot == kNoSlot) {
            result.code = Code::kNotFound;
            return result;
        }
    }
    if (scratch.size() < kBlobBytes || (op.kind != Op::kPut && result.slot >= kSlots)) {
        return result;
    }

    auto record = scratch.subspan(kBlobHead);
    Slot next{};
    if (op.kind == Op::kPut) {
        const size_t length = inspect(op.record, next, true, op.src == Src::kBt);
        if (length == 0U) {
            return result;
        }
        const uint8_t named = find(next.name);
        if (op.slot == kNoSlot) {
            result.slot = named != kNoSlot ? named : findFree();
        } else if (named != kNoSlot && named != op.slot) {
            return result;
        }
        std::memmove(record.data(), op.record.data(), length);
        record = record.first(length);
        std::memcpy(record.data(), next.name.data(), kNameBytes);
        record[21] = next.count;
        record[22] = next.type & 0x0fU;
        record[23] = 0U;
    }
    if (result.slot >= kSlots) {
        result.code = result.slot == kNoSlot ? Code::kFull : Code::kInvalid;
        return result;
    }
    const auto &old = slots_[result.slot];
    result.ver = old.ver;
    if (op.ifVer && *op.ifVer != old.ver) {
        result.code = Code::kVersionConflict;
        append(stamp, op.src, Op::kReject, result);
        return result;
    }
    if (op.kind != Op::kPut && old.count == 0U) {
        result.code = Code::kNotFound;
        return result;
    }
    if (old.ver == UINT32_MAX || setVer_ == UINT32_MAX) {
        result.code = Code::kFull;
        return result;
    }

    if (op.kind == Op::kPatch) {
        if (!fw::isOk(get(result.slot, scratch, record))) {
            result.code = Code::kIo;
            return result;
        }
        if (op.enabled != 0xffU) {
            record[16] = op.enabled;
        }
        if (op.outputs != 0xffU) {
            if (op.outputs > kAllOutputs) {
                return result;
            }
            record[17] = op.outputs & 1U;
            record[18] = (op.outputs >> 2U) & 1U;
            record[19] = (op.outputs >> 1U) & 1U;
        }
        if (op.warnType != 0xffU) {
            record[20] = op.warnType;
        }
        if (op.fenceType != 0xffU) {
            record[22] = op.fenceType;
        }
        if (!byName && !op.name.empty()) {
            std::array<char, kNameBytes> name{};
            if (!normalizeName(op.name, name)) {
                return result;
            }
            const auto named = find(name);
            if (named != kNoSlot && named != result.slot) {
                return result;
            }
            std::memcpy(record.data(), name.data(), kNameBytes);
        }
        if (inspect(record, next, false) == 0U) {
            return result;
        }
    }

    next.ver = old.ver + 1U;
    next.src = op.src;
    const bool deleting = op.kind == Op::kDel;
    std::array<uint8_t, 10> intent{};
    proto::ByteWriter writer{intent};
    writer.u32(setVer_ + 1U);
    writer.u32(next.ver);
    writer.u8(result.slot);
    writer.u8(deleting ? 1U : 0U);
    if (!fw::isOk(backend_.write(backend_.ctx, kPending, writer.written()))) {
        result.code = Code::kIo;
        return result;
    }
    fw::Status status{};
    if (deleting) {
        status = backend_.erase(backend_.ctx, kKeys[result.slot]);
    } else {
        proto::ByteWriter header{scratch.first(kBlobHead)};
        header.u32(next.ver);
        header.u8(static_cast<uint8_t>(next.src));
        header.zeros(3U);
        header.u32(proto::crc32(record));
        status = backend_.write(backend_.ctx, kKeys[result.slot],
                                scratch.first(kBlobHead + record.size()));
    }
    if (!fw::isOk(status)) {
        // 单键写失败时 RAM 索引不动；启动按槽版本识别未提交的 intent。
        result.code = Code::kIo;
        return result;
    }
    if (!fw::isOk(writeMeta(setVer_ + 1U, profile_, result.slot, next.ver))) {
        // intent 必须留到重启恢复。仅失效已变动的槽，其余槽继续判定与读取。
        writesFrozen_ = true;
        slots_[result.slot].count = 0U;
        result.code = Code::kIo;
        return result;
    }
    slots_[result.slot] = next;
    const bool selfCrossing =
        op.kind == Op::kPut && selfIntersects(record.subspan(kHeadBytes), next.count);
    result = {Code::kOk, result.slot, next.ver, ++setVer_, selfCrossing};
    append(stamp, op.src, op.kind, result);
    return result;
}

/**
 * @brief 从持久化槽借用一条校验后的记录。
 * @param slot: 槽号。
 * @param scratch: 借用的共用记录缓冲。
 * @param record: 成功时填充记录视图。
 * @retval 读取状态。
 * @note 仅存储所有者，非 ISR。
 */
fw::Status FenceStore::get(uint8_t slot, std::span<uint8_t> scratch,
                           std::span<uint8_t> &record) const noexcept
{
    if (slot >= kSlots || slots_[slot].count == 0U) {
        return fw::Status::kNotFound;
    }
    if (!ready_) {
        return fw::Status::kIoError;
    }
    // 深层 NVS 读取完成后才进入解码，限制延迟写入所需的 kLink 栈深度。
    size_t length{};
    auto status = backend_.read(backend_.ctx, kKeys[slot], scratch, length);
    uint32_t ver{};
    if (fw::isOk(status)) {
        status = decodeSlot(scratch, length, record, ver, nullptr);
    }
    if (!fw::isOk(status)) {
        return status;
    }
    return ver == slots_[slot].ver ? fw::Status::kOk : fw::Status::kCorrupt;
}

uint8_t FenceStore::find(const std::array<char, kNameBytes> &name) const noexcept
{
    for (uint8_t i = 0U; i < kSlots; ++i) {
        if (slots_[i].count != 0U && slots_[i].name == name) {
            return i;
        }
    }
    return kNoSlot;
}

uint8_t FenceStore::findFree() const noexcept
{
    for (uint8_t i = 0U; i < kSlots; ++i) {
        if (slots_[i].count == 0U) {
            return i;
        }
    }
    return kNoSlot;
}

void FenceStore::append(Stamp stamp, Src src, Op op, FenceResult result) noexcept
{
    // 日志规定 u32；uptime 允许模 2^32 回绕，UTC 记录秒。
    const auto t =
        static_cast<uint32_t>(stamp.source == TimeSource::kUptime ? stamp.ms : stamp.ms / 1000U);
    const auto flags = static_cast<uint8_t>((static_cast<unsigned>(stamp.source) << 4U) |
                                            static_cast<unsigned>(result.code));
    log_[logHead_] = {t, result.ver, src, op, result.slot, flags};
    // 日志固定 16 条，下标和容量都能用 u8 表示。
    logHead_ = static_cast<uint8_t>((logHead_ + 1U) % log_.size());
    if (logCount_ < log_.size()) {
        ++logCount_;
    }
}

size_t FenceStore::log(std::span<LogEntry> out) const noexcept
{
    const auto count = std::min<size_t>(logCount_, out.size());
    for (size_t i = 0U; i < count; ++i) {
        out[i] = log_[(logHead_ + log_.size() - count + i) % log_.size()];
    }
    return count;
}
} // namespace app::fence
