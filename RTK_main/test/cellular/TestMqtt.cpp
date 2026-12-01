// N3a 主机转录与 JSON 测试。单线程，用假 UART 与单调时钟推进 AT。
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "modules/net/MqttClient.hpp"
#include "unity.h"

namespace {
using app::mqtt::State;

struct Modem {
    cellular::AtEngine at;
    app::mqtt::Client mqtt;
    app::mqtt::Config cfg;
    std::vector<std::string> wire;
    uint32_t now = 10U;
    bool ready = true;
    bool enabled = true;

    /** @brief 转录发送数据。 @param ctx: 假模块。 @param bytes: 数据。 @retval 成功。 */
    static bool write(void *ctx, std::span<const uint8_t> bytes) noexcept
    {
        auto &self = *static_cast<Modem *>(ctx);
        self.wire.emplace_back(bytes.begin(), bytes.end());
        return true;
    }

    /** @brief 分发 URC。 @param ctx: 假模块。 @param line: AT 行。 */
    static void urc(void *ctx, std::string_view line) noexcept
    {
        auto &self = *static_cast<Modem *>(ctx);
        self.mqtt.onUrc(line, self.now);
    }

    /** @brief 绑定虚拟 UART 并填充合法连接配置。 */
    Modem()
    {
        cfg.enable = true;
        cfg.tls = false;
        cfg.host[0] = 'x';
        at.bind({this, &Modem::write, &Modem::urc, app::mqtt::Client::prefixes()});
        static constexpr std::array<uint8_t, 3U> kCa{'C', 'A', '\n'};
        mqtt.bindCa("UFS:n3a.pem", kCa);
    }

    /** @brief 推进一次。 @param dt: 经过毫秒数。 */
    void tick(uint32_t dt = 1U)
    {
        now += dt;
        at.poll(now);
        mqtt.poll(at, now,
                  {.config = cfg,
                   .sn = "P2-001",
                   .fw = "test",
                   .gga = "$GPGGA,1\r\n",
                   .device = {"fixed", 1U},
                   .ready = ready,
                   .enabled = enabled,
                   .configStable = true});
    }

    /** @brief 喂入任意 AT 字节。 @param text: 假模块输出。 */
    void feed(std::string_view text)
    {
        const std::vector<uint8_t> bytes{text.begin(), text.end()};
        at.feed(bytes, now);
    }

    /** @brief 断言最近一次输入。 @param value: 期望输入。 */
    void expect(const char *value)
    {
        TEST_ASSERT_FALSE(wire.empty());
        TEST_ASSERT_EQUAL_STRING(value, wire.back().c_str());
    }

    /** @brief 核对当前命令并给出响应。 @param cmd: 期望命令。 @param rsp: 响应。 */
    void exchange(const char *cmd, std::string_view rsp = "\r\nOK\r\n")
    {
        expect(cmd);
        feed(rsp);
        tick();
    }

    /** @brief 驱动到 QMTOPEN，逐个核对配置步骤。 */
    void plainSetup()
    {
        exchange("AT+QMTCFG=\"ssl\",2,0\r");
        protocolSetup();
    }

    /** @brief 核对 TLS 与明文共用的 QMT 配置。 */
    void protocolSetup()
    {
        exchange("AT+QMTCFG=\"pdpcid\",2,1\r");
        exchange("AT+QMTCFG=\"version\",2,4\r");
        exchange("AT+QMTCFG=\"session\",2,1\r");
        exchange("AT+QMTCFG=\"recv/mode\",2,1,1\r");
        exchange("AT+QMTCFG=\"dataformat\",2,0,1\r");
        exchange("AT+QMTCFG=\"edit/timeout\",2,1,1\r");
        expect("AT+QMTCFG=\"willex\",2,1,1,1,\"p2/P2-001/online\",16\r");
        feed("\r\n> ");
        expect(R"({"online":false})");
        feed("\r\nOK\r\n");
        tick();
        expect("AT+QMTOPEN=2,\"x\",8883\r");
    }

    /** @brief 应答完整的 OPEN、CONN、上线与订阅。 */
    void connect()
    {
        exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
        exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
        expect("AT+QMTPUBEX=2,1,1,1,\"p2/P2-001/online\",15\r");
        feed("\r\n>");
        expect(R"({"online":true})");
        feed("OK\r\n+QMTPUBEX: 2,1,0\r\n");
        tick();
        exchange("AT+QMTSUB=2,2,\"v1/devices/P2-001\",1,\"p2/P2-001/req\",1\r",
                 "OK\r\n+QMTSUB: 2,2,0,1,1\r\n");
        TEST_ASSERT_EQUAL_INT(static_cast<int>(State::kOnline),
                              static_cast<int>(mqtt.status().state));
        feed("\r\n>");
        expect(R"({"v":1,"ev":"boot","set_ver":0,"fw":"test"})");
        feed("OK\r\n+QMTPUBEX: 2,3,0\r\n");
        tick();
    }

    /** @brief 输入一个缓存下行。 @param topic: 主题。 @param json: 下行。 @param declared: 声明字节数。 */
    void rx(std::string_view topic, std::string_view json, size_t declared)
    {
        feed("+QMTRECV: 2,0\r\n");
        tick();
        expect("AT+QMTRECV=2,0\r");
        auto line =
            "+QMTRECV: 2,50,\"" + std::string{topic} + "\"," + std::to_string(declared) + ",\"";
        constexpr std::string_view kHex = "0123456789ABCDEF";
        for (const char c : json) {
            const auto byte = static_cast<unsigned char>(c);
            line += kHex[byte >> 4U];
            line += kHex[byte & 15U];
        }
        line += "\"\r\nOK\r\n";
        feed(line);
        tick();
    }
};

/** @brief 核对 TLS、文件上传与已存在证书复用。 */
void testTls()
{
    for (const bool present : {false, true}) {
        Modem m;
        m.cfg.tls = true;
        m.tick();
        m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r",
                   present ? "+QFLST: \"UFS:n3a.pem\",3\r\nOK\r\n" : "+CME ERROR: 405\r\n");
        if (!present) {
            m.expect("AT+QFUPL=\"UFS:n3a.pem\",3,3,0\r");
            m.feed("\r\nCON");
            m.feed("NECT\r\n");
            m.expect("CA\n");
            m.feed("\r\n+QFUPL: 3,4941\r\nOK\r\n");
            m.tick();
        }
        m.exchange("AT+QSSLCFG=\"sslversion\",2,3\r");
        m.exchange("AT+QSSLCFG=\"seclevel\",2,1\r");
        m.exchange("AT+QSSLCFG=\"cacert\",2,\"UFS:n3a.pem\"\r");
        m.exchange("AT+QSSLCFG=\"ignorelocaltime\",2,0\r");
        m.exchange("AT+QSSLCFG=\"ignorecertitem\",2,0\r");
        m.exchange("AT+QSSLCFG=\"sni\",2,1\r");
        m.exchange("AT+QMTCFG=\"ssl\",2,1,2\r");
        m.protocolSetup();
    }
}

/** @brief 验证完整线路与退化输入，包含关机前置。 */
void testTranscript()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.connect();

    m.tick();
    m.feed("\r\n>");
    m.expect(R"({"gga":"$GPGGA,1","warn_status":"1","client_id":"P2-001"})");
    m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
    m.tick();

    constexpr std::string_view kWarn = R"({"params":{"warning":"2","warning_precision":"4.0"}})";
    m.rx("v1/devices/P2-001", kWarn, kWarn.size());
    TEST_ASSERT_EQUAL_UINT8(2U, m.mqtt.warning().value);
    TEST_ASSERT_TRUE(m.mqtt.warning().precision == 4.0F);

    constexpr std::string_view kReq = R"({"v":1,"id":42,"op":"dev.status","args":{}})";
    m.rx("p2/P2-001/req", kReq, kReq.size());
    m.feed("\r\n>");
    m.expect(
        R"({"v":1,"id":42,"code":0,"msg":"ok","data":{"net":"online","fix":"fixed","set_ver":0,"alarm":1}})");
    m.feed("OK\r\n+QMTPUBEX: 2,4,0\r\n");
    m.tick();

    m.rx("p2/P2-001/req", kReq, kReq.size() + 1U);
    m.rx("p2/P2-001/req", std::string(400U, 'X'), 400U);
    constexpr std::string_view kNoId = "{\"op\": ";
    m.rx("p2/P2-001/req", kNoId, kNoId.size());
    TEST_ASSERT_EQUAL_UINT32(3U, m.mqtt.status().rxDropped);

    const uint32_t shutdownAt = m.now;
    m.enabled = false;
    m.tick();
    m.expect("AT+QMTPUBEX=2,5,1,1,\"p2/P2-001/online\",16\r");
    m.feed("\r\n>");
    m.expect(R"({"online":false})");
    m.feed("OK\r\n+QMTPUBEX: 2,5,0\r\n");
    m.tick();
    m.exchange("AT+QMTDISC=2\r", "OK\r\n+QMTDISC: 2,0\r\n");
    TEST_ASSERT_FALSE(m.mqtt.needsClose());
    TEST_ASSERT_TRUE(m.now - shutdownAt < app::mqtt::kDisconnectBudgetMs);
}

/** @brief 验证全部已知 STAT 码与退避封顶，且 PDP 下线不发 MQTT AT。 */
void testRecovery()
{
    for (int code = 1; code <= 8; ++code) {
        Modem m;
        m.tick();
        m.plainSetup();
        m.connect();
        m.feed("+QMTSTAT: 2," + std::to_string(code) + "\r\n");
        m.tick();
        TEST_ASSERT_EQUAL_INT(code, m.mqtt.status().lastError);
        const size_t count = m.wire.size();
        m.tick(998U);
        TEST_ASSERT_EQUAL_UINT(count, m.wire.size());
        m.tick();
        m.expect("AT+QMTCFG=\"ssl\",2,0\r");
    }
    Modem m;
    m.tick();
    constexpr std::array<uint32_t, 7U> kDelays{1000U, 2000U, 4000U, 8000U, 16000U, 32000U, 60000U};
    for (const auto delay : kDelays) {
        m.plainSetup();
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,5\r\n");
        const size_t count = m.wire.size();
        m.tick(delay - 1U);
        TEST_ASSERT_EQUAL_UINT(count, m.wire.size());
        m.tick();
        m.expect("AT+QMTCFG=\"ssl\",2,0\r");
    }
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.ready = false;
    m.at.powerDown(m.now);
    const size_t sent = m.wire.size();
    m.tick(75000U);
    TEST_ASSERT_EQUAL_UINT(sent, m.wire.size());
    m.ready = true;
    m.tick();
    m.expect("AT+QMTCFG=\"ssl\",2,0\r");
}

/** @brief 长时间中断后只发恢复事件，开机事件仅首连发送。 */
void testRecoveryEvent()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.connect();

    m.feed("+QMTSTAT: 2,1\r\n");
    m.tick(app::mqtt::kRecoveryEventMs);
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
    m.expect("AT+QMTPUBEX=2,4,1,1,\"p2/P2-001/online\",15\r");
    m.feed("\r\n>");
    m.feed("OK\r\n+QMTPUBEX: 2,4,0\r\n");
    m.tick();
    m.exchange("AT+QMTSUB=2,5,\"v1/devices/P2-001\",1,\"p2/P2-001/req\",1\r",
               "OK\r\n+QMTSUB: 2,5,0,1,1\r\n");
    m.feed("\r\n>");
    m.expect(R"({"v":1,"ev":"net","since_s":60})");
    m.feed("OK\r\n+QMTPUBEX: 2,6,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL_UINT32(2U, m.mqtt.status().connects);
}

/** @brief QMT 的在途命令不阻塞下一轮 NTRIP，OK 后同批 QMT URC 仍可见。 */
void testAtSharing()
{
    Modem m;
    m.tick();
    m.plainSetup();
    constexpr std::array<uint8_t, 4U> kGga{'$', 'G', 'G', 'A'};
    TEST_ASSERT_TRUE(m.at.submit({.text = "AT+QISEND=0,4", .payload = kGga}, m.now));
    m.feed("OK\r\n+QMTOPEN: 2,0\r\n");
    m.tick();
    m.expect("AT+QISEND=0,4\r");
    m.feed(">");
    m.expect("$GGA");
    m.feed("SEND OK\r\n");
    m.tick();
    m.expect("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r");
    m.feed("OK\r\n"); // 等待 QMTCONN 异步结果时，不占 AT 队列。
    TEST_ASSERT_TRUE(
        m.at.submit({.text = "AT+QIRD=0,4", .rawPrefix = "+QIRD:", .rawMax = 4U}, m.now));
    m.expect("AT+QIRD=0,4\r");
    m.feed("+QMTCONN: 2,0,0\r\n+QIRD: 4\r\nRTCM\r\nOK\r\n");
    m.tick();
    m.expect("AT+QMTPUBEX=2,1,1,1,\"p2/P2-001/online\",15\r");
}

/** @brief 核对无定位、转义、无效请求、幂等缓存和异步写 BUSY。 */
void testJson()
{
    std::array<char, app::mqtt::kTxBytes> out{};
    web::JsonWriter writer;
    auto json = app::mqtt::telemetry(writer, out, "P2", {}, 0U);
    TEST_ASSERT_TRUE(json == R"({"warn_status":"0","client_id":"P2"})");
    json = app::mqtt::telemetry(writer, out, "P2", "$A\"\\\x01\r\n", 2U);
    TEST_ASSERT_TRUE(json == R"({"gga":"$A\"\\\u0001","warn_status":"2","client_id":"P2"})");
    app::mqtt::Requests req;
    auto call = [&](std::string_view data, app::mqtt::DeviceState status = {}) {
        return req.handle(writer, data, status);
    };
    const auto ping = R"({"id":4294967295,"op":"dev.status","v":1,"args":{}})";
    const std::string fixed{call(ping, {"fixed", 1U})};
    TEST_ASSERT_TRUE(fixed.find("\"fix\":\"fixed\"") != fixed.npos);
    TEST_ASSERT_TRUE(call(ping, {"none", 0U}) == fixed);
    TEST_ASSERT_TRUE(call(R"({"id":1,"op":"no","v":1,"args":{}})").find("\"code\":2") != json.npos);
    TEST_ASSERT_TRUE(call(R"({"id":2,"op":"dev.caps","v":2,"args":{}})").find("\"code\":2") !=
                     json.npos);
    TEST_ASSERT_TRUE(call(R"({"id":3,"op":"dev.caps","v":1})").find("\"code\":1") != json.npos);
    TEST_ASSERT_TRUE(call(R"({"id":4,"op":)").find("\"code\":1") != json.npos);
    TEST_ASSERT_TRUE(call(R"({"args":{"id":8})").empty());
    TEST_ASSERT_TRUE(call(R"({"id":4,"id":5})").empty());
    TEST_ASSERT_TRUE(call(R"({"id":00})").empty());
    TEST_ASSERT_TRUE(call(std::string(app::mqtt::kRxBytes + 1U, ' ')).empty());
    TEST_ASSERT_TRUE(call("{\"id\":6,\"v\":1,\"op\":\"bad\xff\",\"args\":{}}").find("\"code\":1") !=
                     json.npos);
    for (unsigned i = 10U; i < 18U; ++i) {
        TEST_ASSERT_TRUE(
            call("{\"id\":" + std::to_string(i) + ",\"v\":1,\"op\":\"dev.caps\",\"args\":{}}")
                .find("\"proto\":[1]") != json.npos);
    }
    TEST_ASSERT_TRUE(call(ping).find("\"fix\":\"none\"") != json.npos);

    const auto write = [](std::string_view op) noexcept { return op == "write"; };
    constexpr auto first = R"({"id":30,"v":1,"op":"write","args":{}})";
    constexpr auto second = R"({"id":31,"v":1,"op":"write","args":{}})";
    TEST_ASSERT_TRUE(req.handle(writer, first, {}, write).empty());
    uint32_t id = 0U;
    TEST_ASSERT_TRUE(req.activeWrite(id));
    TEST_ASSERT_EQUAL_UINT32(30U, id);
    TEST_ASSERT_TRUE(req.handle(writer, first, {}, write).empty());
    TEST_ASSERT_TRUE(req.handle(writer, second, {}, write).find("\"code\":5") != json.npos);
    TEST_ASSERT_TRUE(req.completeWrite(writer, 0U).find("\"id\":30") != json.npos);
    TEST_ASSERT_TRUE(req.handle(writer, first, {}, write).find("\"code\":0") != json.npos);
}

} // namespace

extern "C" {
/** @brief Unity 用例初始化。 */
void setUp() {}
/** @brief Unity 用例清理。 */
void tearDown() {}
}

/** @brief 运行 N3a 主机测试。 @retval Unity 状态。 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testTls);
    RUN_TEST(testTranscript);
    RUN_TEST(testRecovery);
    RUN_TEST(testRecoveryEvent);
    RUN_TEST(testAtSharing);
    RUN_TEST(testJson);
    return UNITY_END();
}
