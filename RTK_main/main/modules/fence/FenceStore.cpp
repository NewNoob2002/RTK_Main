// 围栏索引、槽 CRC、写入和掉电恢复。
// 仅存储所有者任务调用；后端操作可以阻塞，非 ISR。
#include "modules/fence/FenceStore.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

#include "proto/Bytes.hpp"
#include "proto/Frame.hpp"

namespace app::fence {
namespace {
constexpr const char *kMeta = "meta";
constexpr const char *kPending = "pending";
constexpr std::array kKeys{
    std::array{"s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9"},
    std::array{"t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8", "t9"},
};
constexpr size_t kBlobHead = kBlobBytes - kRecordBytes;
constexpr size_t kMetaV1Size = 12U + kTypes + 4U * kSlots;
constexpr size_t kMetaSize = 12U + 5U * kTypes + 4U * kSlots;
constexpr uint8_t kLayout = 2U;

/** @brief 获取槽位图的位。 @param slot: 已检查的槽号。 @retval 对应位。 */
constexpr uint16_t slotBit(size_t slot) noexcept
{
    return static_cast<uint16_t>(1U << slot); // 仅使用低十位。
}

/** @brief 将旧档案的声光振掩码映射到 S0。 @param mask: 旧掩码。 @retval 完整档案。 */
AlarmProfileEntry fromMask(uint8_t mask) noexcept
{
    constexpr std::array<uint8_t, 8> kModes{0U, 3U, 0U, 3U, 2U, 1U, 2U, 1U};
    return {.mode = kModes[mask & kAllOutputs], .motor = static_cast<uint8_t>((mask >> 1U) & 1U)};
}

/** @brief 校验可用报警档案取值。 @param entry: 档案。 @retval 字段有效时为真。 */
bool validProfile(const AlarmProfileEntry &entry) noexcept
{
    return entry.mode <= 3U && entry.sound < kLimitsSounds && entry.motor <= 1U &&
           (entry.blinkMs == kDefaultBlink || entry.blinkMs == 0U ||
            (entry.blinkMs >= 100U && entry.blinkMs <= 2000U));
}

/** @brief 比较名称的严格 UTF-8 及 NUL 填充。 @param name: 定宽线字段。 @retval 无截断或非零填充时为真。 */
bool canonicalName(std::span<const uint8_t> name) noexcept
{
    std::array<char, kNameBytes> normalized{};
    return normalizeName(name, normalized) &&
           std::memcmp(normalized.data(), name.data(), kNameBytes) == 0;
}

/** @brief 写入带版本与 CRC 的槽。 @param backend: 持久化接口。 @param key: 目标槽键。 @param scratch: 包头及记录所在缓冲。 @param record: scratch 内的记录。 @param slot: 头部字段。 @retval 持久化状态。 */
fw::Status writeSlot(Backend backend, const char *key, std::span<uint8_t> scratch,
                     std::span<const uint8_t> record, const SlotData &slot) noexcept
{
    proto::ByteWriter header{scratch.first(kBlobHead)};
    header.u32(slot.ver);
    header.u8(static_cast<uint8_t>(slot.src)); // 来源枚举按底层字节存储。
    header.zeros(3U);
    header.u32(slot.crc);
    return backend.write(backend.ctx, key, scratch.first(kBlobHead + record.size()));
}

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
    while (normalize && first == last && count >= 3U) {
        --count;
        if (!readPoint(points, count - 1U, last)) {
            return 0U;
        }
    }
    if (count < 3U || count > kMaxPoints) {
        return 0U;
    }
    out.box = bounds(points, count);
    out.crc = proto::crc32(record.first(kHeadBytes + count * kPointBytes));
    // 点数和位域已检查，窄化安全。
    out.count = static_cast<uint8_t>(count);
    out.flags = static_cast<uint8_t>(record[16] | (record[17] << 1U) | (record[19] << 2U) |
                                     (record[18] << 3U));
    out.type = static_cast<uint8_t>((static_cast<unsigned>(record[20]) << 4U) |
                                    (legacy ? 0U : record[22]));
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

/** @brief 按 S0 顺序校验线记录。 @param record: 原始字节。 @param crc: 请求 CRC。 @retval 业务状态。 @note 纯函数。 */
Code validateRecord(std::span<const uint8_t> record, uint32_t crc) noexcept
{
    if (record.size() < kHeadBytes || record.size() != kHeadBytes + kPointBytes * record[21]) {
        return Code::kInvalid;
    }
    if (proto::crc32(record) != crc) {
        return Code::kCrcMismatch;
    }
    if (record[23] != 0U || !canonicalName(record.first(kNameBytes))) {
        return Code::kInvalid;
    }
    Slot candidate{};
    if (inspect(record, candidate, true) != record.size()) {
        return Code::kOutOfRange;
    }
    return Code::kOk;
}

/** @brief 恢复索引、写入意图和旧布局。 @param backend: 后端。 @param scratch: 槽工作区。 @retval 恢复状态。 */
fw::Status FenceStore::load(Backend backend, std::span<uint8_t> scratch) noexcept
{
    *this = {};
    backend_ = backend;
    if (scratch.size() < kBlobBytes || !backend.read || !backend.write || !backend.erase) {
        return fw::Status::kInvalidArg;
    }
    size_t length{};
    auto result = backend.read(backend.ctx, kMeta, scratch, length);
    const bool legacy = fw::isOk(result) && length == kMetaV1Size && scratch[0] == 1U;
    if (legacy || (fw::isOk(result) && length == kMetaSize && scratch[0] == kLayout &&
                   scratch[1] < kKeys.size())) {
        bank_ = legacy ? 0U : scratch[1];
        proto::ByteReader reader{scratch.first(length)};
        reader.skip(4U);
        setVer_ = reader.u32();
        profile_.rev = reader.u32();
        for (auto &entry : profile_.entries) {
            if (legacy) {
                entry = fromMask(reader.u8());
            } else {
                entry = {reader.u8(), reader.u8(), reader.u16(), reader.u8()};
                if (!validProfile(entry)) {
                    return fw::Status::kCorrupt;
                }
            }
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
    if (fw::isOk(result) && (length == 10U || length == 11U)) {
        proto::ByteReader reader{scratch.first(length)};
        pendingSet = reader.u32();
        pendingVer = reader.u32();
        pendingSlot = reader.u8();
        pendingDelete = reader.u8() != 0U;
        if ((length == 10U ? 0U : reader.u8()) != bank_) {
            pendingSlot = kNoSlot;
        }
    } else if (result != fw::Status::kNotFound) {
        return fw::isOk(result) ? fw::Status::kCorrupt : result;
    }

    uint64_t sum{};
    uint16_t closures{};
    for (uint8_t i = 0U; i < kSlots; ++i) {
        Slot meta{};
        std::span<uint8_t> record;
        length = 0U;
        result = backend.read(backend.ctx, kKeys[bank_][i], scratch, length);
        if (fw::isOk(result)) {
            result = decodeSlot(scratch, length, record, meta.ver, &meta.src);
        }
        if (fw::isOk(result) && inspect(record, meta, true) != 0U && meta.ver >= slots_[i].ver) {
            slots_[i] = meta;
            if (record[21] != meta.count) {
                closures |= slotBit(i);
            }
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
    if (legacy || setVer_ != diskSetVer) {
        // 新 intent 可覆盖旧 intent 前，必须先把本次恢复出的删除版本持久化。
        const auto repaired = writeMeta(setVer_, profile_, bank_, 0U);
        if (!fw::isOk(repaired)) {
            return repaired;
        }
    }
    ready_ = true;
    const auto migrated = migrateClosures(closures, scratch);
    ready_ = fw::isOk(migrated);
    return migrated;
}

/** @brief 通过单槽写入意图重写旧闭合点。 @param closures: 待修复槽位图。 @param scratch: 槽工作区。 @retval 迁移状态。 */
fw::Status FenceStore::migrateClosures(uint16_t closures, std::span<uint8_t> scratch) noexcept
{
    for (uint8_t i = 0; i < kSlots; ++i) {
        if ((closures & slotBit(i)) == 0U) {
            continue;
        }
        std::span<uint8_t> record;
        const auto status = get(i, scratch, record);
        if (!fw::isOk(status)) {
            return status;
        }
        const FenceOp migration{Op::kPut, slots_[i].src, i, slots_[i].ver, record};
        if (apply(migration, scratch, {}).code != Code::kOk) {
            return fw::Status::kIoError;
        }
    }
    return fw::Status::kOk;
}

/** @brief 将索引版本及档案写为单键。 @param ver: 整套版本。 @param profile: 档案。 @param bank: 激活组。 @param changed: 版本递增位图。 @retval 持久化结果。 */
fw::Status FenceStore::writeMeta(uint32_t ver, const Profile &profile, uint8_t bank,
                                 uint16_t changed) noexcept
{
    std::array<uint8_t, kMetaSize> bytes{};
    proto::ByteWriter writer{bytes};
    writer.u8(kLayout);
    writer.u8(bank);
    writer.zeros(2U);
    writer.u32(ver);
    writer.u32(profile.rev);
    for (const auto &entry : profile.entries) {
        writer.u8(entry.mode);
        writer.u8(entry.sound);
        writer.u16(entry.blinkMs);
        writer.u8(entry.motor);
    }
    for (size_t i = 0U; i < slots_.size(); ++i) {
        writer.u32(slots_[i].ver + ((changed & slotBit(i)) != 0U ? 1U : 0U));
    }
    return backend_.write(backend_.ctx, kMeta, writer.written());
}

/** @brief 保存新档案和版本。 @param src: 来源。 @param next: 修改后的档案。 @param ifRev: 版本前提。 @param stamp: 日志时间。 @retval 业务结果。 */
FenceResult FenceStore::saveProfile(Src src, Profile &next, std::optional<uint32_t> ifRev,
                                    Stamp stamp) noexcept
{
    FenceResult result{Code::kInvalid, kNoSlot, profile_.rev, setVer_};
    if (src > Src::kConsole || (src == Src::kMqtt && !ifRev)) {
        return result;
    }
    if (!ready_ || writesFrozen_) {
        result.code = Code::kIo;
    } else if (ifRev && *ifRev != profile_.rev) {
        result.code = Code::kVersionConflict;
    } else if (profile_.rev == UINT32_MAX) {
        result.code = Code::kRevisionExhausted;
    } else if (!std::ranges::all_of(next.entries, validProfile)) {
        result.code = Code::kOutOfRange;
    } else {
        next.rev = profile_.rev + 1U;
        if (fw::isOk(writeMeta(setVer_, next, bank_, 0U))) {
            profile_ = next;
            result.code = Code::kOk;
            result.ver = next.rev;
        } else {
            result.code = Code::kIo;
            writesFrozen_ = true;
            profileUncertain_ = true;
        }
    }
    append(stamp, src, result.code == Code::kVersionConflict ? Op::kReject : Op::kProfile, result);
    return result;
}

/** @brief 兼容旧接口整表设置。 @param src: 来源。 @param outputs: 旧输出掩码。 @param ifRev: 版本前提。 @param stamp: 日志时间。 @retval 业务结果。 */
FenceResult FenceStore::setProfile(Src src, const std::array<uint8_t, kTypes> &outputs,
                                   std::optional<uint32_t> ifRev, Stamp stamp) noexcept
{
    auto next = profile_;
    for (size_t i = 0U; i < kTypes; ++i) {
        if (outputs[i] > kAllOutputs) {
            return {Code::kInvalid, kNoSlot, profile_.rev, setVer_};
        }
        next.entries[i] = fromMask(outputs[i]);
    }
    return saveProfile(src, next, ifRev, stamp);
}

/** @brief 更新指定档案。 @param op: 更新内容或旧输出掩码。 @param stamp: 日志时间。 @retval 业务结果。 */
FenceResult FenceStore::setProfileEntry(const FenceOp &op, Stamp stamp) noexcept
{
    if (op.slot >= kTypes) {
        return {Code::kOutOfRange, op.slot, profile_.rev, setVer_};
    }
    if (!op.profile && op.outputs > kAllOutputs) {
        return {Code::kInvalid, op.slot, profile_.rev, setVer_};
    }
    auto next = profile_;
    next.entries[op.slot] = op.profile.value_or(fromMask(op.outputs));
    return saveProfile(op.src, next, op.ifVer, stamp);
}

/** @brief 在激活组执行单槽变更。 @param op: 请求。 @param scratch: 槽工作区。 @param stamp: 日志时间。 @retval 业务结果。 */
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
    if (op.kind == Op::kPut) {
        const auto named = find(next.name);
        if (named != kNoSlot && named != result.slot) {
            result.code = Code::kDuplicateName;
            return result;
        }
    }
    if (op.kind != Op::kPut && old.count == 0U) {
        result.code = Code::kNotFound;
        return result;
    }
    if (old.ver == UINT32_MAX || setVer_ == UINT32_MAX) {
        result.code = Code::kRevisionExhausted;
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
            if ((op.outputFields & 1U) != 0U) {
                record[17] = op.outputs & 1U;
            }
            if ((op.outputFields & 2U) != 0U) {
                record[19] = (op.outputs >> 1U) & 1U;
            }
            if ((op.outputFields & 4U) != 0U) {
                record[18] = (op.outputs >> 2U) & 1U;
            }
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
                result.code = Code::kDuplicateName;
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
    std::array<uint8_t, 11> intent{};
    proto::ByteWriter writer{intent};
    writer.u32(setVer_ + 1U);
    writer.u32(next.ver);
    writer.u8(result.slot);
    writer.u8(deleting ? 1U : 0U);
    writer.u8(bank_);
    if (!fw::isOk(backend_.write(backend_.ctx, kPending, writer.written()))) {
        result.code = Code::kIo;
        return result;
    }
    fw::Status status{};
    if (deleting) {
        status = backend_.erase(backend_.ctx, kKeys[bank_][result.slot]);
    } else {
        next.crc = proto::crc32(record);
        status = writeSlot(backend_, kKeys[bank_][result.slot], scratch, record, next);
    }
    if (!fw::isOk(status)) {
        // 单键写失败时 RAM 索引不动；启动按槽版本识别未提交的 intent。
        result.code = Code::kIo;
        return result;
    }
    if (!fw::isOk(writeMeta(setVer_ + 1U, profile_, bank_, slotBit(result.slot)))) {
        // intent 必须留到重启恢复。仅失效已变动的槽，其余槽继续判定与读取。
        writesFrozen_ = true;
        uncertainSlot_ = result.slot;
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

/** @brief 清理暂存键；断电或擦除失败遗留的键仍位于非激活组。 */
void FenceStore::discard() noexcept
{
    for (uint8_t slot = 0U; slot < kSlots; ++slot) {
        if ((txn_.staged & slotBit(slot)) != 0U) {
            const auto result = backend_.erase(backend_.ctx, kKeys[bank_ ^ 1U][slot]);
            if (!fw::isOk(result)) {
                // 下次切换前必须重写或清除所有非激活组的键。
                append({}, Src::kMqtt, Op::kReject, {Code::kIo, slot, slots_[slot].ver, setVer_});
            }
        }
    }
    txn_.id = 0U;
    txn_.staged = 0U;
}

/** @brief 检查事务寿命。 @param now: 单调毫秒。 @param disconnected: 设备侧会话终止。 @note 仅存储所有者。 */
void FenceStore::expire(uint32_t now, bool disconnected) noexcept
{
    if (needsExpiry(now, disconnected)) {
        discard();
    }
}

/** @brief 保存槽版本和开始时刻。 @param txn: 事务号。 @param ifSetVer: 版本前提。 @param count: 预期槽数。 @param now: 单调毫秒。 @retval 业务结果。 */
FenceResult FenceStore::begin(uint32_t txn, uint32_t ifSetVer, uint8_t count, uint32_t now) noexcept
{
    expire(now);
    if (txn == 0U || count > kSlots) {
        return {Code::kOutOfRange};
    }
    if (!ready_ || writesFrozen_) {
        return {Code::kIo};
    }
    if (txn_.id != 0U) {
        return {Code::kBusy};
    }
    if (ifSetVer != setVer_) {
        return {Code::kVersionConflict, kNoSlot, 0U, setVer_};
    }
    txn_.id = txn;
    txn_.setVer = setVer_;
    txn_.progressMs = now;
    txn_.count = count;
    for (size_t i = 0U; i < kSlots; ++i) {
        txn_.versions[i] = slots_[i].ver;
    }
    return {};
}

/** @brief 持久化唯一的暂存槽。 @param txn: 事务号。 @param op: put 请求。 @param scratch: 槽缓冲。 @param now: 单调毫秒。 @retval 当前槽版本或业务错误。 */
FenceResult FenceStore::stage(uint32_t txn, const FenceOp &op, std::span<uint8_t> scratch,
                              uint32_t now) noexcept
{
    expire(now);
    if (txn == 0U || txn != txn_.id) {
        return {Code::kTxnInvalid};
    }
    if (!ready_ || writesFrozen_) {
        return {Code::kIo};
    }
    const auto slot = op.slot;
    if (slot >= kSlots || !op.ifVer || scratch.size() < kBlobBytes) {
        return {Code::kInvalid};
    }
    const auto bit = slotBit(slot);
    if ((txn_.staged & bit) != 0U) {
        return {Code::kInvalid};
    }
    if (std::popcount(txn_.staged) >= txn_.count) {
        return {Code::kTxnCountMismatch};
    }
    const uint32_t ver = slots_[slot].ver;
    if (*op.ifVer != ver || *op.ifVer != txn_.versions[slot]) {
        return {Code::kVersionConflict, slot, ver, setVer_};
    }
    if (ver == UINT32_MAX) {
        return {Code::kRevisionExhausted};
    }
    Slot next{};
    if (inspect(op.record, next, true) != op.record.size() || op.record.size() < kHeadBytes ||
        op.record[23] != 0U || !canonicalName(op.record.first(kNameBytes))) {
        return {Code::kInvalid};
    }
    next.ver = ver + 1U;
    next.src = Src::kMqtt;
    auto record = scratch.subspan(kBlobHead, op.record.size());
    std::memmove(record.data(), op.record.data(), record.size());
    if (!fw::isOk(writeSlot(backend_, kKeys[bank_ ^ 1U][slot], scratch, record, next))) {
        return {Code::kIo};
    }
    txn_.names[slot] = next.name;
    txn_.staged |= bit;
    txn_.progressMs = now;
    return {};
}

/** @brief 以 meta 为唯一提交点切换整组。 @param txn: 事务号。 @param scratch: 记录与变更索引工作区。 @param now: 单调毫秒。 @param stamp: 日志时间。 @retval 业务结果和写入槽位图。 */
FenceResult FenceStore::commit(uint32_t txn, std::span<uint8_t> scratch, uint32_t now,
                               Stamp stamp) noexcept
{
    expire(now);
    if (txn == 0U || txn != txn_.id) {
        return {Code::kTxnInvalid};
    }
    if (!ready_ || writesFrozen_ || scratch.size() < kBlobBytes + kSlots * sizeof(SlotData)) {
        discard();
        return {Code::kIo};
    }
    if (txn_.setVer != setVer_) {
        discard();
        return {Code::kVersionConflict, kNoSlot, 0U, setVer_};
    }
    if (std::popcount(txn_.staged) != txn_.count) {
        return {Code::kTxnCountMismatch};
    }
    uint16_t changed = txn_.staged;
    for (uint8_t i = 0U; i < kSlots; ++i) {
        if ((txn_.staged & slotBit(i)) != 0U) {
            for (uint8_t j = 0U; j < i; ++j) {
                if ((txn_.staged & slotBit(j)) != 0U && txn_.names[i] == txn_.names[j]) {
                    discard();
                    return {Code::kDuplicateName};
                }
            }
        } else if (slots_[i].count != 0U) {
            changed |= slotBit(i);
        }
        if ((changed & slotBit(i)) != 0U && slots_[i].ver == UINT32_MAX) {
            discard();
            return {Code::kRevisionExhausted};
        }
    }
    // 位图只有十位，计数可用 u32 表示。
    const auto increments = static_cast<uint32_t>(std::popcount(changed));
    if (increments > UINT32_MAX - setVer_) {
        discard();
        return {Code::kRevisionExhausted};
    }
    if (changed == 0U) {
        discard();
        return {Code::kOk, kNoSlot, 0U, setVer_};
    }

    // 暂存槽在翻转前全部读取复核；索引紧凑部分放在共用工作区，名称已存在事务里。
    const auto newBank = static_cast<uint8_t>(bank_ ^ 1U);
    auto blob = scratch.last(kBlobBytes);
    for (uint8_t i = 0U; i < kSlots; ++i) {
        const auto *key = kKeys[newBank][i];
        if ((txn_.staged & slotBit(i)) == 0U) {
            const auto erased = backend_.erase(backend_.ctx, key);
            if (!fw::isOk(erased) && erased != fw::Status::kNotFound) {
                discard();
                return {Code::kIo};
            }
            continue;
        }
        Slot next{};
        size_t length{};
        std::span<uint8_t> record;
        if (!fw::isOk(backend_.read(backend_.ctx, key, blob, length)) ||
            !fw::isOk(decodeSlot(blob, length, record, next.ver, &next.src)) ||
            inspect(record, next, false) == 0U || next.name != txn_.names[i] ||
            next.ver != slots_[i].ver + 1U) {
            discard();
            return {Code::kIo};
        }
        std::memcpy(scratch.data() + i * sizeof(SlotData), static_cast<const SlotData *>(&next),
                    sizeof(SlotData));
    }

    if (!fw::isOk(writeMeta(setVer_ + increments, profile_, newBank, changed))) {
        // 提交结果未知。保留两组供重启按 meta 恢复，当前会话停止公开围栏数据。
        txn_.id = 0U;
        txn_.staged = 0U;
        writesFrozen_ = true;
        batchUncertain_ = true;
        return {Code::kIo};
    }
    for (uint8_t i = 0U; i < kSlots; ++i) {
        auto &slot = slots_[i];
        if ((txn_.staged & slotBit(i)) != 0U) {
            std::memcpy(static_cast<SlotData *>(&slot), scratch.data() + i * sizeof(SlotData),
                        sizeof(SlotData));
            slot.name = txn_.names[i];
        } else if ((changed & slotBit(i)) != 0U) {
            const uint32_t ver = slot.ver + 1U;
            slot = {};
            slot.ver = ver;
            slot.src = Src::kMqtt;
        }
    }
    bank_ = newBank;
    setVer_ += increments;
    txn_.id = 0U;
    txn_.staged = 0U;
    append(stamp, Src::kMqtt, Op::kPut, {Code::kOk, kNoSlot, 0U, setVer_});
    return {Code::kOk, kNoSlot, 0U, setVer_, false, changed};
}

/** @brief 释放匹配的暂存事务。 @param txn: 事务号。 @param now: 单调毫秒。 @retval 业务状态。 */
FenceResult FenceStore::abort(uint32_t txn, uint32_t now) noexcept
{
    expire(now);
    if (txn == 0U || txn != txn_.id) {
        return {Code::kTxnInvalid};
    }
    discard();
    return {};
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
    if (!readable()) {
        return fw::Status::kIoError;
    }
    if (slot >= kSlots || slots_[slot].count == 0U) {
        return fw::Status::kNotFound;
    }
    // 深层 NVS 读取完成后才进入解码，限制延迟写入所需的 kLink 栈深度。
    size_t length{};
    auto status = backend_.read(backend_.ctx, kKeys[bank_][slot], scratch, length);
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
    const auto t = static_cast<uint32_t>(stamp.source == TimeSource::kUptime
                                             ? stamp.ms
                                             : std::min<uint64_t>(stamp.ms / 1000U, UINT32_MAX));
    const auto code = static_cast<unsigned>(result.code);
    // 高位线路结果 32..36 映射至日志低半字节的 10..14。
    const auto flags = static_cast<uint8_t>((static_cast<unsigned>(stamp.source) << 4U) |
                                            (code >= 32U ? code - 22U : code));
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
