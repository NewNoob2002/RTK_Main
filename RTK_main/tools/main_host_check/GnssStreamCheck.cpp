// P1 Rev B 主机回归：真实 BtLinkModule（CONFIG_RTK_GNSS_ENABLE=1）连接即推 NMEA、Nav 首帧关闭、
// Survey interval=0 query 不关闭、ALARM 不推、断连清零重连恢复与 supportedMask 交集。
// 线程：仅主机单线程测试，替换 SPP/NVS/RTOS 边界，不依赖硬件。

#include "AppContext.hpp"
#include "app/HardwareStatus.hpp"
#include "BestPosFixture.hpp"
#include "SppServer.h"
#include "SppServerPairing.h"
#include "SppServerReply.h"
#include "NvsStore.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "proto/Frame.hpp"
#include "proto/Bytes.hpp"
#include "rtos/EspStatus.hpp"
#include "modules/gnss/GnssKeys.hpp"
#include "modules/storage/StorageModule.hpp"
#include "modules/storage/StoreCatalog.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "cli/Out.hpp"
#include "nvs.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

namespace app {
namespace {
constinit AppContext s_stream_app{};
} // namespace

AppContext &appContext() noexcept
{
    return s_stream_app;
}

struct ModuleTestAccess {
    /** @brief 处理已收到的请求，跳过 poll() 的 GNSS 状态同步以检查初始化应答。
     *  @param link: 已初始化并在 wait() 中处理 SPP 事件的链路。
     *  @param nowMs: 当前测试时钟。 */
    static void drainRx(BtLinkModule &link, uint32_t nowMs) noexcept
    {
        link.drainRx(nowMs);
    }
};

bool AppContext::awaitBoot(BootTask, bool) noexcept
{
    return true;
}

/** @brief 隔离此测试未使用的基站配置加载。 @retval kOk。 */
fw::Result GnssModule::loadBaseRecord(void *, std::span<const uint8_t>) noexcept
{
    return fw::Result::kOk;
}

/** @brief 隔离此测试未使用的基站记录校验。 @retval true。 */
bool gnss_store::validBaseRecord(std::span<const uint8_t>) noexcept
{
    return true;
}

/** @brief 隔离此测试未使用的工厂解锁查询。 @retval false。 */
bool factoryUnlocked() noexcept
{
    return false;
}
} // namespace app

namespace {

uint32_t s_clock = 1000U;
int s_failures = 0;

struct FakeTxRecord {
    uint32_t handle = 0U;
    bool isStream = false;
    std::array<uint8_t, SPP_SERVER_REPLY_CAPACITY> bytes{};
    size_t len = 0U;
};

std::array<FakeTxRecord, 64U> s_tx_log{};
size_t s_tx_count = 0U;
uint32_t s_tx_serial = 1U;
size_t s_reply_space = SPP_SERVER_REPLY_CAPACITY;
spp_server_pull_fn s_pull = nullptr;
void *s_pull_ctx = nullptr;
uint32_t s_pull_handle = 0U;
std::array<std::array<uint8_t, 1024U>, 2U> s_rx_buf{};
std::array<size_t, 2U> s_rx_size{};
std::array<size_t, 2U> s_rx_ofs{};
std::array<spp_server_evt_t, 32U> s_events{};
size_t s_evt_size = 0U;
size_t s_evt_ofs = 0U;
uint32_t s_rx_wake_calls = 0U;

std::array<uint8_t, app::kGnssAppRingBytes> s_app_ring_buf{};
std::array<uint8_t, app::data::kGnssLatestTotalBytes> s_latest_buf{};

constexpr core::BtAddr kPhoneAddr{{0x11, 0x22, 0x33, 0x44, 0x55, 0x66}};
constexpr core::BtAddr kAlarmAddr{{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}};
constexpr uint32_t kDefaultNmeaMask = 0x79U; // GGA(0)|GST(3)|RMC(4)|GSA(5)|GSV(6)
constexpr uint16_t kDevInfo = 0x0001U;

/** @brief 断言辅助，记录失败行号与表达式。
 *  @param cond: 期望为真的条件。
 *  @param expr: 表达式文本。
 *  @param line: 行号。 */
void checkImpl(bool cond, const char *expr, int line) noexcept
{
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++s_failures;
    }
}

#define CHECK(expr) checkImpl((expr), #expr, __LINE__)

/** @brief 按句柄映射到 2 槽测试下标。
 *  @param handle: SPP 句柄。
 *  @retval 0 或 1；非法句柄返回 0。 */
size_t slotOf(uint32_t handle) noexcept
{
    return (handle == 2U) ? 1U : 0U;
}

/** @brief 重置所有伪 SPP 事件与收发记录。 */
void resetFakeSpp() noexcept
{
    s_tx_count = 0U;
    s_tx_serial = 1U;
    s_reply_space = SPP_SERVER_REPLY_CAPACITY;
    s_pull = nullptr;
    s_pull_ctx = nullptr;
    s_pull_handle = 0U;
    s_rx_size.fill(0U);
    s_rx_ofs.fill(0U);
    s_evt_size = 0U;
    s_evt_ofs = 0U;
    s_rx_wake_calls = 0U;
}

/** @brief 投递一个 SPP 事件到测试队列。
 *  @param evt: 待投递事件。 */
void pushEvent(const spp_server_evt_t &evt) noexcept
{
    if (s_evt_size < s_events.size()) {
        s_events[s_evt_size++] = evt;
    }
}

/** @brief 投递 OPEN 事件。
 *  @param handle: 会话句柄。
 *  @param addr: 对端蓝牙地址。 */
void pushOpen(uint32_t handle, const core::BtAddr &addr) noexcept
{
    spp_server_evt_t evt{};
    evt.type = SPP_SERVER_EVT_OPEN;
    evt.handle = handle;
    std::memcpy(evt.addr, addr.bytes.data(), core::kAddrLen);
    pushEvent(evt);
}

/** @brief 投递 CLOSE 事件。
 *  @param handle: 会话句柄。 */
void pushClose(uint32_t handle) noexcept
{
    spp_server_evt_t evt{};
    evt.type = SPP_SERVER_EVT_CLOSE;
    evt.handle = handle;
    // 真实驱动在 kLink 消费 CLOSE 之前已摘掉旧 generation 的回调。
    if (s_pull_handle == handle) {
        s_pull = nullptr;
    }
    pushEvent(evt);
}

/** @brief 组装一帧协议请求并喂入指定会话的 RX 缓冲。
 *  @param handle: 会话句柄。
 *  @param msgId: 消息 ID。
 *  @param sender: sender 字段（0x00=Nav，0x02=Survey，0x03=Alarm）。
 *  @param type: 帧类型（QUERY/SET/PUSH）。
 *  @param interval: 头部第 19 字节（订阅间隔）。
 *  @param payload: 负载字节视图。 */
void pushFrame(uint32_t handle, uint16_t msgId, uint8_t sender, uint8_t type, int8_t interval,
               std::span<const uint8_t> payload = {}) noexcept
{
    std::array<uint8_t, proto::kMaxFrame> wire{};
    size_t len = 0U;
    CHECK(fw::isOk(proto::buildFrame(wire, msgId, sender, type, payload, len)));
    wire[proto::kOfsInterval] = static_cast<uint8_t>(interval);
    // 修改 interval 后重算帧尾 CRC-32。
    const size_t crcOfs = len - proto::kCrcLen;
    const uint32_t crc = proto::crc32(std::span<const uint8_t>{wire.data(), crcOfs});
    for (size_t i = 0U; i < proto::kCrcLen; ++i) {
        wire[crcOfs + i] = static_cast<uint8_t>((crc >> (i * 8U)) & 0xFFU);
    }
    const size_t idx = slotOf(handle);
    if (s_rx_ofs[idx] == s_rx_size[idx]) {
        s_rx_ofs[idx] = 0U;
        s_rx_size[idx] = 0U;
    }
    CHECK((s_rx_size[idx] + len) <= s_rx_buf[idx].size());
    std::memcpy(s_rx_buf[idx].data() + s_rx_size[idx], wire.data(), len);
    s_rx_size[idx] += len;
    spp_server_evt_t evt{};
    evt.type = SPP_SERVER_EVT_DATA;
    evt.handle = handle;
    pushEvent(evt);
}

/** @brief 模拟 worker 在本轮可用的在途预算下连续拉取一条完整记录。
 * @param budget: 所有空闲写入槽的字节数。 @retval 本记录实际复制字节数。 */
size_t stepWorker(size_t budget = 4U * SPP_SERVER_MERGE_CAPACITY)
{
    if (s_pull == nullptr) {
        return 0U;
    }
    const size_t total = s_pull(s_pull_ctx, nullptr, budget);
    if (total > budget) {
        static_cast<void>(s_pull(s_pull_ctx, nullptr, 0U));
        return 0U;
    }
    for (size_t offset = 0U; offset < total;) {
        CHECK(s_tx_count < s_tx_log.size());
        auto &rec = s_tx_log[s_tx_count++];
        rec.handle = s_pull_handle;
        rec.isStream = true;
        rec.len = std::min(total - offset, size_t{SPP_SERVER_MERGE_CAPACITY});
        CHECK(s_pull(s_pull_ctx, rec.bytes.data(), rec.len) == rec.len);
        offset += rec.len;
    }
    return total;
}

/** @brief 推进虚拟时钟并执行一轮 wait(0) + poll()。
 *  @param stepMs: 推进毫秒数。 */
void stepLink(uint32_t stepMs = 20U) noexcept
{
    s_clock += stepMs;
    auto &bt = app::appContext().bt_link;
    bt.wait(0U);
    static_cast<void>(bt.poll(s_clock));
    while (stepWorker() != 0U) {
    }
}

/** @brief 初始化干净的测试上下文与 BtLinkModule。
 *  @param whitelistAlarm: 是否将 kAlarmAddr 预置到白名单。
 *  @param detectedModel: 链路初始化前已探测到的型号。 */
void initTestApp(bool whitelistAlarm, ::gnss::Model detectedModel = ::gnss::Model::kCm680) noexcept
{
    resetFakeSpp();
    auto &ctx = app::appContext();
    ctx.~AppContext();
    ::new (static_cast<void *>(&ctx)) app::AppContext{};
    ctx.bindContexts();
    ctx.data.init();
    CHECK(fw::isOk(ctx.data.initGnssBuffers(s_app_ring_buf, s_latest_buf)));

    app::SystemStatus sys{};
    sys.btReady = true;
    std::memcpy(sys.sn.data(), "1234", 5U);
    ctx.data.systemStatus.write(sys);
    app::GnssStatus gnss{};
    gnss.enabled = true;
    gnss.state = ::gnss::State::kRunning;
    gnss.model = detectedModel;
    gnss.supportedMask = 0x7fU;
    gnss.appliedMask = gnss.supportedMask;
    gnss.rxPeriodMs.fill(1000U);
    ctx.data.gnssStatus.write(gnss);

    app::LinkStatus link{};
    link.policy = core::Policy::kConcurrent;
    if (whitelistAlarm) {
        link.whitelistCount = 1U;
        link.whitelist[0] = kAlarmAddr;
    }
    ctx.data.linkStatus.write(link);

    CHECK(ctx.bt_link.init() == fw::Result::kOk);
}

/** @brief 解析 0x01 应答并校验偏移 56 处带零填充的模块型号。
 *  @param fromIdx: 本次查询前的发送记录数。
 *  @param expected: 预期的 8 字节字段。 */
void expectDeviceInfoModel(size_t fromIdx, const std::array<uint8_t, 8> &expected) noexcept
{
    CHECK(s_tx_count == fromIdx + 1U);
    if (s_tx_count != fromIdx + 1U) {
        return;
    }
    const auto &record = s_tx_log[fromIdx];
    CHECK(record.handle == 1U && !record.isStream);
    proto::FrameParser parser{};
    proto::FrameView reply{};
    bool gotFrame = false;
    for (const auto byte : std::span{record.bytes}.first(record.len)) {
        gotFrame |= parser.feed(byte, reply) == proto::ParseResult::kFrame;
    }
    CHECK(gotFrame && reply.msgId == kDevInfo && reply.sender == proto::sender::kDevice &&
          reply.type == proto::msg_type::kQueryRes && reply.payload.size() == core::kDevInfoLen);
    if (reply.payload.size() == core::kDevInfoLen) {
        CHECK(std::ranges::equal(reply.payload.subspan(56U, expected.size()), expected));
    }
}

/** @brief 验证 0x01 在初始化及链路轮询后的 GNSS 型号。 */
void testDeviceInfoGnssModel() noexcept
{
    initTestApp(false, ::gnss::Model::kUnknown);
    pushOpen(1U, kPhoneAddr);
    pushFrame(1U, kDevInfo, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    expectDeviceInfoModel(0U, {});

    app::appContext().data.gnssStatus.write({.model = ::gnss::Model::kCm680});
    const size_t txStart = s_tx_count;
    pushFrame(1U, kDevInfo, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    expectDeviceInfoModel(txStart, {'C', 'M', '6', '8', '0'});

    initTestApp(false, ::gnss::Model::kUm980);
    pushOpen(1U, kPhoneAddr);
    pushFrame(1U, kDevInfo, proto::sender::kApp, proto::msg_type::kQuery, 0);
    auto &link = app::appContext().bt_link;
    link.wait(0U);
    // 在首次 poll() 前取应答，确保型号来自 init()。
    app::ModuleTestAccess::drainRx(link, s_clock);
    expectDeviceInfoModel(0U, {'U', 'M', '9', '8', '0'});
}

/** @brief 统计自起点起发往指定会话的 stream 帧数量。
 *  @param fromIdx: 起始下标。
 *  @param handle: 目标句柄。
 *  @retval 匹配的 stream 发送条数。 */
size_t countStreamTx(size_t fromIdx, uint32_t handle) noexcept
{
    size_t count = 0U;
    for (size_t i = fromIdx; i < s_tx_count; ++i) {
        if (s_tx_log[i].isStream && (s_tx_log[i].handle == handle)) {
            ++count;
        }
    }
    return count;
}

/** @brief 场景 1：PHONE 连接即推 GGA/GST/RMC/GSA/GSV（零请求帧），断连清零，重连恢复。 */
void testConnectImmediatePushAndReconnect() noexcept
{
    initTestApp(false);
    auto &data = app::appContext().data;

    // 未连接前掩码为 0。
    CHECK(data.gnssAppSub.snapshot().activeMask == 0U);

    // PHONE 会话打开，不发送任何请求帧。
    pushOpen(1U, kPhoneAddr);
    stepLink();
    const auto sub1 = data.gnssAppSub.snapshot();
    CHECK(sub1.activeMask == kDefaultNmeaMask);
    for (const uint32_t period : sub1.periodsMs) {
        CHECK(period == 0U);
    }

    // 直接写入 GGA 与 GSV 到 App 环，无需请求帧即可经 SPP stream 推出。
    constexpr std::string_view kGga =
        "$GNGGA,123519.00,4807.038,N,01131.000,E,4,12,0.7,545.4,M,46.9,M,1.0,0000*62\r\n";
    constexpr std::string_view kGsv = "$GPGSV,1,1,04,01,40,083,46,02,17,308,41*74\r\n";
    const size_t txStart = s_tx_count;
    CHECK(data.gnssAppRing.write(
              static_cast<uint8_t>(::gnss::OutputMsg::kGga),
              std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(kGga.data()),
                                       kGga.size()}) == fw::Result::kOk);
    CHECK(data.gnssAppRing.write(
              static_cast<uint8_t>(::gnss::OutputMsg::kGsv),
              std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(kGsv.data()),
                                       kGsv.size()}) == fw::Result::kOk);
    stepLink();
    CHECK(countStreamTx(txStart, 1U) == 2U);
    CHECK(s_tx_log[txStart].len == kGga.size());
    CHECK(std::memcmp(s_tx_log[txStart].bytes.data(), kGga.data(), kGga.size()) == 0);
    CHECK(s_tx_log[txStart + 1U].len == kGsv.size());
    CHECK(std::memcmp(s_tx_log[txStart + 1U].bytes.data(), kGsv.data(), kGsv.size()) == 0);

    // 断开连接：掩码清零、残余清空。
    pushClose(1U);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == 0U);

    // 重连新会话（无任何请求帧）：自动恢复默认直传。
    pushOpen(2U, kPhoneAddr);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);
    const size_t txReconnect = s_tx_count;
    CHECK(data.gnssAppRing.write(
              static_cast<uint8_t>(::gnss::OutputMsg::kGga),
              std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(kGga.data()),
                                       kGga.size()}) == fw::Result::kOk);
    stepLink();
    CHECK(countStreamTx(txReconnect, 2U) == 1U);
}

/** @brief CLOSE 和复用同句柄的 OPEN 一起被 wait 消费，须重绑并清旧队列。 */
void testReconnectWithSameHandle() noexcept
{
    initTestApp(false);
    pushOpen(1U, kPhoneAddr);
    stepLink();
    auto &data = app::appContext().data;
    constexpr std::array<uint8_t, 3U> kOld{1U, 2U, 3U};
    constexpr std::array<uint8_t, 4U> kNew{4U, 5U, 6U, 7U};
    CHECK(fw::isOk(data.gnssAppRing.write(0U, kOld)));
    CHECK(data.baseRtcmRing.push(kOld));
    pushClose(1U);
    pushOpen(1U, kPhoneAddr);
    const size_t start = s_tx_count;
    stepLink();
    CHECK(s_tx_count == start);
    CHECK(s_pull != nullptr && s_pull_handle == 1U);
    CHECK(fw::isOk(data.gnssAppRing.write(0U, kNew)));
    CHECK(stepWorker() == kNew.size());
    CHECK(std::memcmp(s_tx_log[start].bytes.data(), kNew.data(), kNew.size()) == 0);
    CHECK(data.baseRtcmRing.push(kOld));
    CHECK(stepWorker() == kOld.size());
}

/** @brief 场景 2：Nav 首帧（sender==0x00）关闭默认直传，后续显式订阅正常生效。 */
void testNavFirstFrameDisablesDefaultPush() noexcept
{
    initTestApp(false);
    auto &data = app::appContext().data;

    pushOpen(1U, kPhoneAddr);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);

    // Nav 发送 0x01 查询帧（sender == 0x00）：默认直传立即关闭。
    pushFrame(1U, 0x0001U, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == 0U);

    // Nav 之后显式订阅 0x04（1 Hz）：按原逻辑开启 GGA 订阅。
    pushFrame(1U, 0x0004U, proto::sender::kApp, proto::msg_type::kQuery, 1);
    stepLink();
    const auto sub = data.gnssAppSub.snapshot();
    CHECK(sub.activeMask == (1U << 0U));
    CHECK(sub.periodsMs[0] == 1000U);

    // Nav 发送 0x04 interval=0：关闭显式订阅，掩码回到 0（默认直传保持关闭）。
    pushFrame(1U, 0x0004U, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == 0U);

    // 另一种顺序：Nav 连接后的首帧即为 0x04 interval=1（显式订阅），关闭默认直传且只保留 GGA。
    pushClose(1U);
    stepLink();
    pushOpen(2U, kPhoneAddr);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);
    pushFrame(2U, 0x0004U, proto::sender::kApp, proto::msg_type::kQuery, 1);
    stepLink();
    const auto navFirstSub = data.gnssAppSub.snapshot();
    CHECK(navFirstSub.activeMask == (1U << 0U));
    CHECK(navFirstSub.periodsMs[0] == 1000U);
}

/** @brief 场景 3：Survey interval=0 查询不关闭默认直传，显式订阅仍修改周期且不丢已入环 GGA。 */
void testSurveyIntervalZeroKeepsDefaultPush() noexcept
{
    initTestApp(false);
    auto &data = app::appContext().data;

    pushOpen(1U, kPhoneAddr);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);

    // Survey 发送 0x03（电池查询，sender == 0x02）及全部 GNSS 指令 interval=0 query：默认直传保持开启。
    pushFrame(1U, 0x0003U, proto::sender::kPanel, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);

    for (const uint16_t id : {0x0004U, 0x0005U, 0x0021U, 0x0022U, 0x0023U}) {
        pushFrame(1U, id, proto::sender::kPanel, proto::msg_type::kQuery, 0);
        stepLink();
        CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);
    }

    // 环内先写一条 GGA，再发 Survey 0x04 interval=2（2 Hz）：掩码不变，不丢已入环 GGA，且周期更新为 500 ms。
    constexpr std::string_view kGga =
        "$GNGGA,123520.00,4807.038,N,01131.000,E,4,12,0.7,545.4,M,46.9,M,1.0,0000*68\r\n";
    CHECK(data.gnssAppRing.write(
              static_cast<uint8_t>(::gnss::OutputMsg::kGga),
              std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(kGga.data()),
                                       kGga.size()}) == fw::Result::kOk);
    const size_t txBefore = s_tx_count;
    pushFrame(1U, 0x0004U, proto::sender::kPanel, proto::msg_type::kQuery, 2);
    stepLink();
    const auto sub = data.gnssAppSub.snapshot();
    CHECK(sub.activeMask == kDefaultNmeaMask);
    CHECK(sub.periodsMs[0] == 500U);
    CHECK(countStreamTx(txBefore, 1U) == 1U);

    // 再发 Survey 0x04 interval=0：默认直传依然不关闭，GGA 周期回到 0（沿用模块输出）。
    pushFrame(1U, 0x0004U, proto::sender::kPanel, proto::msg_type::kQuery, 0);
    stepLink();
    const auto subAfter = data.gnssAppSub.snapshot();
    CHECK(subAfter.activeMask == kDefaultNmeaMask);
    CHECK(subAfter.periodsMs[0] == 0U);
}

/** @brief 场景 4：ALARM 会话不推 NMEA；supportedMask 变化时与默认直传掩码取交集。 */
void testAlarmNoPushAndSupportedMaskIntersection() noexcept
{
    // 1. 白名单 ALARM 会话打开：不开启默认直传。
    initTestApp(true);
    auto &data = app::appContext().data;
    pushOpen(1U, kAlarmAddr);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == 0U);

    // 2. 随后 PHONE 打开并发布受限 supportedMask（不含 GST bit 3）：交集生效。
    pushOpen(2U, kPhoneAddr);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);

    app::GnssStatus st{};
    st.enabled = true;
    st.state = ::gnss::State::kRunning;
    st.family = ::gnss::Family::kOptisens;
    st.model = ::gnss::Model::kCm680;
    // 假设接收机不支持 GST(bit 3)：仅支持 GGA(0)|RMC(4)|GSA(5)|GSV(6) = 0x71。
    st.supportedMask = 0x71U;
    st.appliedMask = st.supportedMask;
    st.rxPeriodMs.fill(1000U);
    data.gnssStatus.write(st);
    stepLink();
    CHECK(data.gnssAppSub.snapshot().activeMask == 0x71U);

    // 3. 配对窗口内未知设备先作为 PHONE 连接，收到 0x41 HELLO 转为 ALARM 后立即关闭默认直传。
    initTestApp(false);
    auto &data2 = app::appContext().data;
    fw::Command pairCmd{};
    pairCmd.target = app::id(app::ModuleKind::kBtLink);
    pairCmd.verb = app::verb(app::LinkVerb::kPair);
    fw::CommandResult pairRes{};
    app::appContext().bt_link.onCommand(pairCmd, pairRes);
    CHECK(pairRes.status == fw::Result::kOk);

    pushOpen(1U, kAlarmAddr);
    stepLink();
    CHECK(data2.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);
    const std::array<uint8_t, 8U> helloPayload{};
    pushFrame(1U, 0x0041U, proto::sender::kAlarm, proto::msg_type::kPush, 0, helloPayload);
    stepLink();
    CHECK(data2.gnssAppSub.snapshot().activeMask == 0U);
}

/** @brief 解析替身记录中的产品应答。
 * @param rec: TX 记录。 @param parser: 复用解析器。 @param view: 结果。
 * @retval true 捕获一条完整应答。 */
bool decodeReply(const FakeTxRecord &rec, proto::FrameParser &parser,
                 proto::FrameView &view) noexcept
{
    parser.reset();
    for (size_t i = 0U; i < rec.len; ++i) {
        if (parser.feed(rec.bytes[i], view) == proto::ParseResult::kFrame) {
            return true;
        }
    }
    return false;
}

/** @brief 场景 5（Q1）：GGA 质量门控阻断时 0x04 query 回 02 02 且直传丢弃 GGA、照常推送 GSV。 */
void testGgaQualityGateQueryAndStream() noexcept
{
    initTestApp(false);
    auto &data = app::appContext().data;

    pushOpen(1U, kPhoneAddr);
    stepLink();

    constexpr std::string_view kGga =
        "$GNGGA,123519.00,4807.038,N,01131.000,E,4,12,0.7,545.4,M,46.9,M,1.0,0000*62\r\n";
    constexpr std::string_view kGsv = "$GPGSV,1,1,04,01,40,083,46,02,17,308,41*74\r\n";
    const std::span<const uint8_t> ggaBytes{reinterpret_cast<const uint8_t *>(kGga.data()),
                                            kGga.size()};
    const std::span<const uint8_t> gsvBytes{reinterpret_cast<const uint8_t *>(kGsv.data()),
                                            kGsv.size()};
    CHECK(data.gnssLatest.update(static_cast<uint8_t>(::gnss::OutputMsg::kGga), ggaBytes));

    // 1. 门控阻断：0x04 query 回 02 02；直传环中的 GGA 被丢弃，GSV 照常推出。
    data.ggaAllowedFlag.store(false, std::memory_order_release);
    const size_t txBeforeBlockStream = s_tx_count;
    CHECK(data.gnssAppRing.write(static_cast<uint8_t>(::gnss::OutputMsg::kGga), ggaBytes) ==
          fw::Result::kOk);
    CHECK(data.gnssAppRing.write(static_cast<uint8_t>(::gnss::OutputMsg::kGsv), gsvBytes) ==
          fw::Result::kOk);
    stepLink();
    CHECK(countStreamTx(txBeforeBlockStream, 1U) == 1U);
    CHECK(s_tx_log[txBeforeBlockStream].len == kGsv.size());
    CHECK(std::memcmp(s_tx_log[txBeforeBlockStream].bytes.data(), kGsv.data(), kGsv.size()) == 0);

    const size_t txBeforeBlockedQuery = s_tx_count;
    pushFrame(1U, 0x0004U, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count > txBeforeBlockedQuery);
    const auto &blockedReply = s_tx_log[txBeforeBlockedQuery];
    CHECK(!blockedReply.isStream);
    proto::FrameParser parser{};
    proto::FrameView blockedView{};
    CHECK(decodeReply(blockedReply, parser, blockedView));
    CHECK(blockedView.msgId == 0x0004U);
    CHECK(blockedView.payload.size() == 2U);
    CHECK((blockedView.payload[0] == 0x02U) && (blockedView.payload[1] == 0x02U));

    // 2. 门控放行：0x04 query 正常返回最新 GGA。
    data.ggaAllowedFlag.store(true, std::memory_order_release);
    const size_t txBeforeAllowedQuery = s_tx_count;
    pushFrame(1U, 0x0004U, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count > txBeforeAllowedQuery);
    const auto &allowedReply = s_tx_log[txBeforeAllowedQuery];
    CHECK(!allowedReply.isStream);
    proto::FrameView allowedView{};
    CHECK(decodeReply(allowedReply, parser, allowedView));
    CHECK(allowedView.msgId == 0x0004U);
    CHECK(allowedView.payload.size() == kGga.size());
    CHECK(std::memcmp(allowedView.payload.data(), kGga.data(), kGga.size()) == 0);
}

/** @brief 核对 GST 的默认流、按 sender 订阅流及即时查询。 */
void testNavGstSubscription() noexcept
{
    initTestApp(false);
    auto &data = app::appContext().data;
    constexpr auto kGst = static_cast<uint8_t>(gnss::OutputMsg::kGst);
    constexpr uint16_t kMsgId = 0x0021U;
    const std::span<const uint8_t> raw{reinterpret_cast<const uint8_t *>(gnss_test::kRawGst.data()),
                                       gnss_test::kRawGst.size()};
    const auto expectStream = [&](std::string_view expected, uint32_t stepMs = 20U) {
        const auto start = s_tx_count;
        CHECK(fw::isOk(data.gnssAppRing.write(kGst, raw)));
        stepLink(stepMs);
        CHECK(s_tx_count == start + 1U);
        const auto &tx = s_tx_log[start];
        CHECK(tx.isStream && tx.len == expected.size());
        CHECK(std::memcmp(tx.bytes.data(), expected.data(), expected.size()) == 0);
    };

    pushOpen(1U, kPhoneAddr);
    stepLink();
    data.gnssAccuracy.write({5U, app::data::GnssAccuracySource::kBestPos});
    expectStream(gnss_test::kRawGst);
    pushFrame(1U, kMsgId, proto::sender::kPanel, proto::msg_type::kQuery, 1);
    stepLink();
    expectStream(gnss_test::kRawGst);

    // reply credit 不足时，尚未派发的 Nav 请求不能改变已有 Survey 流。
    s_reply_space = 0U;
    pushFrame(1U, kMsgId, proto::sender::kApp, proto::msg_type::kQuery, 1);
    stepLink();
    expectStream(gnss_test::kRawGst);
    s_reply_space = SPP_SERVER_REPLY_CAPACITY;
    stepLink();
    expectStream(gnss_test::kRawGst);
    // 再次订阅时 activeMask 相同，仍需切换回 Survey 的原报文。
    pushFrame(1U, kMsgId, proto::sender::kPanel, proto::msg_type::kQuery, 1);
    stepLink();
    expectStream(gnss_test::kRawGst);
    pushFrame(1U, kMsgId, proto::sender::kApp, proto::msg_type::kQuery, 1);
    stepLink();
    expectStream(gnss_test::kRawGst, 301U);

    CHECK(data.gnssLatest.update(kGst, raw));
    const auto query = s_tx_count;
    pushFrame(1U, kMsgId, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count == query + 1U);
    CHECK(!s_tx_log[query].isStream &&
          s_tx_log[query].len == raw.size() + proto::kHeaderLen + proto::kCrcLen);
    CHECK(std::memcmp(s_tx_log[query].bytes.data() + proto::kHeaderLen, raw.data(), raw.size()) ==
          0);

    pushClose(1U);
    stepLink();
    pushOpen(1U, kPhoneAddr);
    stepLink();
    data.gnssAccuracy.write({5U, app::data::GnssAccuracySource::kBestPos});
    expectStream(gnss_test::kRawGst);
}

/** @brief 验证回调信用不足时取消租约，下一轮按原字节分块。 */
void testChunkedPull() noexcept
{
    initTestApp(false);
    pushOpen(1U, kPhoneAddr);
    stepLink();
    std::array<uint8_t, 2U * SPP_SERVER_MERGE_CAPACITY + 5U> sentence{};
    for (size_t i = 0; i < sentence.size(); ++i) {
        // 余数不超过 250，窄化无损。
        sentence[i] = static_cast<uint8_t>(i % 251U);
    }
    auto &data = app::appContext().data;
    constexpr auto kGsv = static_cast<uint8_t>(gnss::OutputMsg::kGsv);
    constexpr size_t kPrefixBytes = app::kGnssAppRingBytes - 10U;
    std::array<uint8_t, kPrefixBytes> prefix{};
    CHECK(fw::isOk(data.gnssAppRing.write(kGsv, prefix)));
    CHECK(stepWorker() == prefix.size());
    CHECK(fw::isOk(data.gnssAppRing.write(kGsv, sentence)));
    const auto first = s_tx_count;
    CHECK(stepWorker(2U * SPP_SERVER_MERGE_CAPACITY) == 0U && s_tx_count == first);
    CHECK(data.gnssAppRing.typedReaderStats(0U).base.records == 1U);
    CHECK(stepWorker(3U * SPP_SERVER_MERGE_CAPACITY) == sentence.size());
    CHECK(s_tx_count == first + 3U);
    size_t offset = 0U;
    for (size_t i = first; i < s_tx_count; ++i) {
        const auto &tx = s_tx_log[i];
        CHECK(tx.isStream && tx.handle == 1U);
        CHECK(std::memcmp(tx.bytes.data(), sentence.data() + offset, tx.len) == 0);
        offset += tx.len;
    }
    CHECK(offset == sentence.size());
}

/** @brief 验证 0x05 的快速订阅回执与未应用输出计划的拒绝行为。 */
void testAppliedOutputSubscription() noexcept
{
    initTestApp(false, gnss::Model::kUm982);
    pushOpen(1U, kPhoneAddr);
    stepLink();
    auto &data = app::appContext().data;
    auto status = data.gnssStatus.read();
    constexpr auto kSats = static_cast<size_t>(gnss::OutputMsg::kSatsInfo);
    constexpr uint16_t kId = 0x0005U;
    status.rxPeriodMs[kSats] = 3000U;
    const auto kBase = static_cast<uint8_t>(gnss::OutputMsg::kBaseInfo);
    const auto kNav = static_cast<uint8_t>(gnss::OutputMsg::kNavSat);
    status.supportedMask |= (1U << kBase) | (1U << kNav);
    data.gnssStatus.write(status);
    constexpr std::array<uint8_t, 3U> kUnsubscribed{0xB5U, 0x62U, 0x01U};
    CHECK(fw::isOk(data.gnssAppRing.write(kBase, kUnsubscribed)));
    CHECK(fw::isOk(data.gnssAppRing.write(kNav, kUnsubscribed)));
    proto::FrameParser parser{};
    proto::FrameView reply{};
    auto start = s_tx_count;
    pushFrame(1U, kId, proto::sender::kApp, proto::msg_type::kQuery, 2);
    stepLink();
    CHECK(s_tx_count == start + 1U);
    CHECK(decodeReply(s_tx_log[start], parser, reply));
    CHECK(reply.payload.size() == 2U && reply.payload[0] == 1U && reply.payload[1] == 1U);
    status.rxPeriodMs[kSats] = 0U;
    data.gnssStatus.write(status);
    start = s_tx_count;
    pushFrame(1U, kId, proto::sender::kApp, proto::msg_type::kQuery, 2);
    stepLink();
    CHECK(s_tx_count == start + 1U);
    CHECK(decodeReply(s_tx_log[start], parser, reply));
    CHECK(reply.payload.size() == 2U && reply.payload[0] == 2U && reply.payload[1] == 2U);
    CHECK((data.gnssAppSub.snapshot().activeMask & (1U << kSats)) == 0U);
}

/** @brief 重配期间沿用上一份模块周期，完成后才切到新掩码。 */
void testOutputReconfiguration() noexcept
{
    initTestApp(false);
    pushOpen(1U, kPhoneAddr);
    stepLink();
    auto &data = app::appContext().data;
    auto status = data.gnssStatus.read();
    const auto applied = status.appliedMask;
    status.state = gnss::State::kOutput;
    status.appliedMask = 0U;
    status.rxPeriodMs[0] = 0U;
    data.gnssStatus.write(status);
    constexpr std::array<uint8_t, 2U> kGga{8U, 9U};
    CHECK(fw::isOk(data.gnssAppRing.write(0U, kGga)));
    const auto start = s_tx_count;
    pushFrame(1U, 0x0004U, proto::sender::kPanel, proto::msg_type::kQuery, 2);
    stepLink();
    proto::FrameParser parser{};
    proto::FrameView reply{};
    CHECK(decodeReply(s_tx_log[start], parser, reply));
    CHECK(reply.payload.size() == 2U && reply.payload[0] == 1U && reply.payload[1] == 1U);
    CHECK(countStreamTx(start, 1U) == 1U);
    CHECK(data.gnssAppSub.snapshot().activeMask == kDefaultNmeaMask);

    status.state = gnss::State::kRunning;
    status.appliedMask = applied;
    ++status.outputSeq;
    data.gnssStatus.write(status);
    const auto finish = s_tx_count;
    pushFrame(1U, 0x0004U, proto::sender::kPanel, proto::msg_type::kQuery, 2);
    stepLink();
    CHECK(decodeReply(s_tx_log[finish], parser, reply));
    CHECK(reply.payload.size() == 2U && reply.payload[0] == 2U && reply.payload[1] == 2U);
    CHECK(data.gnssAppSub.snapshot().activeMask == (kDefaultNmeaMask & ~1U));
}

/** @brief 基站最大 RTCM3 帧分成 1024 + 5 B，期间生产者可继续写入。 */
void testBaseRtcmChunkedPull() noexcept
{
    initTestApp(false);
    pushOpen(1U, kPhoneAddr);
    stepLink();
    auto &ring = app::appContext().data.baseRtcmRing;
    std::array<uint8_t, app::data::BaseRtcmRing::kMaxFrameBytes> payload{};
    payload.fill(0x42U);
    constexpr std::array<uint8_t, 3U> kNext{0x63U, 0x73U, 0x83U};
    CHECK(ring.push(payload));
    CHECK(stepWorker(SPP_SERVER_MERGE_CAPACITY) == 0U);
    CHECK(s_pull != nullptr);
    if (s_pull == nullptr) {
        return;
    }
    CHECK(s_pull(s_pull_ctx, nullptr, 2U * SPP_SERVER_MERGE_CAPACITY) == payload.size());
    std::array<uint8_t, SPP_SERVER_MERGE_CAPACITY> first{};
    CHECK(s_pull(s_pull_ctx, first.data(), first.size()) == first.size());
    CHECK(ring.push(kNext));
    auto tail = std::span{payload}.subspan(first.size());
    std::array<uint8_t, 5U> last{};
    CHECK(s_pull(s_pull_ctx, last.data(), last.size()) == tail.size());
    CHECK(std::ranges::equal(first, std::span{payload}.first(first.size())));
    CHECK(std::ranges::equal(last, tail));
    CHECK(stepWorker() == kNext.size());
    CHECK(ring.nextLength() == 0U);
}

/** @brief 验证 Nav 0x0A 的缺快照、长帧长度与 CRC，以及大 credit 恢复。 */
void testNavGsvQuery() noexcept
{
    initTestApp(false);
    pushOpen(1U, kPhoneAddr);
    stepLink();

    const size_t start = s_tx_count;
    pushFrame(1U, 0x0AU, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count == start + 1U);
    const auto &missing = s_tx_log[start];
    CHECK(missing.len == proto::kHeaderLen + 2U + proto::kCrcLen);
    CHECK(missing.bytes[proto::kHeaderLen] == 2U && missing.bytes[proto::kHeaderLen + 1U] == 2U);

    gnss::SatTable table{};
    table.updateMs = s_clock;
    app::appContext().data.gnssSats.write(table);
    pushFrame(1U, 0x0AU, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count == start + 2U);
    CHECK(s_tx_log[start + 1U].bytes[proto::kHeaderLen] == '$');

    table.count = 32U;
    for (uint8_t i = 0; i < table.count; ++i) {
        table.sats[i] = {i < 16U ? gnss::Constellation::kGps : gnss::Constellation::kBeidou,
                         static_cast<uint8_t>(i + 1U),
                         30,
                         100,
                         45,
                         false};
    }
    app::appContext().data.gnssSats.write(table);
    s_reply_space = SPP_SERVER_REPLY_RESERVE;
    pushFrame(1U, 0x0AU, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count == start + 2U);

    s_reply_space = SPP_SERVER_REPLY_CAPACITY;
    stepLink();
    CHECK(s_tx_count == start + 3U);
    const auto &record = s_tx_log[start + 2U];
    CHECK(record.handle == 1U && !record.isStream && record.len > proto::kShortFrame &&
          record.len <= proto::kMaxFrame);
    if (record.len <= proto::kShortFrame) {
        return;
    }
    const auto wire = std::span{record.bytes}.first(record.len);
    CHECK(proto::ByteReader{wire.subspan(DEV_PROTO_OFS_MSG_LEN)}.u16() ==
          record.len - proto::kHeaderLen - proto::kCrcLen);
    CHECK(wire[DEV_PROTO_OFS_MSG_ID] == 0x0AU &&
          wire[DEV_PROTO_OFS_SENDER] == proto::sender::kDevice &&
          wire[DEV_PROTO_OFS_TYPE] == proto::msg_type::kQueryRes);
    CHECK(proto::ByteReader{wire.last(proto::kCrcLen)}.u32() ==
          proto::crc32(wire.first(wire.size() - proto::kCrcLen)));
    const std::string_view payload{reinterpret_cast<const char *>(wire.data() + proto::kHeaderLen),
                                   wire.size() - proto::kHeaderLen - proto::kCrcLen};
    CHECK(payload.starts_with("$GPGSV,4,1,16,") &&
          payload.find("$GBGSV,4,4,16,") != std::string_view::npos);

    s_reply_space = SPP_SERVER_REPLY_RESERVE;
    pushFrame(1U, 0x02U, proto::sender::kApp, proto::msg_type::kQuery, 0);
    stepLink();
    CHECK(s_tx_count == start + 4U);
    CHECK(s_tx_log[start + 3U].bytes[DEV_PROTO_OFS_MSG_ID] == 0x02U);
}

} // namespace

// -----------------------------------------------------------------------------
// 最小主机桩：替代 SPP、NVS、RTOS 时钟/临界区与日志输出。
// -----------------------------------------------------------------------------
namespace rtos {
uint32_t nowMs() noexcept
{
    return s_clock;
}

fw::Status fromEspErr(esp_err_t error) noexcept
{
    switch (error) {
    case ESP_OK:
        return fw::Status::kOk;
    case ESP_ERR_INVALID_ARG:
        return fw::Status::kInvalidArg;
    case ESP_ERR_INVALID_STATE:
        return fw::Status::kInvalidState;
    case ESP_ERR_NOT_FOUND:
        return fw::Status::kNotFound;
    case ESP_ERR_TIMEOUT:
        return fw::Status::kTimeout;
    case ESP_ERR_NO_MEM:
        return fw::Status::kNoSpace;
    default:
        return fw::Status::kIoError;
    }
}
} // namespace rtos

extern "C" {

void esp_restart(void) {}
uint32_t esp_log_timestamp(void)
{
    return s_clock;
}
const char *esp_err_to_name(esp_err_t code)
{
    return code == ESP_OK ? "OK" : "ERR";
}
esp_err_t esp_task_wdt_reset(void)
{
    return ESP_OK;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return nullptr;
}
void spp_server_set_trace_hook(spp_server_trace_fn) {}

bool spp_server_poll_event(spp_server_evt_t *evt, uint32_t)
{
    if (s_evt_ofs >= s_evt_size) {
        return false;
    }
    *evt = s_events[s_evt_ofs++];
    return true;
}

bool spp_server_rx_ready(uint32_t handle)
{
    const size_t idx = slotOf(handle);
    return s_rx_ofs[idx] < s_rx_size[idx];
}

size_t spp_server_read(uint32_t handle, uint8_t *buf, size_t max_len)
{
    const size_t idx = slotOf(handle);
    const size_t avail = s_rx_size[idx] - s_rx_ofs[idx];
    const size_t take = std::min(avail, max_len);
    if (take > 0U) {
        std::memcpy(buf, s_rx_buf[idx].data() + s_rx_ofs[idx], take);
        s_rx_ofs[idx] += take;
    }
    return take;
}

void spp_server_set_rx_wake_hook(spp_server_rx_wake_fn, void *)
{
    ++s_rx_wake_calls;
}

void spp_server_set_pair_query(spp_server_pair_query_t) {}

/** @brief 模拟 GAP 投递结果。 @param paused: 目标扫描模式。 @retval SDK 投递结果。 */
extern "C" esp_err_t spp_server_scan_pause(bool paused)
{
    static_cast<void>(paused);
    return ESP_OK;
}

esp_err_t spp_server_disconnect(uint32_t)
{
    return ESP_OK;
}

esp_err_t spp_server_write(uint32_t handle, const uint8_t *data, size_t len, uint32_t)
{
    if ((s_tx_count < s_tx_log.size()) && (len <= s_tx_log[s_tx_count].bytes.size())) {
        auto &rec = s_tx_log[s_tx_count++];
        rec.handle = handle;
        rec.isStream = false;
        rec.len = len;
        std::memcpy(rec.bytes.data(), data, len);
    }
    return ESP_OK;
}

esp_err_t spp_server_reply_reserve(uint32_t handle, spp_server_tx_token_t *out)
{
    return spp_server_reply_reserve_bytes(handle, SPP_SERVER_REPLY_RESERVE, out);
}

esp_err_t spp_server_reply_reserve_bytes(uint32_t handle, size_t len, spp_server_tx_token_t *out)
{
    if (len > s_reply_space) {
        return ESP_ERR_TIMEOUT;
    }
    out->generation = handle;
    out->capacity = static_cast<uint16_t>(len);
    out->serial = s_tx_serial++;
    out->slot = static_cast<uint8_t>(slotOf(handle));
    out->channel = 0U;
    return ESP_OK;
}

bool spp_server_reply_ready(uint32_t)
{
    return s_reply_space >= SPP_SERVER_REPLY_RESERVE;
}

esp_err_t spp_server_set_pull(uint32_t handle, spp_server_pull_fn pull, void *ctx)
{
    s_pull = pull;
    s_pull_ctx = ctx;
    s_pull_handle = handle;
    return ESP_OK;
}

void spp_server_pull_wake() {}

esp_err_t spp_server_tx_commit(const spp_server_tx_token_t *token, const uint8_t *data, size_t len)
{
    if (len > token->capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    if ((s_tx_count < s_tx_log.size()) && (len <= s_tx_log[s_tx_count].bytes.size())) {
        auto &rec = s_tx_log[s_tx_count++];
        rec.handle = token->generation;
        rec.isStream = (token->channel == 1U);
        rec.len = len;
        std::memcpy(rec.bytes.data(), data, len);
    }
    return ESP_OK;
}

esp_err_t spp_server_tx_commit2(const spp_server_tx_token_t *token, const uint8_t *a, size_t aLen,
                                const uint8_t *b, size_t bLen)
{
    if ((s_tx_count < s_tx_log.size()) && ((aLen + bLen) <= s_tx_log[s_tx_count].bytes.size())) {
        auto &rec = s_tx_log[s_tx_count++];
        rec.handle = token->generation;
        rec.isStream = (token->channel == 1U);
        rec.len = aLen + bLen;
        std::memcpy(rec.bytes.data(), a, aLen);
        std::memcpy(rec.bytes.data() + aLen, b, bLen);
    }
    return ESP_OK;
}

void spp_server_tx_cancel(const spp_server_tx_token_t *) {}

esp_err_t spp_server_push_latest(uint32_t, const uint8_t *, size_t)
{
    return ESP_OK;
}

void spp_server_tx_stats(spp_server_tx_stats_t *out)
{
    *out = {};
}

void spp_server_rx_stats(spp_server_rx_stats_t *out)
{
    *out = {};
}

esp_err_t nvs_store_init(void)
{
    return ESP_OK;
}
esp_err_t nvs_store_get_sn(char *, size_t)
{
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_store_set_sn(const char *)
{
    return ESP_OK;
}
esp_err_t nvs_store_get_whitelist(uint8_t (*)[6], size_t, size_t *outCount)
{
    *outCount = 0U;
    return ESP_OK;
}
esp_err_t nvs_store_set_whitelist(const uint8_t (*)[6], size_t)
{
    return ESP_OK;
}
esp_err_t nvs_store_get_alarms(uint8_t (*)[6], size_t, size_t *outCount)
{
    *outCount = 0U;
    return ESP_OK;
}
esp_err_t nvs_store_set_alarms(const uint8_t (*)[6], size_t)
{
    return ESP_OK;
}
esp_err_t nvs_store_erase_user(void)
{
    return ESP_OK;
}
esp_err_t nvs_store_erase_factory(void)
{
    return ESP_OK;
}

void vTaskDelay(uint32_t) {}

} // extern "C"

/** @brief 黄金对比 StoreCatalog 中 gnss.config 与 gnss.base 的控制台显示行。 */
void testStoreCatalogGnssGolden()
{
    using namespace app;
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    CHECK(nvs_erase_all(nvs) == ESP_OK && nvs_commit(nvs) == ESP_OK);

    const auto findGroup = [](std::string_view name) {
        const auto it = std::ranges::find(storeCatalog(), name, &StoreGroup::name);
        CHECK(it != storeCatalog().end());
        return it;
    };
    const auto cfgGroup = findGroup("gnss.config");
    const auto formatLine = [](const store::StoreGroupReader &reader, size_t idx) {
        std::array<char, store::kKeyLineBytes> buf{};
        reader.format(buf, idx);
        return std::string{buf.data()};
    };

    {
        const store::StoreGroupReader defCfg(*cfgGroup);
        CHECK(formatLine(defCfg, 0U) ==
              "  rate           = default       GNSS position output rate (Hz: 1/2/5/10/20)");
        CHECK(formatLine(defCfg, 2U) ==
              "  out            = default       GNSS receiver output overrides (blob v2)");
        CHECK(formatLine(defCfg, 5U) == "  baud           = default       GNSS receiver UART baud");
    }

    auto out = data::GnssOutConfig::defaults();
    CHECK(fw::isOk(out.set(gnss::outputMsgId(gnss::OutputMsg::kGga), 5000U)));
    gnss_store::ConfigRecord cfgRec{};
    cfgRec.rate = 5U;
    cfgRec.gsv = 0U;
    cfgRec.ggaGate = 1U;
    cfgRec.ggaMinSats = 12U;
    size_t outLen = 0U;
    CHECK(fw::isOk(out.encode(cfgRec.out, outLen)));
    cfgRec.outLen = static_cast<uint8_t>(outLen);
    const auto cfgBytes = std::bit_cast<std::array<uint8_t, sizeof(cfgRec)>>(cfgRec);
    CHECK(nvs_set_blob(nvs, "cfg_v1", cfgBytes.data(), cfgBytes.size()) == ESP_OK);
    CHECK(nvs_set_u32(nvs, "baud", 460800U) == ESP_OK);
    CHECK(nvs_commit(nvs) == ESP_OK);

    {
        const store::StoreGroupReader savedCfg(*cfgGroup);
        std::array<char, 32U> outBlobText{};
        (void)std::snprintf(outBlobText.data(), outBlobText.size(), "blob(%zuB)", outLen);
        std::array<char, store::kKeyLineBytes> wantOut{};
        (void)std::snprintf(wantOut.data(), wantOut.size(), "  %-14s = %-12s  %s", "out",
                            outBlobText.data(), "GNSS receiver output overrides (blob v2)");
        CHECK(formatLine(savedCfg, 0U) ==
              "  rate           = 5             GNSS position output rate (Hz: 1/2/5/10/20)");
        CHECK(formatLine(savedCfg, 1U) ==
              "  gsv            = 0             GSV satellite view output (0/1)");
        CHECK(formatLine(savedCfg, 2U) == std::string{wantOut.data()});
        CHECK(formatLine(savedCfg, 3U) ==
              "  gga_gate       = 1             GGA quality gate enable (0/1)");
        CHECK(formatLine(savedCfg, 4U) ==
              "  gga_min_sats   = 12            GGA quality gate minimum satellites (0-40)");
        CHECK(formatLine(savedCfg, 5U) ==
              "  baud           = 460800        GNSS receiver UART baud");
    }

    // 损坏 cfg_v1 整组显示 error（与缺失时的 default 区分），独立的 gnss/baud 不受影响。
    auto badCfg = cfgRec;
    badCfg.rate = 3U;
    const auto badBytes = std::bit_cast<std::array<uint8_t, sizeof(badCfg)>>(badCfg);
    CHECK(nvs_set_blob(nvs, "cfg_v1", badBytes.data(), badBytes.size()) == ESP_OK);
    {
        const store::StoreGroupReader badReader(*cfgGroup);
        CHECK(formatLine(badReader, 0U) ==
              "  rate           = error         GNSS position output rate (Hz: 1/2/5/10/20)");
        CHECK(formatLine(badReader, 5U) ==
              "  baud           = 460800        GNSS receiver UART baud");
    }

    // 恢复有效 cfg_v1 + base_v1，经真实 config gnss CLI 处理器验证完整控制台文本输出。
    CHECK(nvs_set_blob(nvs, "cfg_v1", cfgBytes.data(), cfgBytes.size()) == ESP_OK);
    gnss_store::BaseRecord baseRec{};
    baseRec.mode = static_cast<uint8_t>(WorkModeKind::kBase);
    baseRec.baseType = static_cast<uint8_t>(BaseType::kFixed);
    baseRec.svyS = {0x7BU, 0x00U};
    baseRec.svyAccCm = {0xC2U, 0x01U};
    baseRec.svyToS = {0x58U, 0x02U};
    baseRec.msm = GnssBaseConfig::kMsm7;
    size_t rtcmLen = 0U;
    CHECK(GnssBaseConfig::defaults().encodeRtcmOut(baseRec.rtcmOut, rtcmLen));
    const auto baseBytes = std::bit_cast<std::array<uint8_t, sizeof(baseRec)>>(baseRec);
    CHECK(nvs_set_blob(nvs, "base_v1", baseBytes.data(), baseBytes.size()) == ESP_OK);
    {
        static std::string sConsoleOut;
        sConsoleOut.clear();
        cli::setOutSink(
            +[](const char *text, size_t len) noexcept { sConsoleOut.append(text, len); }, false);
        char cmdName[] = "config";
        char groupName[] = "gnss";
        std::array<char *, 2U> argv{cmdName, groupName};
        const auto &cfgCmd = configCmds().front();
        CHECK(cfgCmd.handler(cfgCmd.ctx, static_cast<int>(argv.size()), argv.data()) == 0);
        cli::setOutSink(nullptr, false);
        CHECK(sConsoleOut.find(
                  "[gnss.config] GNSS user settings\n"
                  "  rate           = 5             GNSS position output rate (Hz: 1/2/5/10/20)\n"
                  "  gsv            = 0             GSV satellite view output (0/1)\n") !=
              std::string::npos);
        CHECK(sConsoleOut.find(
                  "  gga_gate       = 1             GGA quality gate enable (0/1)\n"
                  "  gga_min_sats   = 12            GGA quality gate minimum satellites (0-40)\n"
                  "  baud           = 460800        GNSS receiver UART baud\n") !=
              std::string::npos);
        CHECK(sConsoleOut.find(
                  "[gnss.base] GNSS work mode & base settings\n"
                  "  mode           = 1 (base)      GNSS work mode (0=rover, 1=base, 2=smartbase)\n"
                  "  base_type      = 1 (fixed)     Base position source (0=survey, 1=fixed)\n"
                  "  svy_s          = 123           Survey-in minimum duration (s)\n"
                  "  svy_acc_cm     = 450           Survey-in accuracy threshold (cm)\n"
                  "  svy_to_s       = 600           Survey-in total timeout (s)\n"
                  "  fix_lat        = blob(8B)      Fixed base latitude (int64 LE 1e-9 deg)\n"
                  "  fix_lon        = blob(8B)      Fixed base longitude (int64 LE 1e-9 deg)\n"
                  "  fix_h_mm       = blob(4B)      Fixed base ellipsoidal height (int32 LE mm)\n"
                  "  rtcm_out       = blob(14B)     Base RTCM3 output rates (14B blob v1)\n"
                  "  msm            = 7             Base MSM version (4 or 7)\n") !=
              std::string::npos);

        // 损坏 cfg_v1 后 config gnss 文本输出应显示 error，而非 default。
        CHECK(nvs_set_blob(nvs, "cfg_v1", badBytes.data(), badBytes.size()) == ESP_OK);
        sConsoleOut.clear();
        cli::setOutSink(
            +[](const char *text, size_t len) noexcept { sConsoleOut.append(text, len); }, false);
        CHECK(cfgCmd.handler(cfgCmd.ctx, static_cast<int>(argv.size()), argv.data()) == 0);
        cli::setOutSink(nullptr, false);
        CHECK(
            sConsoleOut.find(
                "[gnss.config] GNSS user settings\n"
                "  rate           = error         GNSS position output rate (Hz: 1/2/5/10/20)\n") !=
            std::string::npos);
    }
    CHECK(nvs_erase_all(nvs) == ESP_OK && nvs_commit(nvs) == ESP_OK);
    nvs_close(nvs);
}

/**
 * @brief 验证 GNSS 型号晚于启动探测到后 readHardwareReport() 立即反映 kGnssMismatch
 * @note 单线程主机测试，CONFIG_RTK_GNSS_ENABLE=1，非 ISR。
 */
void testGnssLateHardwareReport()
{
    using namespace app;
    using app::board::PnFlag;

    auto &ctx = appContext();
    ctx.boardProfile = board::byId(board::BoardId::kP2V141);
    ctx.data.init();
    core::PhonePn pn{};
    std::memcpy(pn.data(), "1221160300112", 13U); // P2 + UM980 + EC600 + OLED
    ctx.data.phonePn.write(pn);
    ctx.data.netStatus.write(cellular::LinkSnapshot{.phase = cellular::Phase::kReady});
    ctx.data.uiEvents.setOledActive(true);

    // 探测完成前 gnssStatus.model == kUnknown，不应报 GNSS 不符。
    GnssStatus gs{};
    gs.model = ::gnss::Model::kUnknown;
    ctx.data.gnssStatus.write(gs);
    const auto before = readHardwareReport(ctx.data);
    CHECK(before.flags == static_cast<uint8_t>(PnFlag::kReported));

    // 探测到实际为 K803（与 PN 中的 16=UM980 不符）后立即置 kGnssMismatch。
    gs.model = ::gnss::Model::kK803;
    ctx.data.gnssStatus.write(gs);
    const auto mismatch = readHardwareReport(ctx.data);
    CHECK(mismatch.flags ==
          (static_cast<uint8_t>(PnFlag::kReported) | static_cast<uint8_t>(PnFlag::kGnssMismatch)));

    // 探测到 UM980 时恢复相符。
    gs.model = ::gnss::Model::kUm980;
    ctx.data.gnssStatus.write(gs);
    const auto matched = readHardwareReport(ctx.data);
    CHECK(matched.flags == static_cast<uint8_t>(PnFlag::kReported));
}

namespace app {
/** @brief 本测试不链接 NetModule，空实现 wake 替身。 */
void NetModule::wake() noexcept {}
} // namespace app

int main()
{
    testConnectImmediatePushAndReconnect();
    testReconnectWithSameHandle();
    testNavFirstFrameDisablesDefaultPush();
    testDeviceInfoGnssModel();
    testSurveyIntervalZeroKeepsDefaultPush();
    testAlarmNoPushAndSupportedMaskIntersection();
    testGgaQualityGateQueryAndStream();
    testNavGstSubscription();
    testChunkedPull();
    testAppliedOutputSubscription();
    testOutputReconfiguration();
    testBaseRtcmChunkedPull();
    testNavGsvQuery();
    testStoreCatalogGnssGolden();
    testGnssLateHardwareReport();
    if (s_failures != 0) {
        std::fprintf(stderr, "GnssStreamCheck: %d failure(s)\n", s_failures);
        return 1;
    }
    return 0;
}
