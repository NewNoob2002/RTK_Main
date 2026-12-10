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
constexpr size_t kBlobPadBytes = 3U; // 槽头 u8 来源后的保留字节，凑齐 u32 对齐。
// pending intent：set u32 + ver u32 + slot u8 + delete u8，v2 起追加 bank u8。
constexpr size_t kPendingV1Bytes = 10U;
constexpr size_t kPendingBytes = kPendingV1Bytes + 1U;
constexpr size_t kMetaHeadBytes = 4U; // layout、bank 与 2 B 保留。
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
    return entry.mode <= kMaxMode && entry.sound < kLimitsSounds && entry.motor <= 1U &&
           (entry.blinkMs == kDefaultBlink || entry.blinkMs == 0U ||
            (entry.blinkMs >= kBlinkMinMs && entry.blinkMs <= kBlinkMaxMs));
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
    header.zeros(kBlobPadBytes);
    header.u32(slot.crc);
    return backend.write(backend.ctx, key, scratch.first(kBlobHead + record.size()));
}

// RFC 3629 严格 UTF-8：首字节区间与续字节区间，排除过长编码、代理区与 U+10FFFF 以上。
namespace utf8 {
constexpr uint8_t kAsciiEnd = 0x80U;
constexpr uint8_t kLead2Min = 0xc2U;
constexpr uint8_t kLead2Max = 0xdfU;
constexpr uint8_t kLead3Min = 0xe0U;
constexpr uint8_t kLead3Max = 0xefU;
constexpr uint8_t kLead4Min = 0xf0U;
constexpr uint8_t kLead4Max = 0xf4U;
constexpr uint8_t kContMin = 0x80U;
constexpr uint8_t kContMax = 0xbfU;
constexpr uint8_t kSurrogateLead = 0xedU;
constexpr uint8_t kSurrogateContMax = 0x9fU;
constexpr uint8_t kLead3MinCont = 0xa0U;
constexpr uint8_t kLead4MinCont = 0x90U;
constexpr uint8_t kLead4MaxCont = 0x8fU;
constexpr size_t kMaxWidth = 4U;
} // namespace utf8

/** @brief UTF-8 首字节长度。 @param lead: 首字节。 @retval 字节数，非法为零。 */
size_t utf8Width(uint8_t lead) noexcept
{
    if (lead < utf8::kAsciiEnd) {
        return 1U;
    }
    if (lead >= utf8::kLead2Min && lead <= utf8::kLead2Max) {
        return 2U;
    }
    if (lead >= utf8::kLead3Min && lead <= utf8::kLead3Max) {
        return utf8::kMaxWidth - 1U;
    }
    return lead >= utf8::kLead4Min && lead <= utf8::kLead4Max ? utf8::kMaxWidth : 0U;
}

/** @brief 校验续字节。 @param lead: 首字节。 @param index: 续字节序号（从 1 起）。 @param value: 续字节。 @retval 合法时为真。 */
bool validContinuation(uint8_t lead, size_t index, uint8_t value) noexcept
{
    if (value < utf8::kContMin || value > utf8::kContMax) {
        return false;
    }
    if (index != 1U) {
        return true;
    }
    return !((lead == utf8::kLead3Min && value < utf8::kLead3MinCont) ||
             (lead == utf8::kSurrogateLead && value > utf8::kSurrogateContMax) ||
             (lead == utf8::kLead4Min && value < utf8::kLead4MinCont) ||
             (lead == utf8::kLead4Max && value > utf8::kLead4MaxCont));
}

/** @brief 校验记录并提取元数据。 @param record: 头部和坐标。 @param out: 校验成功时填充。 @param normalize: 是否允许尾随首点去重。 @param legacy: 是否忽略旧 App 保留字节。 @retval 持久化大小，无效为零。 */
size_t inspect(std::span<const uint8_t> record, Slot &out, bool normalize,
               bool legacy = false) noexcept
{
    if (record.size() < kHeadBytes || !normalizeName(record.first(kNameBytes), out.name)) {
        return 0U;
    }
    size_t count = record[rec::kCount];
    if (count < kMinPoints || count > kMaxPoints + (normalize ? 1U : 0U) ||
        record.size() != kHeadBytes + count * kPointBytes || record[rec::kEnabled] > 1U ||
        record[rec::kLed] > 1U || record[rec::kBeep] > 1U || record[rec::kMotor] > 1U ||
        (record[rec::kWarn] != 1U && record[rec::kWarn] != 2U) ||
        (!legacy && record[rec::kType] >= kTypes)) {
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
    while (normalize && first == last && count >= kMinPoints) {
        --count;
        if (!readPoint(points, count - 1U, last)) {
            return 0U;
        }
    }
    if (count < kMinPoints || count > kMaxPoints) {
        return 0U;
    }
    out.box = bounds(points, count);
    out.crc = proto::crc32(record.first(kHeadBytes + count * kPointBytes));
    // 点数已校验在 kMaxPoints 内，窄化安全。
    out.count = static_cast<uint8_t>(count);
    // 四个标志位位于 bit 0..3，按位或结果在 uint8_t 范围内。
    out.flags = static_cast<uint8_t>(
        (record[rec::kEnabled] << kFlagEnabledBit) | (record[rec::kLed] << kFlagLedBit) |
        (record[rec::kMotor] << kFlagMotorBit) | (record[rec::kBeep] << kFlagBeepBit));
    // 高低半字节各 4 位，组合结果在 uint8_t 范围内。
    out.type = static_cast<uint8_t>((static_cast<unsigned>(record[rec::kWarn]) << kNibbleBits) |
                                    (legacy ? 0U : record[rec::kType]));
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
    reader.skip(kBlobPadBytes);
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
            if (!validContinuation(lead, i, input[pos + i])) {
                return false;
            }
        }
        if (available != width) {
            // 只有 16 B 字段的硬边界允许丢弃残缺字符。
            return end == out.size() && pos != 0U;
        }
        std::memcpy(std::span{out}.subspan(pos).data(), input.subspan(pos).data(), width);
        pos += width;
    }
    return pos != 0U;
}

/** @brief 按 S0 顺序校验线记录。 @param record: 原始字节。 @param crc: 请求 CRC。 @retval 业务状态。 @note 纯函数。 */
Code validateRecord(std::span<const uint8_t> record, uint32_t crc) noexcept
{
    if (record.size() < kHeadBytes ||
        record.size() != kHeadBytes + kPointBytes * record[rec::kCount]) {
        return Code::kInvalid;
    }
    if (proto::crc32(record) != crc) {
        return Code::kCrcMismatch;
    }
    if (record[rec::kReserved] != 0U || !canonicalName(record.first(kNameBytes))) {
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
    bool legacy{};
    auto result = loadMeta(scratch, legacy);
    if (!fw::isOk(result)) {
        return result;
    }
    const uint32_t diskSetVer = setVer_;
    PendingIntent pending{};
    result = loadPending(scratch, pending);
    if (!fw::isOk(result)) {
        return result;
    }
    uint16_t closures{};
    result = loadSlots(scratch, pending, closures);
    if (!fw::isOk(result)) {
        return result;
    }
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

/** @brief 读取 meta 索引。 @param scratch: 工作区。 @param[out] legacy: 是否 v1 布局。 @retval 未找到视为空表并返回成功。 */
fw::Status FenceStore::loadMeta(std::span<uint8_t> scratch, bool &legacy) noexcept
{
    size_t length{};
    const auto result = backend_.read(backend_.ctx, kMeta, scratch, length);
    legacy = fw::isOk(result) && length == kMetaV1Size && scratch[0] == 1U;
    if (!legacy && !(fw::isOk(result) && length == kMetaSize && scratch[0] == kLayout &&
                     scratch[1] < kKeys.size())) {
        if (result == fw::Status::kNotFound) {
            return fw::Status::kOk;
        }
        return fw::isOk(result) ? fw::Status::kCorrupt : result;
    }
    bank_ = legacy ? 0U : scratch[1];
    proto::ByteReader reader{scratch.first(length)};
    reader.skip(kMetaHeadBytes);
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
    return fw::Status::kOk;
}

/** @brief 读取单槽写入意图。 @param scratch: 工作区。 @param[out] pending: 意图，非当前组时槽位为 kNoSlot。 @retval 未找到视为无意图。 */
fw::Status FenceStore::loadPending(std::span<uint8_t> scratch, PendingIntent &pending) noexcept
{
    size_t length{};
    const auto result = backend_.read(backend_.ctx, kPending, scratch, length);
    if (!fw::isOk(result)) {
        return result == fw::Status::kNotFound ? fw::Status::kOk : result;
    }
    if (length != kPendingV1Bytes && length != kPendingBytes) {
        return fw::Status::kCorrupt;
    }
    proto::ByteReader reader{scratch.first(length)};
    pending.set = reader.u32();
    pending.ver = reader.u32();
    pending.slot = reader.u8();
    pending.erase = reader.u8() != 0U;
    if ((length == kPendingV1Bytes ? 0U : reader.u8()) != bank_) {
        pending.slot = kNoSlot;
    }
    return fw::Status::kOk;
}

/** @brief 恢复各槽元数据并应用写入意图。 @param scratch: 工作区。 @param pending: 写入意图。 @param[out] closures: 带尾随闭合点的槽位图。 @retval 恢复状态。 */
fw::Status FenceStore::loadSlots(std::span<uint8_t> scratch, const PendingIntent &pending,
                                 uint16_t &closures) noexcept
{
    uint64_t sum{};
    for (uint8_t i = 0U; i < kSlots; ++i) {
        Slot meta{};
        std::span<uint8_t> record;
        size_t length{};
        auto result = backend_.read(backend_.ctx, kKeys[bank_][i], scratch, length);
        if (fw::isOk(result)) {
            result = decodeSlot(scratch, length, record, meta.ver, &meta.src);
        }
        if (fw::isOk(result) && inspect(record, meta, true) != 0U && meta.ver >= slots_[i].ver) {
            slots_[i] = meta;
            if (record[rec::kCount] != meta.count) {
                closures |= slotBit(i);
            }
        } else if (result == fw::Status::kCorrupt || fw::isOk(result)) {
            append({}, Src::kBoot, Op::kReject, {Code::kInvalid, i, slots_[i].ver, setVer_});
        } else if (result != fw::Status::kNotFound) {
            return result;
        }
        // intent 先于槽写入；只有实际槽变更与 intent 匹配，才恢复全局版本。
        if (pending.slot == i && pending.set > setVer_ &&
            ((pending.erase && result == fw::Status::kNotFound) ||
             (!pending.erase && slots_[i].count != 0U && slots_[i].ver == pending.ver))) {
            slots_[i].ver = pending.ver;
            setVer_ = pending.set;
        }
        sum += slots_[i].ver;
    }
    // 各槽持久化累计版本是全局版本的保守下界，饱和避免回绕。
    setVer_ = std::max(setVer_, static_cast<uint32_t>(std::min<uint64_t>(sum, UINT32_MAX)));
    return fw::Status::kOk;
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
    if ((byName && !resolveByName(op, result)) || scratch.size() < kBlobBytes ||
        (op.kind != Op::kPut && result.slot >= kSlots)) {
        return result;
    }
    auto record = scratch.subspan(kBlobHead);
    Slot next{};
    if (op.kind == Op::kPut && !stagePut(op, record, next, result)) {
        return result;
    }
    if (!checkTarget(op, next, stamp, result)) {
        return result;
    }
    if (op.kind == Op::kPatch && !stagePatch(op, byName, scratch, record, next, result)) {
        return result;
    }
    return persist(op, scratch, record, next, stamp, result);
}

/** @brief 按名称定位槽。 @param op: 请求。 @param result: 结果，填入槽位或错误码。 @retval 找到时为真。 */
bool FenceStore::resolveByName(const FenceOp &op, FenceResult &result) const noexcept
{
    std::array<char, kNameBytes> name{};
    if (!normalizeName(op.name, name)) {
        return false;
    }
    result.slot = find(name);
    if (result.slot == kNoSlot) {
        result.code = Code::kNotFound;
        return false;
    }
    return true;
}

/** @brief 校验并暂存 put 记录。 @param op: 请求。 @param record: 暂存区，成功时收窄为记录长度。 @param next: 元数据。 @param result: 结果。 @retval 记录有效时为真。 */
bool FenceStore::stagePut(const FenceOp &op, std::span<uint8_t> &record, Slot &next,
                          FenceResult &result) const noexcept
{
    const size_t length = inspect(op.record, next, true, op.src == Src::kBt);
    if (length == 0U) {
        return false;
    }
    if (op.slot == kNoSlot) {
        const uint8_t named = find(next.name);
        result.slot = named != kNoSlot ? named : findFree();
    }
    std::memmove(record.data(), op.record.data(), length);
    record = record.first(length);
    std::memcpy(record.data(), next.name.data(), kNameBytes);
    record[rec::kCount] = next.count;
    record[rec::kType] = next.type & kLowNibble;
    record[rec::kReserved] = 0U;
    return true;
}

/** @brief 检查目标槽版本、名称、存在性与版本余量。 @param op: 请求。 @param next: put 元数据。 @param stamp: 日志时间。 @param result: 结果。 @retval 可继续写入时为真。 */
bool FenceStore::checkTarget(const FenceOp &op, const Slot &next, Stamp stamp,
                             FenceResult &result) noexcept
{
    if (result.slot >= kSlots) {
        result.code = result.slot == kNoSlot ? Code::kFull : Code::kInvalid;
        return false;
    }
    const auto &old = slots_[result.slot];
    result.ver = old.ver;
    if (op.ifVer && *op.ifVer != old.ver) {
        result.code = Code::kVersionConflict;
        append(stamp, op.src, Op::kReject, result);
        return false;
    }
    if (op.kind == Op::kPut) {
        const auto named = find(next.name);
        if (named != kNoSlot && named != result.slot) {
            result.code = Code::kDuplicateName;
            return false;
        }
    }
    if (op.kind != Op::kPut && old.count == 0U) {
        result.code = Code::kNotFound;
        return false;
    }
    if (old.ver == UINT32_MAX || setVer_ == UINT32_MAX) {
        result.code = Code::kRevisionExhausted;
        return false;
    }
    return true;
}

namespace {
/** @brief 把 patch 字段写入记录头。 @param op: 请求。 @param record: 已读出的记录。 @retval 字段合法时为真。 */
bool patchFields(const FenceOp &op, std::span<uint8_t> record) noexcept
{
    if (op.enabled != kKeepField) {
        record[rec::kEnabled] = op.enabled;
    }
    if (op.outputs != kKeepField) {
        if (op.outputs > kAllOutputs) {
            return false;
        }
        if ((op.outputFields & 1U) != 0U) {
            record[rec::kLed] = op.outputs & 1U;
        }
        if ((op.outputFields & 2U) != 0U) {
            record[rec::kMotor] = (op.outputs >> 1U) & 1U;
        }
        if ((op.outputFields & 4U) != 0U) {
            record[rec::kBeep] = (op.outputs >> 2U) & 1U;
        }
    }
    if (op.warnType != kKeepField) {
        record[rec::kWarn] = op.warnType;
    }
    if (op.fenceType != kKeepField) {
        record[rec::kType] = op.fenceType;
    }
    return true;
}
} // namespace

/** @brief 读出旧记录并应用 patch。 @param op: 请求。 @param byName: 已按名称定位。 @param scratch: 槽工作区。 @param record: 输出记录视图。 @param next: 新元数据。 @param result: 结果。 @retval 合法时为真。 */
bool FenceStore::stagePatch(const FenceOp &op, bool byName, std::span<uint8_t> scratch,
                            std::span<uint8_t> &record, Slot &next, FenceResult &result) noexcept
{
    if (!fw::isOk(get(result.slot, scratch, record))) {
        result.code = Code::kIo;
        return false;
    }
    if (!patchFields(op, record)) {
        return false;
    }
    if (!byName && !op.name.empty()) {
        std::array<char, kNameBytes> name{};
        if (!normalizeName(op.name, name)) {
            return false;
        }
        const auto named = find(name);
        if (named != kNoSlot && named != result.slot) {
            result.code = Code::kDuplicateName;
            return false;
        }
        std::memcpy(record.data(), name.data(), kNameBytes);
    }
    return inspect(record, next, false) != 0U;
}

/** @brief 按 intent→槽→meta 顺序持久化单槽变更。 @param op: 请求。 @param scratch: 槽工作区。 @param record: 新记录。 @param next: 新元数据。 @param stamp: 日志时间。 @param result: 已定位结果。 @retval 业务结果。 */
FenceResult FenceStore::persist(const FenceOp &op, std::span<uint8_t> scratch,
                                std::span<const uint8_t> record, Slot &next, Stamp stamp,
                                FenceResult result) noexcept
{
    next.ver = slots_[result.slot].ver + 1U;
    next.src = op.src;
    const bool deleting = op.kind == Op::kDel;
    std::array<uint8_t, kPendingBytes> intent{};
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
        op.record[rec::kReserved] != 0U || !canonicalName(op.record.first(kNameBytes))) {
        return {Code::kInvalid};
    }
    next.ver = ver + 1U;
    next.src = Src::kMqtt;
    const auto record = scratch.subspan(kBlobHead, op.record.size());
    std::memmove(record.data(), op.record.data(), record.size());
    if (!fw::isOk(writeSlot(backend_, kKeys[bank_ ^ 1U][slot], scratch, record, next))) {
        return {Code::kIo};
    }
    txn_.names[slot] = next.name;
    txn_.staged |= bit;
    txn_.progressMs = now;
    return {};
}

/** @brief 求本次事务要改写的槽位图并检查重名与版本耗尽。 @param[out] changed: 槽位图。 @retval kOk 或拒绝原因。 */
FenceResult FenceStore::changedSlots(uint16_t &changed) const noexcept
{
    changed = txn_.staged;
    for (uint8_t i = 0U; i < kSlots; ++i) {
        if ((txn_.staged & slotBit(i)) != 0U) {
            for (uint8_t j = 0U; j < i; ++j) {
                if ((txn_.staged & slotBit(j)) != 0U && txn_.names[i] == txn_.names[j]) {
                    return {Code::kDuplicateName};
                }
            }
        } else if (slots_[i].count != 0U) {
            changed |= slotBit(i);
        }
        if ((changed & slotBit(i)) != 0U && slots_[i].ver == UINT32_MAX) {
            return {Code::kRevisionExhausted};
        }
    }
    return {};
}

/** @brief 擦除新组未暂存槽并复核暂存槽，紧凑索引写入 scratch 前部。 @param newBank: 新组号。 @param scratch: 工作区。 @retval 全部成功时为真。 */
bool FenceStore::verifyStaged(uint8_t newBank, std::span<uint8_t> scratch) noexcept
{
    const auto blob = scratch.last(kBlobBytes);
    for (uint8_t i = 0U; i < kSlots; ++i) {
        const auto *key = kKeys[newBank][i];
        if ((txn_.staged & slotBit(i)) == 0U) {
            const auto erased = backend_.erase(backend_.ctx, key);
            if (!fw::isOk(erased) && erased != fw::Status::kNotFound) {
                return false;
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
            return false;
        }
        std::memcpy(scratch.subspan(i * sizeof(SlotData)).data(),
                    static_cast<const SlotData *>(&next), sizeof(SlotData));
    }
    return true;
}

/** @brief meta 提交后把复核过的索引装入内存槽，清空被删除槽。 @param scratch: verifyStaged 写入的紧凑索引。 @param changed: 槽位图。 */
void FenceStore::adoptStaged(std::span<const uint8_t> scratch, uint16_t changed) noexcept
{
    for (uint8_t i = 0U; i < kSlots; ++i) {
        auto &slot = slots_[i];
        if ((txn_.staged & slotBit(i)) != 0U) {
            std::memcpy(static_cast<SlotData *>(&slot),
                        scratch.subspan(i * sizeof(SlotData)).data(), sizeof(SlotData));
            slot.name = txn_.names[i];
        } else if ((changed & slotBit(i)) != 0U) {
            const uint32_t ver = slot.ver + 1U;
            slot = {};
            slot.ver = ver;
            slot.src = Src::kMqtt;
        }
    }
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
    uint16_t changed{};
    if (const auto checked = changedSlots(changed); checked.code != Code::kOk) {
        discard();
        return checked;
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
    if (!verifyStaged(newBank, scratch)) {
        discard();
        return {Code::kIo};
    }
    if (!fw::isOk(writeMeta(setVer_ + increments, profile_, newBank, changed))) {
        // 提交结果未知。保留两组供重启按 meta 恢复，当前会话停止公开围栏数据。
        txn_.id = 0U;
        txn_.staged = 0U;
        writesFrozen_ = true;
        batchUncertain_ = true;
        return {Code::kIo};
    }
    adoptStaged(scratch, changed);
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
    const auto flags = packLogResult(static_cast<unsigned>(stamp.source), code);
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
