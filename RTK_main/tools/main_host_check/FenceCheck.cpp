// 围栏持久化故障、几何、时间与旧 Nav 协议样例。
// 主机测试从内存模拟 NVS 每键原子性；单线程，非 ISR。
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <limits>

#include "AppContext.hpp"
#include "NavGsvReply.hpp"
#include "NvsStore.h"
#include "PhoneCompatService.hpp"
#include "core/LinkService.hpp"
#include "esp_timer.h"
#include "modules/fence/FenceWire.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "proto/Frame.hpp"
#include "rtos/EspStatus.hpp"

namespace {
constinit app::AppContext s_app{};
constinit StaticTask_t s_task{};
uint32_t s_now{};
unsigned s_playCalls{};
unsigned s_stopCalls{};
app::indicator::PatternId s_pattern{};
app::indicator::Mask s_mask{};
bool s_failPlay{};
} // namespace

/** @brief 返回测试应用上下文。 @retval 静态实例。 */
app::AppContext &app::appContext() noexcept
{
    return s_app;
}

/** @brief 测试仅使用 Wi-Fi 路径；若误走 BT 报警则失败。 */
void app::BtLinkModule::setFenceState(uint8_t) noexcept
{
    assert(false);
}

/** @brief 捕获指示请求。 @param pattern: 节奏。 @param mask: 输出位。 @retval 注入的结果。 */
fw::Status app::indicator::play(Source, PatternId pattern, Mask mask) noexcept
{
    ++s_playCalls;
    s_pattern = pattern;
    s_mask = mask;
    return s_failPlay ? fw::Status::kNoSpace : fw::Status::kOk;
}

/** @brief 记录指示器停止。 */
void app::indicator::stop(Source) noexcept
{
    ++s_stopCalls;
}

/** @brief 按测试时钟提供微秒。 @retval 开机微秒。 */
extern "C" int64_t esp_timer_get_time(void)
{
    return int64_t(s_now) * 1000;
}

/** @brief 按测试时钟提供毫秒。 @retval 开机毫秒。 */
uint32_t rtos::nowMs() noexcept
{
    return s_now;
}

/** @brief 转换模拟错误。 @param error: 测试错误码。 @retval 框架状态。 */
fw::Status rtos::fromEspErr(esp_err_t error) noexcept
{
    return error == ESP_OK ? fw::Status::kOk : fw::Status::kIoError;
}

/** @brief 提供测试错误名称。 @retval 固定文本。 */
extern "C" const char *esp_err_to_name(esp_err_t)
{
    return "mock";
}

/** @brief 返回当前测试执行器任务。 @retval 虚拟任务句柄。 */
extern "C" TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return &s_task;
}

/** @brief 单线程测试禁止等待自身。 */
extern "C" void vTaskDelay(TickType_t)
{
    assert(false);
}

/** @brief 以现有主机 NVS 替身访问 cfg 区。 @param part: 分区名。 @param name: 命名空间。 @param mode: 读写模式。 @param out: 句柄。 @retval NVS 状态。 */
extern "C" esp_err_t nvs_open_from_partition(const char *part, const char *name,
                                             nvs_open_mode_t mode, nvs_handle_t *out)
{
    assert(std::string_view(part) == NVS_STORE_CFG_PARTITION);
    assert(std::string_view(name) == NVS_STORE_FENCE_NAMESPACE);
    return nvs_open(name, mode, out);
}

namespace {
using namespace app::fence;
using fw::Status;

constexpr std::array kKeys{"s0", "s1", "s2", "s3", "s4",   "s5",
                           "s6", "s7", "s8", "s9", "meta", "pending"};
struct Memory {
    std::array<std::array<uint8_t, kBlobBytes>, kKeys.size()> data{};
    std::array<size_t, kKeys.size()> sizes{};
    bool failMeta{};
    bool failSlotWrite{};
    bool failSlotErase{};
};

/** @brief 取模拟键下标。 @param key: 槽或元数据键。 @retval 模拟键下标。 */
size_t indexOf(std::string_view key)
{
    const auto it = std::ranges::find(kKeys, key);
    assert(it != kKeys.end());
    return static_cast<size_t>(it - kKeys.begin());
}

/** @brief 模拟单键后端。 @param storage: 记录数组。 @retval 用于 FenceStore 的后端。 */
Backend backend(Memory &storage)
{
    return {
        &storage,
        [](void *ctx, const char *key, std::span<uint8_t> out, size_t &size) noexcept {
            // 后端只绑定本测试中的 Memory。
            auto &mem = *static_cast<Memory *>(ctx);
            const auto index = indexOf(key);
            size = mem.sizes[index];
            if (size == 0U) {
                return Status::kNotFound;
            }
            if (size > out.size()) {
                return Status::kCorrupt;
            }
            std::memcpy(out.data(), mem.data[index].data(), size);
            return Status::kOk;
        },
        [](void *ctx, const char *key, std::span<const uint8_t> data) noexcept {
            // 后端只绑定本测试中的 Memory。
            auto &mem = *static_cast<Memory *>(ctx);
            if (mem.failMeta && std::string_view(key) == "meta") {
                return Status::kIoError;
            }
            const auto index = indexOf(key);
            if (mem.failSlotWrite && index < kSlots) {
                return Status::kNoSpace;
            }
            assert(data.size() <= kBlobBytes);
            mem.sizes[index] = data.size();
            std::memcpy(mem.data[index].data(), data.data(), data.size());
            return Status::kOk;
        },
        [](void *ctx, const char *key) noexcept {
            // 后端只绑定本测试中的 Memory。
            auto &mem = *static_cast<Memory *>(ctx);
            if (mem.failSlotErase) {
                return Status::kIoError;
            }
            mem.sizes[indexOf(key)] = 0U;
            return Status::kOk;
        },
    };
}

// 以附录的字段位置手写 A 区三点导入样例，并独立固定 CRC。
constexpr auto kTriangle = [] {
    std::array<uint8_t, 72> bytes{};
    bytes[0] = 'A';
    bytes[16] = bytes[17] = bytes[18] = bytes[20] = 1U;
    bytes[21] = 3U;
    bytes[54] = bytes[62] = 0xf0U;
    bytes[55] = bytes[63] = 0x3fU;
    return bytes;
}();

/** @brief 比较派生样例的帧长度、载荷和小端 CRC。 @param id: 命令号。 @param sender: 发送者。 @param type: 类型。 @param payload: 待测载荷。 @param crc: 按独立样例记录的 CRC。 */
void checkFrame(uint16_t id, uint8_t sender, uint8_t type, std::span<const uint8_t> payload,
                std::array<uint8_t, 4> crc)
{
    std::array<uint8_t, proto::kMaxFrame> wire{};
    size_t length{};
    assert(fw::isOk(proto::buildFrame(wire, id, sender, type, payload, length)));
    const auto encoded = std::span{wire}.first(length);
    assert(length == payload.size() + proto::kHeaderLen + proto::kCrcLen);
    assert(std::ranges::equal(encoded.subspan(proto::kHeaderLen, payload.size()), payload));
    assert(std::ranges::equal(encoded.last<4>(), crc));
}

/** @brief 验证 Nav 格式、CRC 与解析器长短容量。 */
void wireCheck()
{
    std::array<Slot, 2> slots{};
    slots[1].name[0] = 'A';
    slots[1].count = 3U;
    std::array<uint8_t, 17> list{};
    std::array<uint8_t, 17> expected{1U, 'A'};
    assert(navList(slots, list) == list.size() && list == expected);
    checkFrame(0x60U, 1U, 1U, list, {0xdaU, 0x6fU, 0x91U, 0xc1U});

    std::array<uint8_t, 88> detail{};
    assert(navDetail(kTriangle, detail) == detail.size());
    assert(std::ranges::equal(std::span{detail}.first(kTriangle.size()), kTriangle));
    assert(
        std::ranges::all_of(std::span{detail}.last<16>(), [](uint8_t byte) { return byte == 0U; }));
    assert(std::ranges::equal(navImport(detail), kTriangle));
    checkFrame(0x61U, 1U, 1U, detail, {0xb3U, 0xfaU, 0x82U, 0x8bU});
    checkFrame(0x61U, 0U, 2U, kTriangle, {0x9cU, 0x41U, 0xecU, 0x49U});

    std::array<uint8_t, 48> deletion{'A'};
    deletion[17] = 5U;
    std::array<char, kNameBytes> name{};
    assert(navName(deletion, true, name) && name[0] == 'A');
    checkFrame(0x62U, 0U, 2U, deletion, {0x20U, 0xeaU, 0x5eU, 0xb2U});
    deletion[17] = 4U;
    assert(!navName(deletion, true, name));

    std::array<uint8_t, proto::kMaxPayload> payload{};
    payload.back() = 0x73U;
    size_t length{};
    std::array<uint8_t, proto::kMaxFrame> wire{};
    assert(fw::isOk(proto::buildFrame(wire, 0x61U, 0U, 2U, payload, length)));
    std::array<uint8_t, proto::kShortFrame> shortBuffer{};
    std::array<uint8_t, proto::kMaxFrame> navBuffer{};
    proto::FrameParserState alarm;
    proto::FrameParserState nav;
    proto::FrameView frame{};
    bool navComplete = false;
    for (auto byte : std::span{wire}.first(length)) {
        assert(alarm.feed(shortBuffer, byte, frame) != proto::ParseResult::kFrame);
        if (nav.feed(navBuffer, byte, frame) == proto::ParseResult::kFrame) {
            navComplete = true;
            assert(std::ranges::equal(frame.payload, payload));
        }
    }
    assert(navComplete && alarm.lengthErrors() == 1U);
}

struct Transport final : core::Transport {
    std::array<uint8_t, proto::kMaxFrame> reply{};
    core::SessionHandle receiver{};
    size_t length{};

    /** @brief 使用传输的额度提交路径。 @retval 支持。 */
    bool supportsCredit() const noexcept override
    {
        return true;
    }

    /** @brief 预留短应答。 @param handle: 目标会话。 @param credit: 输出额度。 @retval 成功。 */
    Status reserveReply(core::SessionHandle handle, core::ReplyCredit &credit) noexcept override
    {
        credit.generation = handle;
        credit.capacity = proto::kShortFrame;
        return Status::kOk;
    }

    /** @brief 短额度随时可用。 @retval 可写。 */
    bool replyReady(core::SessionHandle) const noexcept override
    {
        return true;
    }

    /** @brief 校验额度后记录应答。 @param credit: 已预留容量。 @param bytes: 应答帧。 @retval 成功。 */
    Status commitReply(const core::ReplyCredit &credit,
                       std::span<const uint8_t> bytes) noexcept override
    {
        assert(bytes.size() <= credit.capacity);
        return write(credit.generation, bytes, 0U);
    }

    /** @brief 记录路由器实际发送的线帧。 @param handle: 会话。 @param bytes: 线帧。 @retval 发送成功。 */
    Status write(core::SessionHandle handle, std::span<const uint8_t> bytes,
                 uint32_t) noexcept override
    {
        receiver = handle;
        length = bytes.size();
        assert(length <= reply.size());
        std::ranges::copy(bytes, reply.begin());
        return Status::kOk;
    }

    /** @brief 记录断开操作的成功结果。 @retval 成功。 */
    Status disconnect(core::SessionHandle) noexcept override
    {
        return Status::kOk;
    }
};

/** @brief 两会话同时收发时核对 Nav 的完整长帧，先连 ALARM 覆盖 Nav 分配第二个槽。 */
void linkCheck()
{
    const core::BtAddr alarmAddr{{1U, 2U, 3U, 4U, 5U, 6U}};
    const core::BtAddr phoneAddr{{3U, 2U, 1U, 4U, 5U, 6U}};
    Transport transport;
    core::LinkManager manager;
    manager.init(core::Policy::kConcurrent, std::array{alarmAddr});
    core::AlarmSource alarm;
    core::DeviceInfo info;
    core::services::AlarmService alarmService{alarm, manager, info};
    core::services::PhoneCompatService phone;
    phone.ops.readLatestGsv = [](const void *, std::span<uint8_t> payload) noexcept {
        const auto gsv = payload.first(512U);
        std::ranges::fill(gsv, 0x0aU);
        return gsv.size();
    };
    core::CommandRouter router;
    assert(fw::isOk(router.init(std::array{alarmService.table(), phone.table()})));

    std::array<uint8_t, proto::kMaxFrame> workspace{};
    struct Probe {
        size_t received{};
        std::span<const uint8_t> borrowed{};
    } probe;
    static bool longBlocked{};
    longBlocked = false;
    core::navGsvReply() = {
        workspace,
        [](core::SessionHandle handle, core::ReplyCredit &credit) noexcept {
            if (longBlocked) {
                return Status::kNoSpace;
            }
            credit.generation = handle;
            credit.capacity = proto::kMaxFrame;
            return Status::kOk;
        },
        false,
        0U,
        &probe,
        [](void *ctx, const proto::FrameView &frame, std::span<uint8_t> payload,
           core::DeferredHook &hook) noexcept {
            // 测试绑定传入 Probe。
            auto &state = *static_cast<Probe *>(ctx);
            state.received = frame.payload.size();
            if (frame.type == proto::msg_type::kSet) {
                state.borrowed = frame.payload;
                hook = {&state, [](void *user, uint32_t, core::Reply &reply) noexcept {
                            // 测试保留原始帧视图直到延迟回调。
                            auto &pending = *static_cast<Probe *>(user);
                            assert(pending.borrowed.size() == proto::kMaxPayload);
                            assert(pending.borrowed.back() == 0x33U);
                            constexpr std::array<uint8_t, 2> ok{1U, 1U};
                            return fw::isOk(
                                proto::buildFrame(reply.buf, 0x61U, 1U, 3U, ok, reply.len));
                        }};
                return size_t{0U};
            }
            assert(payload.size() == proto::kMaxPayload);
            std::ranges::fill(payload, 0x5aU);
            return payload.size();
        },
    };
    core::LinkService link{transport, manager, router, alarmService};
    link.onOpen(1U, alarmAddr, 50U);
    link.onOpen(2U, phoneAddr, 50U);

    std::array<uint8_t, proto::kMaxPayload> payload{};
    payload.back() = 0x33U;
    std::array<uint8_t, proto::kMaxFrame> wire{};
    size_t length{};
    assert(fw::isOk(proto::buildFrame(wire, 0x61U, 0U, 2U, payload, length)));
    assert(link.onData(1U, wire, 100U) == length && link.parserLengthErrors() == 1U);
    assert(link.onData(2U, std::span{wire}.first(300U), 100U) == 300U);
    assert(link.onData(2U, std::span{wire}.subspan(300U), 100U) == length - 300U);
    assert(probe.received == proto::kMaxPayload && transport.length == 0U && link.paused(2U));

    const auto name = std::span{kTriangle}.first<kNameBytes>();
    assert(fw::isOk(proto::buildFrame(wire, 0x61U, 0U, 0U, name, length)));
    assert(link.onData(2U, std::span{wire}.first(length), 101U) == 0U);
    link.pollDeferred(101U);
    assert(!link.paused(2U) && transport.receiver == 2U &&
           transport.reply[proto::kHeaderLen] == 1U);

    longBlocked = true;
    const auto replies = link.stats().repliesTx;
    assert(link.onData(2U, std::span{wire}.first(length), 102U) == length);
    assert(link.paused(2U) && link.stats().repliesTx == replies);
    link.resume(2U, 103U);
    assert(link.paused(2U));
    longBlocked = false;
    link.resume(2U, 104U);
    assert(!link.paused(2U) && probe.received == kNameBytes &&
           transport.length == proto::kMaxFrame);

    const auto query = [&](uint16_t id, std::span<const uint8_t> request, size_t expectedSize,
                           uint8_t expectedByte) {
        assert(fw::isOk(proto::buildFrame(wire, id, 0U, 0U, request, length)));
        assert(link.onData(2U, std::span{wire}.first(length), 110U) == length);
        proto::FrameParser parser;
        proto::FrameView frame{};
        auto parsed = proto::ParseResult::kNone;
        for (auto byte : std::span{transport.reply}.first(transport.length)) {
            parsed = parser.feed(byte, frame);
        }
        assert(parsed == proto::ParseResult::kFrame && frame.msgId == id && frame.type == 1U &&
               frame.payload.size() == expectedSize && frame.payload.back() == expectedByte);
    };
    query(0x0aU, {}, 512U, 0x0aU);
    query(0x61U, name, proto::kMaxPayload, 0x5aU);
    query(0x0aU, {}, 512U, 0x0aU);

    const auto framesRx = link.stats().framesRx;
    assert(fw::isOk(proto::buildFrame(wire, 0x61U, 0x01U, 2U, payload, length)));
    assert(link.onData(2U, wire, 120U) == length && link.stats().framesRx == framesRx);

    manager.pairOpen(130U);
    constexpr std::array<uint8_t, 8> hello{};
    auto frames = std::array<uint8_t, 2U * proto::kMaxFrame>{};
    size_t helloLength{};
    assert(fw::isOk(proto::buildFrame(frames, 0x41U, 3U, 4U, hello, helloLength)));
    assert(fw::isOk(
        proto::buildFrame(std::span{frames}.subspan(helloLength), 0x61U, 0U, 2U, payload, length)));
    const auto errors = link.parserLengthErrors();
    const auto both = std::span{frames}.first(helloLength + length);
    assert(link.onData(2U, both, 131U) == both.size());
    assert(manager.role(2U) == core::Role::kAlarm && link.parserLengthErrors() == errors + 1U);
    core::navGsvReply() = {};
}

/** @brief 验证单键失败可继续写，部分提交只冻结写和失效受影响槽。 */
void failureCheck()
{
    Memory mem{};
    FenceStore store;
    std::array<uint8_t, kBlobBytes> scratch{};
    assert(fw::isOk(store.load(backend(mem), scratch)));
    auto other = kTriangle;
    other[0] = 'B';
    const FenceOp put{Op::kPut, Src::kConsole, 0U, {}, kTriangle};
    const FenceOp putOther{Op::kPut, Src::kConsole, 1U, {}, other};
    const FenceOp del{Op::kDel, Src::kConsole, 0U};
    const FenceOp delOther{Op::kDel, Src::kConsole, 1U};
    assert(store.apply(put, scratch, {}).code == Code::kOk);
    assert(store.apply(putOther, scratch, {}).code == Code::kOk);

    std::span<uint8_t> record;
    mem.failSlotWrite = true;
    assert(store.apply(put, scratch, {}).code == Code::kIo);
    mem.failSlotWrite = false;
    mem.failSlotErase = true;
    assert(store.apply(del, scratch, {}).code == Code::kIo);
    mem.failSlotErase = false;
    assert(store.setVer() == 2U && store.list()[0].ver == 1U);
    assert(fw::isOk(store.get(0U, scratch, record)) && std::ranges::equal(record, kTriangle));
    assert(fw::isOk(store.get(1U, scratch, record)) && std::ranges::equal(record, other));
    assert(store.apply(delOther, scratch, {}).code == Code::kOk);
    assert(store.apply(putOther, scratch, {}).code == Code::kOk);

    mem.failMeta = true;
    assert(store.apply(put, scratch, {}).code == Code::kIo);
    assert(store.setVer() == 4U && store.list()[0].ver == 1U);
    assert(store.get(0U, scratch, record) == Status::kNotFound);
    assert(fw::isOk(store.get(1U, scratch, record)) && std::ranges::equal(record, other));
    mem.failMeta = false;
    assert(store.apply(delOther, scratch, {}).code == Code::kIo);
    assert(fw::isOk(store.get(1U, scratch, record)));
    assert(fw::isOk(store.load(backend(mem), scratch)) && store.setVer() == 5U);
    assert(store.apply(delOther, scratch, {}).code == Code::kOk);
}

/** @brief 验证实际最大长度、闭合点、请求前提及定宽 UTF-8。 */
void validationCheck()
{
    Memory mem{};
    FenceStore store{};
    std::array<uint8_t, kBlobBytes> scratch{};
    assert(fw::isOk(store.load(backend(mem), scratch)));

    std::array<uint8_t, kRecordBytes + kPointBytes> large{};
    std::ranges::copy(std::span{kTriangle}.first(kHeadBytes), large.begin());
    large[21] = 41U;
    for (size_t i = 0U; i < 41U; ++i) {
        auto point = std::span{large}.subspan(kHeadBytes + i * kPointBytes);
        writeCoordinate(point.first<8>(), double(i) * .0001);
        writeCoordinate(point.subspan<8, 8>(), double(i % 2U) * .0001);
    }
    FenceOp put{Op::kPut, Src::kMqtt, 0U, {}, large};
    assert(store.apply(put, scratch, {}).code == Code::kInvalid); // 缺 ifVer
    put.ifVer = 0U;
    assert(store.apply(put, scratch, {}).code == Code::kInvalid); // 41 个实际点
    auto close = std::span{large}.last<kPointBytes>();
    std::ranges::copy(std::span{large}.subspan(kHeadBytes, kPointBytes), close.begin());
    assert(store.apply(put, scratch, {}).code == Code::kOk);
    assert(store.list()[0].count == kMaxPoints);
    std::span<uint8_t> stored;
    assert(fw::isOk(store.get(0U, scratch, stored)) && stored.size() == kRecordBytes);
    std::array<uint8_t, kRecordBytes + kPointBytes> wire{};
    assert(navDetail(stored, wire) == wire.size());
    assert(wire[21] == 40U);
    assert(store.apply(put, scratch, {}).code == Code::kVersionConflict);
    FenceOp del{Op::kDel, Src::kMqtt, 0U, 0U};
    assert(store.apply(del, scratch, {}).code == Code::kVersionConflict);
    del.ifVer = 1U;
    assert(store.apply(del, scratch, {}).code == Code::kOk);
    assert(store.apply(put, scratch, {}).code == Code::kVersionConflict); // 删除保留版本
    large[21] = 40U;
    put.record = std::span{large}.first(kRecordBytes);
    put.ifVer = 2U;
    assert(store.apply(put, scratch, {}).code == Code::kOk);

    std::array<char, kNameBytes> name{};
    std::array<uint8_t, kNameBytes> utf8{};
    utf8.fill('A');
    utf8[14] = 0xe4U;
    utf8[15] = 0xb8U;
    assert(normalizeName(utf8, name) && name[13] == 'A' && name[14] == 0);
    utf8[15] = 'A';
    assert(!normalizeName(utf8, name));
    const std::array<uint8_t, 4> shortName{'A', 0xe4U, 0U, 0U};
    assert(!normalizeName(shortName, name));
    utf8[13] = 0xe4U;
    utf8[14] = 0xb8U;
    utf8[15] = 0xadU;
    assert(normalizeName(utf8, name) && name[15] != 0);
}

/** @brief 验证版本、损坏槽、上限、日志、档案与掉电恢复。 */
void storeCheck()
{
    Memory memory{};
    std::array<uint8_t, kBlobBytes> scratch{};
    FenceStore store;
    assert(fw::isOk(store.load(backend(memory), scratch)));
    FenceOp put{Op::kPut, Src::kBt, kNoSlot, {}, kTriangle};
    auto result = store.apply(put, scratch, {});
    assert(result.code == Code::kOk && result.ver == 1U && result.setVer == 1U);
    assert(store.apply(put, scratch, {}).ver == 2U);

    FenceOp patch{Op::kPatch, Src::kMqtt, 0U, 1U};
    patch.enabled = 0U;
    assert(store.apply(patch, scratch, {}).code == Code::kVersionConflict);
    assert(store.setVer() == 2U && store.list()[0].flags & 1U);
    patch.ifVer = 2U;
    assert(store.apply(patch, scratch, {}).ver == 3U);
    assert((store.list()[0].flags & 1U) == 0U);

    FenceOp profile{Op::kProfile, Src::kConsole, 1U, 0U};
    profile.outputs = 5U;
    assert(store.apply(profile, scratch, {}).ver == 1U);
    assert(store.apply(profile, scratch, {}).code == Code::kVersionConflict);
    assert(store.getProfile().outputs[1] == 5U && store.setVer() == 3U);

    auto invalid = kTriangle;
    invalid[21] = 41U;
    put.record = invalid;
    assert(store.apply(put, scratch, {}).code == Code::kInvalid);
    invalid[21] = 3U;
    writeCoordinate(std::span{invalid}.subspan<24, 8>(), std::numeric_limits<double>::quiet_NaN());
    assert(store.apply(put, scratch, {}).code == Code::kInvalid);

    auto closed = std::array<uint8_t, 88>{};
    assert(navDetail(kTriangle, closed) == closed.size());
    closed[21] = 4U;
    put.src = Src::kConsole;
    put.record = closed;
    assert(store.apply(put, scratch, {}).code == Code::kOk && store.list()[0].count == 3U);

    auto named = kTriangle;
    put.record = named;
    for (uint8_t i = 1U; i <= kSlots; ++i) {
        named[0] = static_cast<uint8_t>('A' + i);
        assert(store.apply(put, scratch, {}).code == (i == kSlots ? Code::kFull : Code::kOk));
    }

    for (uint8_t i = 0U; i < 20U; ++i) {
        assert(store.apply(patch, scratch, {}).code == Code::kVersionConflict);
    }
    std::array<LogEntry, 16> log{};
    assert(store.log(log) == log.size());
    assert(std::ranges::all_of(log, [](LogEntry entry) { return entry.op == Op::kReject; }));

    named[0] = 'A';
    const uint32_t prior = store.setVer();
    memory.failMeta = true;
    assert(store.apply(put, scratch, {}).code == Code::kIo);
    assert(store.setVer() == prior);
    memory.failMeta = false;
    assert(fw::isOk(store.load(backend(memory), scratch)));
    assert(store.setVer() == prior + 1U && store.list()[0].ver == 5U);
    assert(store.getProfile().rev == 1U && store.getProfile().outputs[1] == 5U);

    // 恢复后删除，模拟 erase 已落盘而 meta 写失败。
    memory.failMeta = true;
    assert(store.apply({Op::kDel, Src::kConsole, 0U}, scratch, {}).code == Code::kIo);
    memory.failMeta = false;
    assert(fw::isOk(store.load(backend(memory), scratch)));
    assert(store.setVer() == prior + 2U && store.list()[0].ver == 6U &&
           store.list()[0].count == 0U);
    memory.failMeta = false;
    memory.data[1][12] ^= 1U;
    assert(fw::isOk(store.load(backend(memory), scratch)));
    assert(store.list()[1].count == 0U && store.log(log) == 1U);
    assert(log[0].src == Src::kBoot && log[0].op == Op::kReject);
}

/** @brief 用几组定点多边形检查边界、凹凸、自交和 180 度经线。 */
void geoCheck()
{
    const auto eval = [](std::span<const Point> points, Point test) {
        std::array<uint8_t, kMaxPoints * kPointBytes> buffer{};
        size_t i = 0U;
        for (const auto point : points) {
            auto record = std::span{buffer}.subspan(i++ * kPointBytes);
            writeCoordinate(record.first<8>(), double(point.lat) * 1e-7);
            writeCoordinate(record.subspan<8, 8>(), double(point.lon) * 1e-7);
        }
        const auto box = bounds(buffer, points.size());
        return std::pair{locate(buffer, points.size(), box, test),
                         selfIntersects(buffer, points.size())};
    };
    const std::array square{Point{0, 0}, Point{0, 450}, Point{450, 450}, Point{450, 0}};
    assert(eval(square, {225, 225}).first == Inside::kIn);
    assert(eval(square, {450, 225}).first == Inside::kIn);
    assert(eval(square, {450, 450}).first == Inside::kIn);
    assert(eval(square, {451, 225}).first == Inside::kOut);
    auto midLat = square;
    for (auto &point : midLat) {
        point.lat += 450000000;
    }
    assert(eval(midLat, {450000225, 225}).first == Inside::kIn);
    assert(eval(midLat, {450000451, 225}).first == Inside::kOut);
    const std::array concave{Point{0, 0},     Point{0, 400},   Point{100, 400},
                             Point{100, 100}, Point{400, 100}, Point{400, 0}};
    assert(eval(concave, {250, 250}).first == Inside::kOut);
    assert(eval(concave, {200, 25}).first == Inside::kIn);
    const std::array bow{Point{0, 0}, Point{400, 400}, Point{0, 400}, Point{400, 0}};
    assert(eval(bow, {50, 25}) == std::pair(Inside::kIn, true));
    const std::array dateline{Point{0, 1799999900}, Point{0, -1799999900}, Point{100, 1799999900}};
    assert(eval(dateline, {10, 1799999999}).first == Inside::kUnsupported);
    Inside inside{};
    Inside previous{};
    settle(inside, previous, Inside::kIn);
    assert(inside == Inside::kUnknown);
    settle(inside, previous, Inside::kIn);
    settle(inside, previous, Inside::kOut);
    assert(inside == Inside::kIn);
    settle(inside, previous, Inside::kOut);
    assert(inside == Inside::kOut);
}

/** @brief 验证实际模块的限速、优先级、档案、NoFix 和指示器失败重试。 */
void moduleCheck()
{
    s_app.radioMode = app::RadioMode::kWifiConfig;
    s_app.data.init();
    auto &module = s_app.fence;
    assert(fw::isOk(module.init()) && fw::isOk(module.start()));
    FenceResult result{};
    auto enter = kTriangle;
    enter[19] = 1U;
    enter[22] = 1U;
    auto exit = kTriangle;
    exit[0] = 'B';
    exit[20] = 2U;
    auto point = std::span{exit}.subspan(kHeadBytes);
    writeCoordinate(point.first<8>(), 10.);
    writeCoordinate(point.subspan<16, 8>(), 10.);
    writeCoordinate(point.subspan<32, 8>(), 11.);
    assert(fw::isOk(module.submit({Op::kPut, Src::kConsole, 0U, {}, enter}, result)));
    assert(result.code == Code::kOk);
    assert(fw::isOk(module.submit({Op::kPut, Src::kConsole, 1U, {}, exit}, result)));
    assert(result.code == Code::kOk);
    FenceOp profile{Op::kProfile, Src::kConsole, 1U};
    profile.outputs = 5U;
    assert(fw::isOk(module.submit(profile, result)) && result.code == Code::kOk);

    const auto fix = [&module](uint32_t now, bool valid) {
        s_now = now;
        app::data::GnssFix sample{};
        sample.fix = {.valid = valid, .latE9 = 100000000, .lonE9 = 100000000, .updateMs = now};
        s_app.data.gnssFix.write(sample);
        module.poll(now);
    };
    fix(100U, true);
    assert(module.status().alarmSlot == kNoSlot);
    s_failPlay = true;
    fix(200U, true);
    assert(module.status().alarmSlot == 0U && s_playCalls == 1U);
    assert(s_pattern == app::indicator::PatternId::kFenceEnter && s_mask == 5U);
    assert(s_app.data.alarmState.read().level == 2U);
    s_failPlay = false;
    ++s_now;
    module.poll(s_now); // 同一定位上直接重试，勿等下一个定位或 30 秒。
    assert(s_playCalls == 2U);

    for (uint32_t now = 201U; now < 300U; ++now) {
        fix(now, true);
    }
    assert(module.status().reads == kSlots);
    fix(1099U, true);
    assert(module.status().reads == kSlots);
    fix(1100U, true);
    assert(module.status().reads == kSlots + 1U);

    // 预置在 30 秒结束，25 秒时提前刷新；保持周期定位以免 NoFix。
    for (uint32_t now = 2100U; now <= 25100U; now += 1000U) {
        fix(now, true);
    }
    assert(s_playCalls == 2U);
    fix(25201U, true);
    assert(s_playCalls == 3U);
    fix(25300U, false);
    assert(s_stopCalls == 1U && module.status().alarmState == proto::alarm::kStateNoFix &&
           s_app.data.alarmState.read().level == 0U);
    fix(25400U, true);
    assert(module.status().alarmSlot == kNoSlot);
    fix(25500U, true);
    assert(s_playCalls == 4U && module.status().alarmSlot == 0U);
    assert(fw::isOk(module.submit({Op::kDel, Src::kConsole, 0U}, result)) &&
           result.code == Code::kOk);
    module.poll(s_now);
    assert(s_pattern == app::indicator::PatternId::kFenceExit && module.status().alarmSlot == 1U);

    app::store::pausePowerSave();
    assert(fw::isOk(module.submit({Op::kDel, Src::kConsole, 1U}, result)) &&
           result.code == Code::kBusy);
    app::store::resumePowerSave();

    // 未轮询前不可落盘；取消后复用同一入口，回复保留旧 App 的结果码。
    proto::FrameView request{0x61U, 0U, proto::msg_type::kSet, 0U, 0U, enter};
    std::array<uint8_t, proto::kShortPayload> payload{};
    core::DeferredHook deferred{};
    assert(module.nav(request, payload, deferred) == 0U && deferred.poll && deferred.cancel);
    assert(module.store().list()[0].count == 0U);
    deferred.cancel(deferred.ctx);
    deferred = {};
    assert(module.nav(request, payload, deferred) == 0U && deferred.poll);
    core::Reply reply{};
    assert(deferred.poll(deferred.ctx, s_now, reply));
    assert(reply.len == proto::kHeaderLen + proto::kCrcLen + 2U);
    assert(reply.buf[proto::kOfsType] == proto::msg_type::kSetRes);
    assert(reply.buf[proto::kHeaderLen] == 1U && reply.buf[proto::kHeaderLen + 1U] == 1U);
    assert(module.store().list()[0].count == 3U);
    std::array<uint8_t, 48> deletion{'A'};
    deletion[17] = 5U;
    request.msgId = 0x62U;
    request.payload = deletion;
    assert(module.nav(request, payload, deferred) == 0U);
    assert(module.store().list()[0].count == 3U);
    assert(deferred.poll(deferred.ctx, s_now, reply));
    assert(reply.buf[proto::kOfsMsgId] == 0x62U && reply.buf[proto::kHeaderLen] == 1U);
    assert(module.store().list()[0].count == 0U);
}

/** @brief 验证时间优先级和重启后退回 uptime。 */
void timeCheck()
{
    TimeBase time;
    assert(time.stamp(900U).source == TimeSource::kUptime);
    time.setHostEpoch(100000U, 900U);
    assert(time.stamp(1000U).ms == 100100U && time.stamp(1000U).source == TimeSource::kHost);
    time.setServerEpoch(200000U, 1100U);
    time.setHostEpoch(300000U, 1200U);
    assert(time.stamp(1200U).ms == 200100U && time.stamp(1200U).source == TimeSource::kServer);
    time.setGnssEpoch(400000U, 1300U);
    time.setServerEpoch(500000U, 1400U);
    assert(time.stamp(1500U).ms == 400200U && time.stamp(1500U).source == TimeSource::kGnss);
    time = {};
    assert(time.stamp(12U).ms == 12U && time.stamp(12U).source == TimeSource::kUptime);
}
} // namespace

/** @brief CTest 入口。 @retval 0 所有断言通过。 */
int main()
{
    wireCheck();
    linkCheck();
    storeCheck();
    validationCheck();
    failureCheck();
    geoCheck();
    moduleCheck();
    timeCheck();
}
