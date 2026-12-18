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
#include "modules/ca/CaStore.hpp"
#include "modules/fence/FenceFault.hpp"
#include "modules/fence/FenceWire.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "proto/Bytes.hpp"
#include "proto/Frame.hpp"
#include "rtos/EspStatus.hpp"

namespace {
constinit app::AppContext s_app{};
constinit StaticTask_t s_task{};
app::mqtt::Exchange *s_mqtt_wake_request{};
unsigned s_mqtt_wakes{};
uint32_t s_now{};
unsigned s_playCalls{};
unsigned s_stopCalls{};
app::indicator::PatternId s_pattern{};
app::indicator::Mask s_mask{};
bool s_failPlay{};
uint32_t s_playDelay{};
app::indicator::PatternSpec s_custom{};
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
    s_now += s_playDelay;
    s_pattern = pattern;
    s_mask = mask;
    return s_failPlay ? fw::Status::kNoSpace : fw::Status::kOk;
}

/** @brief 捕获自定义围栏节奏。 @param pattern: 轨道描述。 @retval 注入的结果。 */
fw::Status app::indicator::play(Source, const PatternSpec &pattern) noexcept
{
    ++s_playCalls;
    s_pattern = PatternId::kCustom;
    s_custom = pattern;
    s_mask = (pattern.led.enabled ? bit(Output::kLed) : 0U) |
             (pattern.motor.enabled ? bit(Output::kMotor) : 0U) |
             (pattern.beep.enabled ? bit(Output::kBeep) : 0U);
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

constexpr std::array kKeys{"s0",      "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "meta",
                           "pending", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7", "t8", "t9"};
struct Memory {
    std::array<std::array<uint8_t, kBlobBytes>, kKeys.size()> data{};
    std::array<size_t, kKeys.size()> sizes{};
    size_t mutations{};
    size_t cutAfter{std::numeric_limits<size_t>::max()};
    bool failAfterMeta{};
    bool eraseMissingIsError{};
    bool failMeta{};
    bool failSlotWrite{};
    bool failSlotErase{};
    bool failReadAll{};
    const char *failReadKey{};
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
            if (mem.failReadAll ||
                (mem.failReadKey != nullptr && std::string_view(key) == mem.failReadKey)) {
                size = 0U;
                return Status::kIoError;
            }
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
            const bool meta = std::string_view(key) == "meta";
            if (mem.mutations++ >= mem.cutAfter || (mem.failMeta && meta)) {
                return Status::kIoError;
            }
            const auto index = indexOf(key);
            if (mem.failSlotWrite && index < kSlots) {
                return Status::kNoSpace;
            }
            assert(data.size() <= kBlobBytes);
            mem.sizes[index] = data.size();
            std::memcpy(mem.data[index].data(), data.data(), data.size());
            return mem.failAfterMeta && meta ? Status::kIoError : Status::kOk;
        },
        [](void *ctx, const char *key) noexcept {
            // 后端只绑定本测试中的 Memory。
            auto &mem = *static_cast<Memory *>(ctx);
            if (mem.mutations++ >= mem.cutAfter || mem.failSlotErase) {
                return Status::kIoError;
            }
            auto &size = mem.sizes[indexOf(key)];
            if (size == 0U && mem.eraseMissingIsError) {
                return Status::kNotFound;
            }
            size = 0U;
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
    assert(navSetCode(deletion) == NavSetCode::kDelete && navName(deletion, name) &&
           name[0] == 'A');
    checkFrame(0x62U, 0U, 2U, deletion, {0x20U, 0xeaU, 0x5eU, 0xb2U});

    std::array<uint8_t, 48> patch{'A'};
    patch[17] = 4U;
    patch[18] = 2U;
    patch[20] = 1U;
    assert(navSetCode(patch) == NavSetCode::kPatch && navName(patch, name));
    // 按手机协议 §1 手写帧头，CRC 独立用 zlib.crc32 计算。
    constexpr std::array<uint8_t, 72> expectedPatch{
        0xaaU, 0x44U, 0x18U, 0x14U, 0x62U, 0U,  0U, 0U, 0U,    0U,    0U,    0U,    0x30U, 0U, 0U,
        0U,    0U,    2U,    0U,    0U,    'A', 0U, 0U, 0U,    0U,    0U,    0U,    0U,    0U, 0U,
        0U,    0U,    0U,    0U,    0U,    0U,  0U, 4U, 2U,    0U,    1U,    0U,    0U,    0U, 0U,
        0U,    0U,    0U,    0U,    0U,    0U,  0U, 0U, 0U,    0U,    0U,    0U,    0U,    0U, 0U,
        0U,    0U,    0U,    0U,    0U,    0U,  0U, 0U, 0xfcU, 0x39U, 0xcdU, 0xc5U,
    };
    std::array<uint8_t, expectedPatch.size()> patchFrame{};
    size_t patchLength{};
    assert(fw::isOk(proto::buildFrame(patchFrame, 0x62U, 0U, 2U, patch, patchLength)));
    assert(patchLength == expectedPatch.size() && patchFrame == expectedPatch);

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

/** @brief 用指定的三对二进制坐标组装 Nav 导入样例。 @param coords: 纬经坐标交错排列。 @retval 三点记录。 */
auto triangleWith(const std::array<double, 6> &coords)
{
    auto record = kTriangle;
    for (size_t i = 0U; i < coords.size(); ++i) {
        writeCoordinate(std::span{record}.subspan(kHeadBytes + i * 8U).first<8>(), coords[i]);
    }
    return record;
}

/** @brief 校验全记录度分探测、坐标边界和记录长度。 */
void degreesMinutesCheck()
{
    auto decimal = triangleWith({-0.6, 0.0, 0.6, -0.0, 90.0, -180.0});
    const auto expected = decimal;
    assert(normalizeNavCoordinates(decimal) && decimal == expected);

    auto degreesMinutes = triangleWith({3112.06, 12130.0, -3112.06, -12130.0, -0.6, 0.3});
    assert(normalizeNavCoordinates(degreesMinutes));
    Point point{};
    const auto points = std::span{degreesMinutes}.subspan(kHeadBytes);
    assert((readPoint(points, 0U, point) && point == Point{312010000, 1215000000}));
    assert((readPoint(points, 1U, point) && point == Point{-312010000, -1215000000}));
    assert((readPoint(points, 2U, point) && point == Point{-100000, 50000}));

    // 仅最后一点的经度越界，前面貌似十进制度的值也必须转换。
    auto mixed = triangleWith({31.2, 15.0, 2.4, -12.0, 0.0, 18000.0});
    assert(normalizeNavCoordinates(mixed));
    const auto mixedPoints = std::span{mixed}.subspan(kHeadBytes);
    assert((readPoint(mixedPoints, 0U, point) && point == Point{5200000, 2500000}));
    assert((readPoint(mixedPoints, 1U, point) && point == Point{400000, -2000000}));
    assert((readPoint(mixedPoints, 2U, point) && point == Point{0, 1800000000}));

    auto boundary = triangleWith({9000.0, 18000.0, -9000.0, -18000.0, 0.0, 0.0});
    assert(normalizeNavCoordinates(boundary));
    assert(boundary == triangleWith({90.0, 180.0, -90.0, -180.0, 0.0, 0.0}));

    constexpr double kInfinity = std::numeric_limits<double>::infinity();
    for (const double invalid : {60.0, 3160.0, -3160.0, 9000.1, -9000.1, kInfinity, -kInfinity,
                                 std::numeric_limits<double>::quiet_NaN()}) {
        auto record = triangleWith({1.0, 12130.0, 2.0, 0.0, invalid, 1.0});
        assert(!normalizeNavCoordinates(record));
    }
    for (const double invalid : {18000.1, -18000.1}) {
        auto record = triangleWith({1.0, 12130.0, 2.0, 0.0, 1.0, invalid});
        assert(!normalizeNavCoordinates(record));
    }
    auto nonFinite = triangleWith({0.0, 0.0, 1.0, 0.0, kInfinity, 1.0});
    assert(!normalizeNavCoordinates(nonFinite));

    auto wrongLength = kTriangle;
    assert(!normalizeNavCoordinates(std::span{wrongLength}.first(kHeadBytes - 1U)));
    assert(!normalizeNavCoordinates(std::span{wrongLength}.first(wrongLength.size() - 1U)));
    wrongLength[21] = 2U;
    assert(!normalizeNavCoordinates(wrongLength));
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
    assert(store.getProfile().entries[1].outputs() == 5U && store.setVer() == 3U);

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
    assert(store.getProfile().rev == 1U && store.getProfile().entries[1].outputs() == 5U);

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

/** @brief 直接写入 v1 元数据，模拟升级前设备。 @param mem: 介质。 @param setVer: 围栏版本。 @param rev: 档案版本。 @param first: 槽 0 版本。 */
void seedV1(Memory &mem, uint32_t setVer, uint32_t rev, uint32_t first)
{
    const auto meta = indexOf("meta");
    proto::ByteWriter writer{mem.data[meta]};
    writer.u8(1U);
    writer.zeros(3U);
    writer.u32(setVer);
    writer.u32(rev);
    for (uint8_t i = 0U; i < kTypes; ++i) {
        writer.u8(i & kAllOutputs);
    }
    writer.u32(first);
    writer.zeros(4U * (kSlots - 1U));
    mem.sizes[meta] = writer.written().size();
}

/** @brief 验证 v1 档案迁移、闭合点规范化、v2 重载、查重和三种版本边界。 */
void migrationCheck()
{
    Memory mem{};
    seedV1(mem, 1U, 8U, 1U);
    std::array<uint8_t, 1048U> scratch{};
    std::array<uint8_t, 104U> closed{};
    std::ranges::copy(kTriangle, closed.begin());
    closed[21] = 5U;
    std::ranges::copy(std::span{kTriangle}.subspan(kHeadBytes, kPointBytes), closed.begin() + 72U);
    std::ranges::copy(std::span{kTriangle}.subspan(kHeadBytes, kPointBytes), closed.begin() + 88U);
    proto::ByteWriter blob{mem.data[0]};
    blob.u32(1U);
    blob.u8(static_cast<uint8_t>(Src::kBt));
    blob.zeros(3U);
    blob.u32(proto::crc32(closed));
    blob.bytes(closed);
    mem.sizes[0] = blob.written().size();

    FenceStore store;
    assert(fw::isOk(store.load(backend(mem), scratch)));
    assert(mem.data[indexOf("meta")][0] == 2U && mem.data[indexOf("meta")][1] == 0U);
    assert(store.setVer() == 2U && store.list()[0].ver == 2U && store.list()[0].src == Src::kBt);
    assert(store.list()[0].crc == proto::crc32(kTriangle));
    std::span<uint8_t> record;
    assert(fw::isOk(store.get(0U, scratch, record)) && std::ranges::equal(record, kTriangle));
    assert(store.getProfile().rev == 8U);
    constexpr std::array<uint8_t, 8U> kModes{0U, 3U, 0U, 3U, 2U, 1U, 2U, 1U};
    for (size_t i = 0U; i < kTypes; ++i) {
        const auto &entry = store.getProfile().entries[i];
        assert(entry.mode == kModes[i % kModes.size()] && entry.sound == 0U &&
               entry.blinkMs == kDefaultBlink && entry.motor == ((i >> 1U) & 1U));
    }
    FenceOp profile{Op::kProfile, Src::kMqtt, 3U, 8U};
    profile.profile = AlarmProfileEntry{2U, 4U, 301U, 0U};
    assert(store.apply(profile, scratch, {}).code == Code::kOutOfRange);
    profile.profile = AlarmProfileEntry{2U, 3U, 301U, 0U};
    assert(store.apply(profile, scratch, {}).ver == 9U);
    assert(fw::isOk(store.load(backend(mem), scratch)));
    const auto &entry = store.getProfile().entries[3U];
    assert(store.getProfile().rev == 9U && entry.mode == 2U && entry.sound == 3U &&
           entry.blinkMs == 301U && entry.motor == 0U && store.setVer() == 2U);

    assert(store.apply({Op::kPut, Src::kMqtt, 1U, 0U, kTriangle}, scratch, {}).code ==
           Code::kDuplicateName);
    auto other = kTriangle;
    other[0] = 'B';
    assert(store.apply({Op::kPut, Src::kConsole, 1U, {}, other}, scratch, {}).code == Code::kOk);
    FenceOp rename{Op::kPatch, Src::kMqtt, 1U, 1U};
    rename.name = std::span{kTriangle}.first(kNameBytes);
    assert(store.apply(rename, scratch, {}).code == Code::kDuplicateName);

    Memory exhausted{};
    seedV1(exhausted, UINT32_MAX, UINT32_MAX, 0U);
    assert(fw::isOk(store.load(backend(exhausted), scratch)));
    assert(store.apply({Op::kPut, Src::kConsole, 0U, {}, kTriangle}, scratch, {}).code ==
           Code::kRevisionExhausted);
    profile.ifVer = UINT32_MAX;
    assert(store.apply(profile, scratch, {}).code == Code::kRevisionExhausted);
    assert(store.begin(20U, UINT32_MAX, 1U, 0U).code == Code::kOk);
    assert(store.stage(20U, {Op::kPut, Src::kMqtt, 0U, 0U, kTriangle}, scratch, 0U).code ==
           Code::kOk);
    assert(store.commit(20U, scratch, 0U, {}).code == Code::kRevisionExhausted);

    seedV1(exhausted, 0U, 0U, UINT32_MAX);
    assert(fw::isOk(store.load(backend(exhausted), scratch)));
    assert(store.list()[0].ver == UINT32_MAX && store.setVer() == UINT32_MAX);
    assert(store.begin(21U, UINT32_MAX, 1U, 0U).code == Code::kOk);
    assert(store.stage(21U, {Op::kPut, Src::kMqtt, 0U, UINT32_MAX, kTriangle}, scratch, 0U).code ==
           Code::kRevisionExhausted);
}

/** @brief 在每个暂存和提交键边界断电，并模拟 meta 已写但返回失败。 */
void batchCutCheck()
{
    constexpr auto kNoCut = std::numeric_limits<size_t>::max();
    std::array<uint8_t, 1048U> scratch{};
    const auto named = [](uint8_t name) {
        auto bytes = kTriangle;
        bytes[0] = name;
        return bytes;
    };
    const auto old1 = named('B');
    const auto new0 = named('C');
    const auto new3 = named('D');
    FenceStore store;
    Memory old{};
    old.eraseMissingIsError = true;
    assert(fw::isOk(store.load(backend(old), scratch)));
    assert(store.apply({Op::kPut, Src::kConsole, 0U, {}, kTriangle}, scratch, {}).code ==
           Code::kOk);
    assert(store.apply({Op::kPut, Src::kConsole, 1U, {}, old1}, scratch, {}).code == Code::kOk);

    const FenceOp put0{Op::kPut, Src::kMqtt, 0U, 1U, new0};
    const FenceOp put3{Op::kPut, Src::kMqtt, 3U, 0U, new3};
    // 两个槽写入、八个未暂存键擦除、meta，共十一项修改。
    for (size_t cut = 0U; cut <= 12U; ++cut) {
        Memory active = old;
        active.mutations = 0U;
        active.cutAfter = cut;
        active.failAfterMeta = cut == 12U;
        assert(fw::isOk(store.load(backend(active), scratch)));
        assert(store.begin(55U, 2U, 2U, 0U).code == Code::kOk);
        const auto a = store.stage(55U, put0, scratch, 1U);
        const auto b = store.stage(55U, put3, scratch, 2U);
        assert(store.list()[0].name[0] == 'A' && store.list()[1].count == 3U &&
               store.list()[3].count == 0U && store.setVer() == 2U);
        if (a.code == Code::kOk && b.code == Code::kOk) {
            const auto committed = store.commit(55U, scratch, 3U, {});
            assert((committed.code == Code::kOk) == (cut == 11U));
            if (cut == 12U) {
                assert(!store.readable());
            }
        }
        active.cutAfter = kNoCut;
        active.failAfterMeta = false;
        assert(fw::isOk(store.load(backend(active), scratch)));
        std::span<uint8_t> record;
        if (cut >= 11U) {
            assert(store.setVer() == 5U && store.list()[0].ver == 2U && store.list()[1].ver == 2U &&
                   store.list()[1].count == 0U && store.list()[3].ver == 1U);
            assert(fw::isOk(store.get(0U, scratch, record)) && std::ranges::equal(record, new0));
            assert(fw::isOk(store.get(3U, scratch, record)) && std::ranges::equal(record, new3));
            assert(store.begin(56U, 5U, 0U, 10U).code == Code::kOk);
            assert(store.commit(56U, scratch, 11U, {}).changed == 9U);
            assert(fw::isOk(store.load(backend(active), scratch)));
            assert(store.setVer() == 7U && store.list()[1].ver == 2U &&
                   store.list()[0].count == 0U && store.list()[3].count == 0U);
        } else {
            assert(store.setVer() == 2U && store.list()[0].ver == 1U && store.list()[1].ver == 1U &&
                   store.list()[3].count == 0U);
            assert(fw::isOk(store.get(0U, scratch, record)) &&
                   std::ranges::equal(record, kTriangle));
            assert(fw::isOk(store.get(1U, scratch, record)) && std::ranges::equal(record, old1));
        }
        assert(store.abort(55U, 100U).code == Code::kTxnInvalid);
    }
}

/** @brief 验证暂存不阻塞本地写、重试、超时、批内查重和数量前提。 */
void batchRulesCheck()
{
    Memory mem{};
    FenceStore store;
    std::array<uint8_t, 1048U> scratch{};
    assert(fw::isOk(store.load(backend(mem), scratch)));
    const FenceOp put0{Op::kPut, Src::kMqtt, 0U, 0U, kTriangle};
    const FenceOp put1{Op::kPut, Src::kMqtt, 1U, 0U, kTriangle};
    assert(store.begin(1U, 0U, 2U, 0U).code == Code::kOk);
    assert(store.begin(2U, 0U, 2U, 1U).code == Code::kBusy);
    assert(store.stage(1U, put0, scratch, 100U).code == Code::kOk);
    assert(store.stage(1U, put0, scratch, 101U).code == Code::kInvalid);
    assert(store.commit(1U, scratch, 102U, {}).code == Code::kTxnCountMismatch);
    assert(store.stage(1U, put1, scratch, 103U).code == Code::kOk);
    assert(store.commit(1U, scratch, 104U, {}).code == Code::kDuplicateName);
    assert(store.abort(1U, 105U).code == Code::kTxnInvalid);

    assert(store.begin(2U, 0U, 1U, 1000U).code == Code::kOk);
    assert(store.stage(2U, put0, scratch, 1100U).code == Code::kOk);
    assert(store.stage(2U, put1, scratch, 1200U).code == Code::kTxnCountMismatch);
    assert(store.apply({Op::kPut, Src::kConsole, 0U, {}, kTriangle}, scratch, {}).code ==
           Code::kOk);
    const auto conflict = store.commit(2U, scratch, 1300U, {});
    assert(conflict.code == Code::kVersionConflict && conflict.setVer == 1U);
    assert(store.abort(2U, 1400U).code == Code::kTxnInvalid);

    assert(store.begin(3U, 1U, 2U, UINT32_MAX - 99U).code == Code::kOk);
    assert(store.stage(3U, put1, scratch, 10U).code == Code::kOk);
    assert(store.stage(3U, put1, scratch, 59999U).code == Code::kInvalid);
    assert(store.commit(3U, scratch, 60009U, {}).code == Code::kTxnCountMismatch);
    assert(store.commit(3U, scratch, 60010U, {}).code == Code::kTxnInvalid);
    assert(store.begin(4U, 1U, 0U, 60011U).code == Code::kOk);
    assert(store.abort(4U, 60012U).code == Code::kOk);
    assert(store.abort(4U, 60013U).code == Code::kTxnInvalid);
}

/** @brief 验证真实 FenceModule 的异步执行、校时、事件、断线和报警周期。 @note 仅主机测试。 */
void mqttModuleCheck()
{
    using namespace app::mqtt;
    // 独立于旧 Nav 用例留下的槽，测试事件队列的首次有效进出。
    nvs_handle_t nvs{};
    assert(nvs_open(NVS_STORE_FENCE_NAMESPACE, NVS_READWRITE, &nvs) == ESP_OK);
    for (const char *key : kKeys) {
        const auto status = nvs_erase_key(nvs, key);
        assert(status == ESP_OK || status == ESP_ERR_NVS_NOT_FOUND);
    }
    assert(nvs_commit(nvs) == ESP_OK);
    nvs_close(nvs);
    s_app.radioMode = app::RadioMode::kWifiConfig;
    s_app.data.init();
    app::FenceModule module;
    s_now = 130000U;
    assert(fw::isOk(module.init()) && fw::isOk(module.start()));
    auto port = module.mqttPort([]() noexcept {
        if (s_mqtt_wake_request != nullptr) {
            assert(s_mqtt_wake_request->done.load(std::memory_order_acquire));
        }
        ++s_mqtt_wakes;
    });
    auto sample = [&](uint32_t now, int64_t latE9, bool valid) {
        s_now = now;
        app::data::GnssFix fix{};
        fix.fix = {.valid = valid, .latE9 = latE9, .lonE9 = 100000000, .updateMs = now};
        s_app.data.gnssFix.write(fix);
        module.poll(now);
    };
    FenceResult result;
    auto triangle = kTriangle;
    triangle[0] = 'Z';
    assert(
        fw::isOk(module.submit({app::fence::Op::kPut, Src::kConsole, 8U, {}, triangle}, result)) &&
        result.code == Code::kOk);
    const auto v0 = result.setVer;
    assert(
        fw::isOk(module.submit({app::fence::Op::kPut, Src::kConsole, 8U, {}, triangle}, result)) &&
        result.code == Code::kOk);
    assert(result.setVer == v0 + 1U);
    port.connected(port.ctx);
    DeviceState state{};
    Stamp stamp{};
    Event event{};
    port.snapshot(port.ctx, state, stamp, &event);
    assert(event.kind == EventKind::kChanged && event.setVer == v0 + 1U && event.slot == 8U);
    port.ackChanged(port.ctx, event.setVer);
    port.snapshot(port.ctx, state, stamp, &event);
    assert(event.kind == EventKind::kNone);

    Exchange edit;
    edit.reply.op = app::mqtt::Op::kProfileSet;
    edit.reply.slot = 0U;
    edit.edit = {app::fence::Op::kProfile, Src::kMqtt, 0U, module.store().getProfile().rev};
    edit.edit.profile = AlarmProfileEntry{3U, 0U, 101U, 0U};
    edit.epoch = 1796173200000ULL;
    edit.receivedMs = s_now;
    edit.timePresent = true;
    assert(pthread_mutex_init(&s_task.lock, nullptr) == 0);
    assert(pthread_cond_init(&s_task.cond, nullptr) == 0);
    s_task.notif = 0U;
    s_task.started = true;
    s_mqtt_wake_request = &edit;
    assert(port.post(port.ctx, edit) && !edit.done.load());
    assert(s_task.notif == 1U);
    Exchange busy;
    assert(!port.post(port.ctx, busy) && s_task.notif == 1U);
    assert(s_mqtt_wakes == 0U);
    sample(131000U, 2000000000, true);
    assert(edit.done.load() && edit.reply.code == 0U && s_mqtt_wakes == 1U);
    s_mqtt_wake_request = nullptr;
    port.snapshot(port.ctx, state, stamp, &event);
    assert(stamp.source == TimeSource::kServer && stamp.ms == edit.epoch + 1000U);
    sample(132000U, 2000000000, true);
    sample(133000U, 100000000, true);
    sample(134000U, 100000000, true);
    assert(s_pattern == app::indicator::PatternId::kCustom && s_mask == 1U &&
           s_custom.led.onMs == 50U && s_custom.led.offMs == 51U);
    bool found = false;
    for (unsigned i = 0U; i < kSlots; ++i) {
        port.snapshot(port.ctx, state, stamp, &event);
        if (event.kind == EventKind::kAlarm) {
            if (event.slot == 8U) {
                found = true;
                assert(event.enter && event.alarm && event.stamp.source == TimeSource::kServer &&
                       (event.position == Point{1000000, 1000000}));
            }
            // 未确认前重复窥视应返回同一条报警，仅 ackAlarm 后出队。
            Event again{};
            port.snapshot(port.ctx, state, stamp, &again);
            assert(again.kind == EventKind::kAlarm && again.seq == event.seq);
            port.ackAlarm(port.ctx, event.seq);
        }
    }
    assert(found);
    // 离线期间从围栏内离开产生的报警保留在 8 槽环形队列中，重连后仍可取回并确认出队。
    port.disconnect(port.ctx);
    sample(135000U, 2000000000, true);
    sample(136000U, 2000000000, true);
    port.connected(port.ctx);
    bool offlineExit = false;
    for (unsigned i = 0U; i < 8U; ++i) {
        port.snapshot(port.ctx, state, stamp, &event);
        if (event.kind != EventKind::kAlarm) {
            break;
        }
        if (event.slot == 8U && !event.enter) {
            offlineExit = true;
        }
        port.ackAlarm(port.ctx, event.seq);
    }
    assert(offlineExit);
    sample(137000U, 100000000, false);
    port.snapshot(port.ctx, state, stamp, &event);
    assert(event.kind == EventKind::kNone);

    Exchange begin;
    begin.reply.op = app::mqtt::Op::kBegin;
    begin.txn = 99U;
    begin.edit.ifVer = module.store().setVer();
    assert(port.post(port.ctx, begin));
    module.poll(s_now);
    assert(begin.done.load() && begin.reply.code == 0U);
    port.disconnect(port.ctx);
    port.connected(port.ctx);
    Exchange commit;
    commit.reply.op = app::mqtt::Op::kCommit;
    commit.txn = 99U;
    assert(port.post(port.ctx, commit));
    module.poll(s_now);
    assert(commit.done.load() && commit.reply.code == 8U);
    // CM680 室内冷启动默认年份 2080 不得覆盖服务器时间源；有效年份（如 2026）正常升级为 GNSS。
    s_now = 135500U;
    app::data::GnssFix coldUtc{};
    coldUtc.fix = {.utc = {.year = 2080U, .month = 1U, .day = 6U}, .updateMs = s_now};
    s_app.data.gnssFix.write(coldUtc);
    module.poll(s_now);
    port.snapshot(port.ctx, state, stamp, &event);
    assert(stamp.source == TimeSource::kServer);
    port.snapshot(port.ctx, state, stamp, &event);
    assert(stamp.source == TimeSource::kServer);
    s_now = 136000U;
    app::data::GnssFix validUtc{};
    validUtc.fix = {.utc = {.year = 2026U, .month = 12U, .day = 3U, .hour = 7U, .minute = 0U},
                    .updateMs = s_now};
    s_app.data.gnssFix.write(validUtc);
    module.poll(s_now);
    port.snapshot(port.ctx, state, stamp, &event);
    assert(stamp.source == TimeSource::kGnss);
    s_task.started = false;
    assert(pthread_cond_destroy(&s_task.cond) == 0);
    assert(pthread_mutex_destroy(&s_task.lock) == 0);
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
    assert(module.status().alarmTriggers == 0U);
    assert(s_pattern == app::indicator::PatternId::kFenceEnter && s_mask == 5U);
    assert(s_app.data.alarmState.read().level == 2U);
    s_failPlay = false;
    ++s_now;
    s_playDelay = 4U;
    module.poll(s_now); // 同一定位上直接重试，勿等下一个定位或 30 秒。
    s_playDelay = 0U;
    assert(s_playCalls == 2U);

    assert(module.status().alarmTriggers == 1U && module.status().lastAlarmLatencyMs == 5U &&
           module.status().maxAlarmLatencyMs == 5U &&
           module.status().lastCrossingLatencyMs == 105U &&
           module.status().maxCrossingLatencyMs == 105U);
    const auto fenceSnap = s_app.data.fenceAlarm.read();
    assert(fenceSnap.hasAlarm && fenceSnap.audible && fenceSnap.slot == 0U && fenceSnap.fixValid);
    for (uint32_t now = 206U; now < 300U; ++now) {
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
    assert(module.status().alarmTriggers == 1U);
    fix(25300U, false);
    assert(s_stopCalls == 1U && module.status().alarmState == proto::alarm::kStateNoFix &&
           s_app.data.alarmState.read().level == 0U);
    fix(25400U, true);
    assert(module.status().alarmSlot == kNoSlot);
    fix(25500U, true);
    assert(s_playCalls == 4U && module.status().alarmSlot == 0U);
    assert(module.status().alarmTriggers == 2U && module.status().lastAlarmLatencyMs == 0U &&
           module.status().maxAlarmLatencyMs == 5U &&
           module.status().lastCrossingLatencyMs == 100U &&
           module.status().maxCrossingLatencyMs == 105U);
    // 仅光模式 (mode=3)：本机 LED 报警保留，但 FenceAlarmSnapshot::audible=false 避免外置喇叭误响。
    FenceOp lightOnly{Op::kProfile, Src::kConsole, 1U};
    lightOnly.profile =
        AlarmProfileEntry{.mode = 3U, .sound = 2U, .blinkMs = kDefaultBlink, .motor = 0U};
    assert(fw::isOk(module.submit(lightOnly, result)) && result.code == Code::kOk);
    module.poll(s_now);
    const auto lightSnap = s_app.data.fenceAlarm.read();
    assert(lightSnap.hasAlarm && !lightSnap.audible && lightSnap.activeOutputs == 1U &&
           module.status().alarmSlot == 0U);
    // 零交集槽（记录 outputs 关完且重新定位判定为 kIn）不得作为赢家抢占槽 1 的有效出栏报警。
    FenceOp muteSlot0{Op::kPatch, Src::kConsole, 0U};
    muteSlot0.outputs = 0U;
    assert(fw::isOk(module.submit(muteSlot0, result)) && result.code == Code::kOk);
    fix(25600U, true);
    fix(25700U, true);
    assert(module.status().slots[0] == Inside::kIn && module.status().alarmSlot == 1U);
    // 恢复槽 0 与档案 1 并重新进入后，继续删除槽 0 回退槽 1 的验证。
    assert(fw::isOk(module.submit(profile, result)) && result.code == Code::kOk);
    FenceOp restoreSlot0{Op::kPatch, Src::kConsole, 0U};
    restoreSlot0.outputs = 7U;
    assert(fw::isOk(module.submit(restoreSlot0, result)) && result.code == Code::kOk);
    fix(25800U, true);
    fix(25900U, true);
    assert(module.status().alarmSlot == 0U);
    assert(fw::isOk(module.submit({Op::kDel, Src::kConsole, 0U}, result)) &&
           result.code == Code::kOk);
    module.poll(s_now);
    assert(s_pattern == app::indicator::PatternId::kFenceExit && module.status().alarmSlot == 1U);
    assert(module.status().alarmTriggers == 5U);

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

/** @brief 经实际 Nav 路由验证导入、修改、删除及手工草稿的延迟写和断连重试。 */
void navWriteCheck()
{
    auto &module = s_app.fence;
    const core::BtAddr phoneAddr{{3U, 2U, 1U, 4U, 5U, 6U}};
    Transport transport;
    core::LinkManager manager;
    manager.init(core::Policy::kConcurrent, {});
    core::AlarmSource alarm;
    core::DeviceInfo info;
    core::services::AlarmService alarmService{alarm, manager, info};
    core::services::PhoneCompatService phone;
    core::CommandRouter router;
    assert(fw::isOk(router.init(std::array{alarmService.table(), phone.table()})));
    core::navGsvReply() = {
        module.navBuffer(),
        [](core::SessionHandle handle, core::ReplyCredit &credit) noexcept {
            credit.generation = handle;
            credit.capacity = proto::kMaxFrame;
            return Status::kOk;
        },
        false,
        0U,
        &module,
        [](void *ctx, const proto::FrameView &frame, std::span<uint8_t> payload,
           core::DeferredHook &hook) noexcept {
            // 测试将路由绑定到真实 FenceModule。
            return static_cast<app::FenceModule *>(ctx)->nav(frame, payload, hook);
        },
    };
    core::LinkService link{transport, manager, router, alarmService};
    core::SessionHandle handle = 2U;
    link.onOpen(handle, phoneAddr, s_now);

    const auto send = [&](uint16_t id, uint8_t type, std::span<const uint8_t> payload,
                          bool delayed = false) {
        std::array<uint8_t, proto::kMaxFrame> wire{};
        size_t len{};
        assert(fw::isOk(proto::buildFrame(wire, id, 0U, type, payload, len)));
        transport.length = 0U;
        assert(link.onData(handle, std::span{wire}.first(len), s_now) == len);
        assert(link.paused(handle) == delayed && (transport.length == 0U) == delayed);
    };
    const auto checkAck = [&](uint16_t id, bool ok) {
        const uint8_t result = ok ? 1U : 2U;
        assert(!link.paused(handle) && transport.receiver == handle);
        assert(transport.length == proto::kHeaderLen + 2U + proto::kCrcLen);
        assert(transport.reply[proto::kOfsMsgId] == id &&
               transport.reply[proto::kOfsType] == proto::msg_type::kSetRes &&
               transport.reply[proto::kHeaderLen] == result &&
               transport.reply[proto::kHeaderLen + 1U] == result);
    };
    const auto set = [&](uint16_t id, std::span<const uint8_t> payload, bool ok, bool delayed) {
        send(id, proto::msg_type::kSet, payload, delayed);
        if (delayed) {
            link.pollDeferred(s_now);
        }
        checkAck(id, ok);
    };
    constexpr uint16_t kDetail = 0x61U;
    constexpr uint16_t kControl = 0x62U;
    const std::array<char, kNameBytes> name{'A'};
    const auto degreeMinutes = triangleWith({3112.06, 12130.0, 3112.06, 12131.0, 3113.26, 12130.0});
    set(kDetail, degreeMinutes, true, true);
    const uint8_t slot = module.store().find(name);
    assert(slot != kNoSlot && module.store().list()[slot].src == Src::kBt);
    const auto importVersion = module.store().list()[slot].ver;
    const auto invalidImport = triangleWith({3112.06, 12130.0, 3160.0, 12131.0, 3113.26, 12130.0});
    set(kDetail, invalidImport, false, true);
    assert(module.store().list()[slot].ver == importVersion);

    send(kDetail, proto::msg_type::kQuery, std::span{kTriangle}.first<kNameBytes>());
    const auto queried = std::span{transport.reply}.subspan(proto::kHeaderLen, 88U);
    assert(transport.length == proto::kHeaderLen + queried.size() + proto::kCrcLen);
    assert(queried[21] == 3U && readCoordinate(queried.subspan<32, 8>()) == 121.5);
    assert(std::ranges::equal(queried.subspan(24U, 16U), queried.last(16U)));
    std::array<uint8_t, 3U * kPointBytes> importedPoints{};
    std::ranges::copy(queried.subspan(kHeadBytes, importedPoints.size()), importedPoints.begin());

    FenceOp profile{Op::kPatch, Src::kConsole, slot};
    profile.fenceType = 3U;
    FenceResult result{};
    assert(fw::isOk(module.submit(profile, result)) && result.code == Code::kOk);
    const auto version = module.store().list()[slot].ver;

    std::array<uint8_t, 48> control{'A'};
    control[17] = 4U;
    control[18] = 2U;
    control[20] = 1U;
    auto unknown = control;
    unknown[0] = 'Z';
    set(kControl, unknown, false, true);
    for (size_t field : {16U, 18U, 19U, 20U, 21U}) {
        auto invalid = control;
        invalid[field] = 3U;
        set(kControl, invalid, false, false);
    }
    auto invalidWarn = control;
    invalidWarn[18] = 0U;
    set(kControl, invalidWarn, false, false);
    for (const uint8_t code : std::array<uint8_t, 2>{0U, 6U}) {
        auto invalid = control;
        invalid[17] = code;
        set(kControl, invalid, false, false);
    }
    set(kControl, std::span{control}.first(47U), false, false);
    assert(module.store().list()[slot].ver == version);

    send(kControl, proto::msg_type::kSet, control, true);
    assert(module.store().list()[slot].flags & 1U);
    link.pollDeferred(s_now);
    checkAck(kControl, true);
    assert(module.store().find(name) == slot && module.store().list()[slot].ver == version + 1U &&
           module.store().list()[slot].src == Src::kBt);
    std::span<uint8_t> record;
    assert(fw::isOk(module.get(slot, record)));
    const std::array<uint8_t, 5> settings{0U, 0U, 1U, 0U, 2U};
    assert(std::ranges::equal(record.subspan(16U, settings.size()), settings));
    assert(record[22] == 3U &&
           std::ranges::equal(record.first(kNameBytes), std::span{kTriangle}.first(kNameBytes)));
    assert(std::ranges::equal(record.subspan(kHeadBytes), importedPoints));
    control[17] = 5U;
    set(kControl, std::span{control}.first(17U), false, false);
    assert(module.store().find(name) == slot);
    set(kControl, std::span{control}.first(18U), true, true);
    assert(module.store().find(name) == kNoSlot);

    const auto fix = [](size_t index, uint32_t age, bool valid) {
        // 前二十点沿底边向东，后二十点沿顶边返回，避免首尾重合。
        const auto column = int64_t(index < 20U ? index : 39U - index);
        app::data::GnssFix sample{};
        ++s_now;
        sample.fix = {.valid = valid,
                      .latE9 = 31200000000LL + (index < 20U ? 0LL : 100000LL),
                      .lonE9 = 121300000000LL + column * 100000LL,
                      .updateMs = s_now - age};
        s_app.data.gnssFix.write(sample);
    };
    std::array<uint8_t, 48> start{'A'};
    start[16] = start[17] = start[18] = start[19] = start[21] = 1U;
    auto point = start;
    point[17] = 2U;
    std::ranges::fill(std::span{point}.subspan(32U), 0xffU); // 不应使用帧内坐标。
    auto finish = start;
    finish[17] = 3U;
    fix(0U, 0U, true);
    set(kControl, point, false, false); // 即使有定位，也须先开始。
    auto invalidStart = start;
    invalidStart[16] = 2U;
    set(kControl, invalidStart, false, false);
    set(kControl, start, true, false);
    fix(0U, 0U, false);
    set(kControl, point, false, false);
    fix(0U, 2001U, true);
    set(kControl, point, false, false);
    fix(0U, 2000U, true);
    set(kControl, point, true, false);
    set(kControl, point, true, false); // 定点末点相同，仍成功。
    link.onClose(handle);
    link.onOpen(++handle, phoneAddr, s_now);

    fix(kMaxPoints - 1U, 0U, true);
    auto wrongPoint = point;
    wrongPoint[0] = 'Z';
    set(kControl, wrongPoint, false, false);
    wrongPoint[0] = 0xffU;
    set(kControl, wrongPoint, false, false);
    wrongPoint[0] = 0U;
    wrongPoint[kNameBytes - 1U] = 'A';
    set(kControl, wrongPoint, false, false); // 首字节为零，但名称域非全零。

    auto unnamedPoint = point;
    std::ranges::fill(std::span{unnamedPoint}.first(kNameBytes), 0U);
    fix(1U, 0U, true);
    set(kControl, unnamedPoint, true, false); // 断连后以旧 App 的空名称续打。
    set(kControl, finish, false, false);
    for (size_t index = 2U; index < kMaxPoints; ++index) {
        fix(index, 0U, true);
        set(kControl, point, true, false);
    }
    fix(0U, 0U, true);
    set(kControl, point, false, false);
    auto wrongFinish = finish;
    wrongFinish[0] = 'Z';
    set(kControl, wrongFinish, false, false);
    assert(module.store().find(name) == kNoSlot); // 开始和加点期间无持久化。

    send(kControl, proto::msg_type::kSet, finish, true);
    link.onClose(handle);
    link.pollDeferred(s_now);
    assert(transport.length == 0U && module.store().find(name) == kNoSlot);
    link.onOpen(++handle, phoneAddr, s_now);
    nvs_shim_set_write_fail(ESP_ERR_NO_MEM);
    set(kControl, finish, false, true); // 重连后仍有草稿，NVS 失败可再次重试。
    nvs_shim_set_write_fail(ESP_OK);
    set(kDetail, kTriangle, true, true); // 同名槽可在草稿提交前出现。
    assert(module.store().find(name) == slot);
    set(kControl, finish, true, true);
    assert(module.store().find(name) == slot && module.store().list()[slot].count == kMaxPoints &&
           module.store().list()[slot].src == Src::kBt);
    assert(fw::isOk(module.get(slot, record)) && record.size() == kRecordBytes);
    const std::array<uint8_t, 6> draftSettings{1U, 1U, 0U, 1U, 1U, 40U};
    assert(std::ranges::equal(record.subspan(16U, draftSettings.size()), draftSettings));
    // 40 点跨越 workspace_ 与 scratch() 的交叠区，逐点验证搬移后的记录。
    for (size_t index = 0U; index < kMaxPoints; ++index) {
        const auto column = int32_t(index < 20U ? index : 39U - index);
        const Point expected{312000000 + (index < 20U ? 0 : 1000), 1213000000 + column * 1000};
        Point saved{};
        assert(readPoint(record.subspan(kHeadBytes), index, saved) && saved == expected);
    }
    set(kControl, point, false, false);
    set(kControl, finish, false, false);

    // 41 点度分记录含闭合点，归一后裁掉末点并经交叠工作区持久化。
    std::array<uint8_t, kRecordBytes + kPointBytes> closedImport{};
    std::ranges::copy(std::span{kTriangle}.first(kHeadBytes), closedImport.begin());
    closedImport[21] = static_cast<uint8_t>(kMaxPoints + 1U); // 41 点可用一个字节表示。
    const auto importPoints = std::span{closedImport}.subspan(kHeadBytes);
    for (size_t index = 0U; index < kMaxPoints; ++index) {
        const auto column = double(index < 20U ? index : 39U - index);
        const auto bytes = importPoints.subspan(index * kPointBytes);
        writeCoordinate(bytes.first<8>(), index < 20U ? 3100.0 : 3130.0);
        writeCoordinate(bytes.subspan<8, 8>(), 12100.0 + column * 3.0);
    }
    std::ranges::copy(importPoints.first(kPointBytes), importPoints.last(kPointBytes).begin());
    set(kDetail, closedImport, true, true);
    assert(fw::isOk(module.get(slot, record)) && record.size() == kRecordBytes);
    assert(record[21] == kMaxPoints && module.store().list()[slot].count == kMaxPoints);
    for (size_t index = 0U; index < kMaxPoints; ++index) {
        const auto column = int32_t(index < 20U ? index : 39U - index);
        const Point expected{index < 20U ? 310000000 : 315000000, 1210000000 + column * 500000};
        Point saved{};
        assert(readPoint(record.subspan(kHeadBytes), index, saved) && saved == expected);
    }

    // 满槽时可重开同名草稿，失败的开始请求须保留当前草稿。
    auto incoming = kTriangle;
    while (module.store().findFree() != kNoSlot) {
        ++incoming[0];
        set(kDetail, incoming, true, true);
    }
    auto newStart = start;
    newStart[0] = 'Z';
    set(kControl, start, true, false);
    for (size_t index : {10U, 11U, 12U}) {
        fix(index, 0U, true);
        set(kControl, point, true, false);
    }
    auto restart = start;
    restart[18] = 2U;
    set(kControl, restart, true, false);
    set(kControl, finish, false, false); // 二次开始已丢弃原来的三个点。
    fix(0U, 0U, true);
    set(kControl, point, true, false);
    set(kControl, invalidStart, false, false);
    fix(1U, 0U, true);
    set(kControl, point, true, false);
    set(kControl, newStart, false, false);
    fix(20U, 0U, true);
    set(kControl, point, true, false);
    set(kControl, finish, true, true);
    assert(fw::isOk(module.get(slot, record)) && record[20] == 2U && record[21] == 3U);
    const std::array expected{Point{312000000, 1213000000}, Point{312000000, 1213001000},
                              Point{312001000, 1213019000}};
    for (size_t index = 0U; index < expected.size(); ++index) {
        Point saved{};
        assert(readPoint(record.subspan(kHeadBytes), index, saved) && saved == expected[index]);
    }
    core::navGsvReply() = {};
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
    time.setServerEpoch(0U, 20U);
    assert(time.stamp(19U).source == TimeSource::kUptime);
    assert(time.stamp(21U).ms == 1U && time.stamp(21U).source == TimeSource::kServer);
}

/** @brief 验证瞬态 NVS 读错误不破坏已落盘围栏与元数据，恢复后重载完整还原。 */
void transientReadErrorCheck()
{
    Memory mem{};
    FenceStore store;
    std::array<uint8_t, kBlobBytes> scratch{};
    assert(fw::isOk(store.load(backend(mem), scratch)));
    auto other = kTriangle;
    other[0] = 'B';
    assert(store.apply({Op::kPut, Src::kConsole, 0U, {}, kTriangle}, scratch, {}).code ==
           Code::kOk);
    assert(store.apply({Op::kPut, Src::kConsole, 1U, {}, other}, scratch, {}).code == Code::kOk);
    const uint32_t savedVer = store.setVer();
    const auto snapshotData = mem.data;
    const auto snapshotSizes = mem.sizes;

    // 分别注入 meta 键读错、槽键读错与全局读错，确认不覆写底层介质。
    for (const char *badKey : {"meta", "s0", static_cast<const char *>(nullptr)}) {
        const size_t beforeMut = mem.mutations;
        mem.failReadKey = badKey;
        mem.failReadAll = (badKey == nullptr);
        const auto loadStatus = store.load(backend(mem), scratch);
        mem.failReadKey = nullptr;
        mem.failReadAll = false;
        // 瞬态读错时不得静默擦除或篡改底层存储。
        assert(mem.mutations == beforeMut);
        assert(mem.data == snapshotData && mem.sizes == snapshotSizes);
        (void)loadStatus;

        // 读错误恢复后冷启动重载，两条围栏与版本须完好无损。
        assert(fw::isOk(store.load(backend(mem), scratch)));
        assert(store.setVer() == savedVer);
        std::span<uint8_t> record;
        assert(fw::isOk(store.get(0U, scratch, record)) && std::ranges::equal(record, kTriangle));
        assert(fw::isOk(store.get(1U, scratch, record)) && std::ranges::equal(record, other));
    }
}

} // namespace

/** @brief CTest 入口。 @retval 0 所有断言通过。 @note 仅主机测试。 */
/** @brief DEV 断电注入点：键分类、参数解析、一次命中即解除。 */
void faultCheck()
{
    namespace fault = app::fence::fault;
    using fault::Key;
    using fault::When;
    assert(fault::classify("meta") == Key::kMeta);
    assert(fault::classify("pending") == Key::kPending);
    assert(fault::classify("s0") == Key::kSlot && fault::classify("t9") == Key::kSlot);
    assert(fault::classify("s") == Key::kNone && fault::classify("s10") == Key::kNone);
    assert(fault::classify("u1") == Key::kNone && fault::classify(nullptr) == Key::kNone);

    uint8_t armed = fault::kOff;
    assert(!fault::parse("during", "meta", armed) && armed == fault::kOff);
    assert(!fault::parse("before", "s0", armed) && !fault::parse(nullptr, "meta", armed));
    const char *when = nullptr;
    const char *key = nullptr;
    assert(!fault::describe(fault::kOff, when, key) && !fault::describe(7U, when, key));
    for (const char *w : fault::kWhenNames) {
        for (const char *k : fault::kKeyNames) {
            assert(fault::parse(w, k, armed) && armed != fault::kOff);
            assert(fault::describe(armed, when, key));
            assert(std::strcmp(when, w) == 0 && std::strcmp(key, k) == 0);
        }
    }

    // 单槽窗口 B：槽写完、meta 前；只在 before:meta 命中一次。
    assert(fault::parse("before", "meta", armed));
    fault::s_armed.store(armed);
    assert(!fault::take(When::kBefore, "pending"));
    assert(!fault::take(When::kAfter, "meta"));
    assert(!fault::take(When::kBefore, "s3"));
    assert(fault::take(When::kBefore, "meta"));
    assert(fault::s_armed.load() == fault::kOff && !fault::take(When::kBefore, "meta"));

    assert(fault::parse("after", "slot", armed));
    fault::s_armed.store(armed);
    assert(!fault::take(When::kBefore, "t4") && fault::take(When::kAfter, "t4"));
    fault::s_armed.store(fault::kOff);
}

int main()
{
    faultCheck();
    wireCheck();
    degreesMinutesCheck();
    linkCheck();
    storeCheck();
    validationCheck();
    failureCheck();
    migrationCheck();
    batchCutCheck();
    batchRulesCheck();
    transientReadErrorCheck();
    geoCheck();
    moduleCheck();
    navWriteCheck();
    mqttModuleCheck();
    timeCheck();
}
