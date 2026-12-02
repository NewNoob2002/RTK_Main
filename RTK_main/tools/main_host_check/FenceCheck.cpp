// 围栏持久化故障、几何、时间与旧 Nav 协议样例。
// 主机测试从内存模拟 NVS 每键原子性；单线程，非 ISR。
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <limits>

#include "NavGsvReply.hpp"
#include "PhoneCompatService.hpp"
#include "core/LinkService.hpp"
#include "modules/fence/FenceWire.hpp"
#include "proto/Frame.hpp"

namespace {
using namespace app::fence;
using fw::Status;

constexpr std::array kKeys{"s0", "s1", "s2", "s3", "s4",   "s5",
                           "s6", "s7", "s8", "s9", "meta", "pending"};
struct Memory {
    std::array<std::array<uint8_t, kBlobBytes>, kKeys.size()> data{};
    std::array<size_t, kKeys.size()> sizes{};
    bool failMeta{};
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
            assert(data.size() <= kBlobBytes);
            mem.sizes[index] = data.size();
            std::memcpy(mem.data[index].data(), data.data(), data.size());
            return Status::kOk;
        },
        [](void *ctx, const char *key) noexcept {
            // 后端只绑定本测试中的 Memory。
            auto &mem = *static_cast<Memory *>(ctx);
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
    core::CommandRouter router;
    assert(fw::isOk(router.init(std::array{alarmService.table(), phone.table()})));

    std::array<uint8_t, proto::kMaxFrame> workspace{};
    struct Probe {
        size_t received{};
    } probe;
    core::navGsvReply() = {
        workspace,
        [](core::SessionHandle, core::ReplyCredit &) noexcept { return Status::kOk; },
        false,
        0U,
        &probe,
        [](void *ctx, const proto::FrameView &frame, std::span<uint8_t> payload) noexcept {
            // 测试绑定传入 Probe。
            auto &state = *static_cast<Probe *>(ctx);
            state.received = frame.payload.size();
            if (frame.type == proto::msg_type::kSet) {
                payload[0] = payload[1] = 1U;
                return size_t{2U};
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
    std::array<uint8_t, proto::kMaxFrame> wire{};
    size_t length{};
    assert(fw::isOk(proto::buildFrame(wire, 0x61U, 0U, 2U, payload, length)));
    assert(link.onData(1U, wire, 100U) == length && link.parserLengthErrors() == 1U);
    assert(link.onData(2U, std::span{wire}.first(300U), 100U) == 300U);
    assert(link.onData(2U, std::span{wire}.subspan(300U), 100U) == length - 300U);
    assert(probe.received == proto::kMaxPayload && transport.receiver == 2U);

    const auto name = std::span{kTriangle}.first<kNameBytes>();
    assert(fw::isOk(proto::buildFrame(wire, 0x61U, 0U, 0U, name, length)));
    assert(link.onData(2U, std::span{wire}.first(length), 101U) == length);
    assert(probe.received == kNameBytes && transport.length == proto::kMaxFrame);
    proto::FrameParser parser;
    proto::FrameView frame{};
    auto result = proto::ParseResult::kNone;
    for (auto byte : transport.reply) {
        result = parser.feed(byte, frame);
    }
    assert(result == proto::ParseResult::kFrame && frame.type == 1U &&
           frame.payload.size() == proto::kMaxPayload && frame.payload.back() == 0x5aU);
    core::navGsvReply() = {};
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
    geoCheck();
    timeCheck();
}
