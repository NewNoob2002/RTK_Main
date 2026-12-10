// 验证 EC600U UTC 解析及真实 AT 引擎中的查询、刷新、退避与排队。
// 单线程主机测试，输入和串口写出均在内存中模拟。
#include <array>
#include <cstring>
#include <limits>

#include "cellular/AtEngine.hpp"
#include "modules/net/CellTime.hpp"
#include "unity.h"

namespace {
using app::fence::CellTimeSample;
using app::net::CellTimeSync;
using app::net::parseQltsUtcMs;
using cellular::AtEngine;

constexpr uint64_t kEpochMs = 1796874153000U;
constexpr std::string_view kValidLine = "+QLTS: \"2026/12/10,03:42:33+32,0\"";
constexpr std::string_view kReply = "+QLTS: \"2026/12/10,03:42:33+32,0\"\r\nOK\r\n";
// 即使引擎的 URC 表声明 +QLTS，在途查询也应收到该响应。
constexpr std::array<std::string_view, 1> kUrcPrefixes{"+QLTS:"};

struct Harness {
    AtEngine engine{};
    CellTimeSync sync{};
    std::array<char, AtEngine::kCmdBytes> lastTx{};
    size_t lastSize{};
    unsigned writes{};
};

/** @brief 记录命令。 @param ctx: 测试对象。 @param bytes: 引擎写出的字节。 @retval 写出成功。 @note 仅主机测试。 */
bool writeHook(void *ctx, std::span<const uint8_t> bytes) noexcept
{
    auto &h = *static_cast<Harness *>(ctx);
    if (bytes.size() > h.lastTx.size()) {
        return false;
    }
    std::memcpy(h.lastTx.data(), bytes.data(), bytes.size());
    h.lastSize = bytes.size();
    ++h.writes;
    return true;
}

/** @brief 绑定模拟串口。 @param h: 测试对象。 @note 仅主机测试。 */
void bind(Harness &h)
{
    h.engine.bind({.ctx = &h, .write = &writeHook, .urcPrefixes = kUrcPrefixes});
}

/** @brief 向真实引擎注入串口字节。 @param h: 测试对象。 @param response: 原始文本。 @param now: 开机毫秒。 @note 仅主机测试。 */
void feed(Harness &h, std::string_view response, uint32_t now)
{
    h.engine.feed({reinterpret_cast<const uint8_t *>(response.data()), response.size()}, now);
}

/** @brief 检查最近发送的 AT 命令。 @param h: 测试对象。 @param expected: 含末尾 CR 的命令。 @note 仅主机测试。 */
void expectTx(const Harness &h, std::string_view expected)
{
    const std::string_view actual{h.lastTx.data(), h.lastSize};
    TEST_ASSERT_TRUE(actual == expected);
}

/** @brief 校验实机格式、可选元数据和公历边界。 @note 仅主机测试。 */
void testParse()
{
    TEST_ASSERT_EQUAL_UINT64(kEpochMs, parseQltsUtcMs(kValidLine).value_or(0U));
    TEST_ASSERT_EQUAL_UINT64(
        kEpochMs, parseQltsUtcMs("+QLTS:\"2026/12/10,03:42:33-20,1\"\t \r\n").value_or(0U));
    TEST_ASSERT_EQUAL_UINT64(kEpochMs,
                             parseQltsUtcMs("+QLTS: \"2026/12/10,03:42:33+32\"").value_or(0U));
    TEST_ASSERT_EQUAL_UINT64(kEpochMs,
                             parseQltsUtcMs("+QLTS:\"2026/12/10,03:42:33\"").value_or(0U));
    TEST_ASSERT_EQUAL_UINT64(kEpochMs,
                             parseQltsUtcMs("+QLTS:\"2026/12/10,03:42:33,1\"").value_or(0U));
    TEST_ASSERT_EQUAL_UINT64(1709164800000U,
                             parseQltsUtcMs("+QLTS: \"2024/02/29,00:00:00+56,0\"").value_or(0U));

    constexpr std::array kInvalid{
        "",
        "+QLTS:  ",
        "+QLTS: \"\"",
        "+QLTS: 2026/12/10,03:42:33",
        "+CCLK: \"2026/12/10,03:42:33\"",
        "+QLTS: \"2026/12/10,03:42:33",
        "+QLTS: \"2026/12/10,03:42:33\"extra",
        "+QLTS: \"2026-12/10,03:42:33\"",
        "+QLTS: \"2026/12/10, 3:42:33\"",
        "+QLTS: \"2026/12/10,03:42:6x\"",
        "+QLTS: \"2026/12/10,03:42:60\"",
        "+QLTS: \"2026/12/10,03:42:33+3\"",
        "+QLTS: \"2026/12/10,03:42:33+57\"",
        "+QLTS: \"2026/12/10,03:42:33-2x\"",
        "+QLTS: \"2026/12/10,03:42:33+32,12\"",
        "+QLTS: \"2026/12/10,03:42:33+32,x\"",
        "+QLTS: \"2025/02/29,00:00:00\"",
        "+QLTS: \"2023/12/31,23:59:59\"",
        "+QLTS: \"2080/01/01,00:00:00\"",
    };
    for (const auto *line : kInvalid) {
        TEST_ASSERT_FALSE_MESSAGE(parseQltsUtcMs(line).has_value(), line);
    }
}

/** @brief 首次驻网立即查询，并从 OK 时刻安排 6 小时刷新。 @note 仅主机测试。 */
void testFirstQueryAndRefresh()
{
    Harness h;
    bind(h);
    h.sync.poll(h.engine, 99U, false, false);
    TEST_ASSERT_EQUAL_UINT(0U, h.writes);
    h.sync.poll(h.engine, 100U, true, false);
    TEST_ASSERT_TRUE(h.sync.active());
    expectTx(h, "AT+QLTS=1\r");
    h.sync.poll(h.engine, 101U, true, false);
    TEST_ASSERT_EQUAL_UINT(1U, h.writes);

    feed(h, "+QLTS: \"2026/12/10,03:42:33+32,0\"\r\n", 110U);
    TEST_ASSERT_EQUAL_UINT32(0U, h.engine.stats().urcs);
    CellTimeSample sample{};
    TEST_ASSERT_FALSE(h.sync.takeSample(110U, sample));
    feed(h, "OK\r\n", 120U);
    TEST_ASSERT_FALSE(h.sync.active());
    constexpr uint64_t kAnchor = (uint64_t{1} << 32U) + 120U;
    TEST_ASSERT_TRUE(h.sync.takeSample(kAnchor, sample));
    TEST_ASSERT_TRUE(sample.valid);
    TEST_ASSERT_EQUAL_UINT64(kEpochMs, sample.epochMs);
    TEST_ASSERT_EQUAL_UINT64(kAnchor, sample.anchorUptimeMs);
    TEST_ASSERT_EQUAL_UINT32(1U, sample.seq);
    TEST_ASSERT_FALSE(h.sync.takeSample(kAnchor + 1U, sample));

    constexpr uint32_t kRefresh = 120U + CellTimeSync::kRefreshMs;
    h.sync.poll(h.engine, kRefresh - 1U, true, false);
    TEST_ASSERT_EQUAL_UINT(1U, h.writes);
    h.sync.poll(h.engine, kRefresh, true, false);
    TEST_ASSERT_EQUAL_UINT(2U, h.writes);
    feed(h, kReply, kRefresh + 10U);
    TEST_ASSERT_TRUE(h.sync.takeSample(kRefresh + 10U, sample));
    TEST_ASSERT_EQUAL_UINT32(2U, sample.seq);
}

/** @brief 空响应后退避 30 秒，含有效行但未等到 OK 时退避 2 分钟。 @note 仅主机测试，跨 32 位 tick 回绕。 */
void testRetry()
{
    Harness h;
    bind(h);
    constexpr uint32_t kStart = std::numeric_limits<uint32_t>::max() - 100U;
    constexpr uint32_t kEmptyDone = kStart + 20U;
    h.sync.poll(h.engine, kStart, true, false);
    feed(h, "+QLTS: \"\"\r\nOK\r\n", kEmptyDone);
    CellTimeSample sample{};
    TEST_ASSERT_FALSE(h.sync.takeSample(kEmptyDone, sample));

    constexpr uint32_t kFastRetry = kEmptyDone + CellTimeSync::kRetryFastMs;
    h.sync.poll(h.engine, kFastRetry - 1U, true, false);
    TEST_ASSERT_EQUAL_UINT(1U, h.writes);
    h.sync.poll(h.engine, kFastRetry, true, false);
    TEST_ASSERT_EQUAL_UINT(2U, h.writes);
    feed(h, "+QLTS: \"2026/12/10,03:42:33+32,0\"\r\n", kFastRetry + 1U);
    constexpr uint32_t kTimeout = kFastRetry + CellTimeSync::kCommandTimeoutMs;
    h.engine.poll(kTimeout - 1U);
    TEST_ASSERT_TRUE(h.sync.active());
    h.engine.poll(kTimeout);
    TEST_ASSERT_EQUAL_UINT32(1U, h.engine.stats().timeouts);
    TEST_ASSERT_FALSE(h.sync.active());
    TEST_ASSERT_FALSE(h.sync.takeSample(kTimeout, sample));

    constexpr uint32_t kSlowRetry = kTimeout + CellTimeSync::kRetrySlowMs;
    h.sync.poll(h.engine, kSlowRetry - 1U, true, false);
    TEST_ASSERT_EQUAL_UINT(2U, h.writes);
    h.sync.poll(h.engine, kSlowRetry, true, false);
    TEST_ASSERT_EQUAL_UINT(3U, h.writes);
    feed(h, kReply, kSlowRetry + 1U);
    TEST_ASSERT_TRUE(h.sync.takeSample(kSlowRetry + 1U, sample));
    TEST_ASSERT_EQUAL_UINT32(1U, sample.seq);
}

/** @brief 验证掉线保留样本、重新驻网复核、独占门控及断电清理。 @note 仅主机测试。 */
void testReconnectAndReset()
{
    Harness h;
    bind(h);
    h.sync.poll(h.engine, 100U, true, false);
    feed(h, kReply, 110U);
    h.sync.poll(h.engine, 120U, false, false);
    CellTimeSample sample{};
    TEST_ASSERT_TRUE(h.sync.takeSample(120U, sample));
    h.sync.poll(h.engine, 130U, true, true);
    TEST_ASSERT_FALSE(h.sync.active());
    TEST_ASSERT_EQUAL_UINT(1U, h.writes);
    h.sync.poll(h.engine, 140U, true, false);
    TEST_ASSERT_TRUE(h.sync.active());
    TEST_ASSERT_EQUAL_UINT(2U, h.writes);
    feed(h, kReply, 150U);

    h.sync.poll(h.engine, 151U, false, false);
    h.sync.poll(h.engine, 152U, true, false);
    TEST_ASSERT_TRUE(h.sync.active());
    feed(h, "+QLTS: \"2026/12/10,03:42:33+32,0\"\r\n", 155U);
    h.engine.powerDown(160U);
    h.sync.reset();
    TEST_ASSERT_FALSE(h.sync.active());
    TEST_ASSERT_FALSE(h.sync.takeSample(160U, sample));
    h.sync.poll(h.engine, 200U, true, false);
    expectTx(h, "AT+QLTS=1\r");
    feed(h, kReply, 210U);
    TEST_ASSERT_TRUE(h.sync.takeSample(210U, sample));
    TEST_ASSERT_EQUAL_UINT32(3U, sample.seq);
}

/** @brief 持续 QIRD 繁忙时，到饥饿上限才排队；满队列释放后重试提交。 @note 仅主机测试。 */
void testBusyQueue()
{
    Harness h;
    bind(h);
    constexpr uint32_t kDue = 100U;
    constexpr uint32_t kStarved = kDue + CellTimeSync::kStarveMs;
    constexpr cellular::AtCommand kQird{.text = "AT+QIRD=0,512",
                                        .timeoutMs = CellTimeSync::kStarveMs + 1000U};
    TEST_ASSERT_TRUE(h.engine.submit(kQird, kDue));
    h.sync.poll(h.engine, kDue, true, false);
    h.sync.poll(h.engine, kStarved - 1U, true, false);
    TEST_ASSERT_FALSE(h.sync.active());
    for (size_t index = 1U; index < AtEngine::kQueueDepth; ++index) {
        TEST_ASSERT_TRUE(h.engine.submit(kQird, kStarved - 1U));
    }
    h.sync.poll(h.engine, kStarved, true, false);
    TEST_ASSERT_FALSE(h.sync.active());

    feed(h, "OK\r\n", kStarved + 1U);
    TEST_ASSERT_TRUE(h.engine.busy());
    h.sync.poll(h.engine, kStarved + 1U, true, false);
    TEST_ASSERT_TRUE(h.sync.active());
    expectTx(h, "AT+QIRD=0,512\r");
    feed(h, "OK\r\n", kStarved + 2U);
    feed(h, "OK\r\n", kStarved + 3U);
    expectTx(h, "AT+QLTS=1\r");
    TEST_ASSERT_EQUAL_UINT(4U, h.writes);
    feed(h, kReply, kStarved + 4U);
    TEST_ASSERT_FALSE(h.sync.active());
}
} // namespace

/** @brief Unity 用例前置钩子。 @note 各测试独立初始化夹具。 */
void setUp() {}

/** @brief Unity 用例清理钩子。 @note 测试资源由用例作用域管理。 */
void tearDown() {}

/** @brief 运行蜂窝 UTC 测试。 @retval Unity 退出状态。 @note 仅主机测试。 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testParse);
    RUN_TEST(testFirstQueryAndRefresh);
    RUN_TEST(testRetry);
    RUN_TEST(testReconnectAndReset);
    RUN_TEST(testBusyQueue);
    return UNITY_END();
}
