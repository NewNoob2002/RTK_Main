// S0 主机转录、冻结向量和终态重放测试。单线程，用假 UART 与单调时钟推进 AT。
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "MqttVectors.hpp"
#include "def/NetDef.hpp"
#include "modules/net/MqttClient.hpp"
#include "modules/net/ServerWarning.hpp"
#include "proto/Bytes.hpp"
#include "proto/Frame.hpp"
#include "unity.h"

namespace {
using app::mqtt::Action;
using app::mqtt::ErrorSource;
using app::mqtt::State;

struct Modem {
    cellular::AtEngine at;
    app::mqtt::Client mqtt;
    app::mqtt::Config cfg;
    std::vector<std::string> wire;
    std::string_view sn = "P2-001";
    uint32_t now = 10U;
    bool ready = true;
    bool enabled = true;
    bool configStable = true;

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
                   .sn = sn,
                   .fw = "test",
                   .gga = "$GPGGA,1\r\n",
                   .device = {"fixed", 1U},
                   .ready = ready,
                   .enabled = enabled,
                   .configStable = configStable});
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

    /** @brief 应答 CA 文件上传。 @param response: 上传后的校验结果。 */
    void uploadCa(std::string_view response)
    {
        expect("AT+QFUPL=\"UFS:n3a.pem\",3,3,0\r");
        feed("\r\nCON");
        feed("NECT\r\n");
        expect("CA\n");
        feed(response);
        tick();
    }

    /** @brief 核对 TLS 设置并推进到 QMTOPEN。 */
    void tlsSetup(std::string_view caPath = "UFS:n3a.pem")
    {
        exchange("AT+QSSLCFG=\"sslversion\",2,3\r");
        exchange("AT+QSSLCFG=\"seclevel\",2,1\r");
        const auto caCommand = "AT+QSSLCFG=\"cacert\",2,\"" + std::string{caPath} + "\"\r";
        exchange(caCommand.c_str());
        exchange("AT+QSSLCFG=\"ignorelocaltime\",2,0\r");
        exchange("AT+QSSLCFG=\"ignorecertitem\",2,0\r");
        exchange("AT+QSSLCFG=\"sni\",2,1\r");
        exchange("AT+QSSLCFG=\"session_cache\",2,0\r");
        exchange("AT+QMTCFG=\"ssl\",2,1,2\r");
        protocolSetup();
    }

    /** @brief 核对 TLS 与明文共用的 QMT 配置。 */
    void protocolSetup()
    {
        exchange("AT+QMTCFG=\"pdpcid\",2,1\r");
        exchange("AT+QMTCFG=\"version\",2,4\r");
        exchange("AT+QMTCFG=\"session\",2,1\r");
        exchange("AT+QMTCFG=\"keepalive\",2,60\r");
        exchange("AT+QMTCFG=\"recv/mode\",2,1,1\r");
        exchange("AT+QMTCFG=\"dataformat\",2,0,0\r");
        exchange("AT+QMTCFG=\"edit/timeout\",2,1,1\r");
        const auto will = "AT+QMTCFG=\"willex\",2,1,1,1,\"p2/" + std::string{sn} + "/online\",16\r";
        expect(will.c_str());
        feed("\r\n> ");
        expect(R"({"online":false})");
        feed("\r\nOK\r\n");
        tick();
        expect("AT+QMTOPEN=2,\"x\",8883\r");
    }

    /** @brief 应答完整的 OPEN、CONN、上线与订阅。 @param conn: 预期 CONNECT 命令。 */
    void connect(const char *conn = "AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r")
    {
        exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
        exchange(conn, "OK\r\n+QMTCONN: 2,0,0\r\n");
        exchange("AT+QMTSUB=2,1,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,1,0,1\r\n");
        expect("AT+QMTPUBEX=2,2,1,1,\"p2/P2-001/online\",15\r");
        feed("\r\n>");
        expect(R"({"online":true})");
        feed("OK\r\n+QMTPUBEX: 2,2,0\r\n");
        tick();
        TEST_ASSERT_EQUAL_INT(static_cast<int>(State::kOnline),
                              static_cast<int>(mqtt.status(now).state));
        feed("\r\n>");
        expect(R"({"v":1,"evt":"dev.boot","fw":"test","set_ver":0,"profile_rev":0})");
        feed("OK\r\n+QMTPUBEX: 2,3,0\r\n");
        tick();
    }

    /** @brief 输入一个缓存下行（dataformat=0,0 原始字节）。 @param topic: 主题。 @param json: 下行。 @param declared: 声明字节数。 @param dt: 每次推进的毫秒数，0 表示全程同一毫秒。 */
    void rx(std::string_view topic, std::string_view json, size_t declared, uint32_t dt = 1U)
    {
        feed("+QMTRECV: 2,0\r\n");
        tick(dt);
        expect("AT+QMTRECV=2,0\r");
        auto line =
            "+QMTRECV: 2,50,\"" + std::string{topic} + "\"," + std::to_string(declared) + ",\"";
        line.append(json.data(), json.size());
        line += "\"\r\nOK\r\n";
        for (size_t offset = 0U; offset < line.size(); offset += 113U) {
            feed(std::string_view{line}.substr(offset, 113U));
        }
        tick(dt);
    }
};

/** @brief 订阅被拒时只走正常退避重连，始终保持标准 p2/<SN>/req 主题，不切换模式。 */
void testSubscribeRejectedStaysStandard()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
    m.exchange("AT+QMTSUB=2,1,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,1,0,128\r\n");
    m.exchange("AT+QMTCLOSE=2\r", "OK\r\n+QMTCLOSE: 2,0\r\n");
    const auto status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(State::kBackoff, status.state);
    TEST_ASSERT_EQUAL(Action::kSubscribe, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(128, status.lastError);

    m.tick(1000U);
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
    m.exchange("AT+QMTSUB=2,2,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,2,0,1\r\n");
    m.expect("AT+QMTPUBEX=2,3,1,1,\"p2/P2-001/online\",15\r");
}

/** @brief 核对平台身份、SN 主题/遥测，以及单独修改任一身份后的断开与重连。 */
void testConnectIdentity()
{
    for (const bool editClientId : {true, false}) {
        Modem m;
        std::copy_n("metro-unit-001", 15U, m.cfg.clientId.begin());
        std::copy_n("subway1", 8U, m.cfg.user.begin());
        std::copy_n("test-pass", 10U, m.cfg.pass.begin());
        m.tick();
        m.plainSetup();
        m.connect("AT+QMTCONN=2,\"metro-unit-001\",\"subway1\",\"test-pass\"\r");
        m.tick();
        TEST_ASSERT_TRUE(m.wire.back().starts_with("AT+QMTPUBEX=2,0,0,0,\"p2/P2-001/telemetry\","));
        m.feed("\r\n>");
        m.expect(R"({"v":1,"fix":"fixed","alarm":1,"set_ver":0,"profile_rev":0,"gga":"$GPGGA,1"})");
        m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
        m.tick();

        (editClientId ? m.cfg.clientId : m.cfg.user).fill('\0');
        m.tick();
        m.expect("AT+QMTPUBEX=2,4,1,1,\"p2/P2-001/online\",16\r");
        m.feed("\r\n>");
        m.expect(R"({"online":false})");
        m.feed("OK\r\n+QMTPUBEX: 2,4,0\r\n");
        m.tick();
        m.exchange("AT+QMTDISC=2\r", "OK\r\n+QMTDISC: 2,0\r\n");
        m.plainSetup();
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
        m.expect(editClientId ? "AT+QMTCONN=2,\"P2-001\",\"subway1\",\"test-pass\"\r"
                              : "AT+QMTCONN=2,\"metro-unit-001\",\"P2-001\",\"test-pass\"\r");
    }
}

/** @brief 核对满长 63 B 自定义身份或满长 SN 与满长密码组合时，AT 命令完整发送。 */
void testConnectIdentityMax()
{
    for (const bool useSn : {false, true}) {
        Modem m;
        if (useSn) {
            m.sn = "0123456789ABCDEF";
        } else {
            std::fill_n(m.cfg.clientId.begin(), 63U, 'i');
            std::fill_n(m.cfg.user.begin(), 63U, 'u');
        }
        std::fill_n(m.cfg.pass.begin(), 63U, 'p');
        m.tick();
        m.plainSetup();
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
        const auto clientId = useSn ? std::string{m.sn} : std::string(63U, 'i');
        const auto user = useSn ? std::string{m.sn} : std::string(63U, 'u');
        const auto expected = "AT+QMTCONN=2,\"" + clientId + "\",\"" + user + "\",\"" +
                              std::string(63U, 'p') + "\"\r";
        m.expect(expected.c_str());
        TEST_ASSERT_EQUAL_UINT(useSn ? 117U : 211U, m.wire.back().size());
    }
}

/** @brief 核对拒绝连接后在退避期间修改身份会立即以新身份重连。 */
void testConnectIdentityDuringBackoff()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,5\r\n");
    m.exchange("AT+QMTCLOSE=2\r", "OK\r\n+QMTCLOSE: 2,0\r\n");
    const auto status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(State::kBackoff, status.state);
    TEST_ASSERT_EQUAL_UINT32(1000U, status.backoffRemainingMs);

    std::copy_n("new-id", 7U, m.cfg.clientId.begin());
    std::copy_n("new-user", 9U, m.cfg.user.begin());
    m.tick();
    TEST_ASSERT_EQUAL(State::kConnecting, m.mqtt.status(m.now).state);
    m.plainSetup();
    m.connect("AT+QMTCONN=2,\"new-id\",\"new-user\",\"\"\r");
}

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
            m.uploadCa("\r\n+QFUPL: 3,4941\r\nOK\r\n");
        }
        m.tlsSetup();
    }
}

// 转录测试控制持久化确认时刻。真实 PEM、互斥和 NVS 由 CaCheck 覆盖。
struct RotationStore {
    static inline bool staged = false;
    static inline app::mqtt::CaWork *applying = nullptr;
    static inline unsigned writes = 0U;
    static constexpr std::array<uint8_t, 3> kPem{'C', 'A', '\n'};

    /** @brief 保存作业至转录确认点。 @param work: 交换区。 @return 是否待完成。 */
    static bool request(app::mqtt::CaWork &work) noexcept
    {
        using app::ca::Result;
        using app::mqtt::CaCommand;
        work.result = Result::kOk;
        work.done.store(true, std::memory_order_release);
        switch (work.request.command) {
        case CaCommand::kSet:
            ++writes;
            staged = true;
            return true;
        case CaCommand::kApply:
            applying = &work;
            work.done.store(false, std::memory_order_relaxed);
            return true;
        case CaCommand::kDiscard:
            staged = false;
            return true;
        case CaCommand::kGet:
            work.result = Result::kNotFound;
            return false;
        default:
            return false;
        }
    }

    /** @brief 报告候选摘要。 @return 当前候选。 */
    static std::optional<app::ca::MqttCa> candidate() noexcept
    {
        if (!staged) {
            return {};
        }
        return app::ca::MqttCa{.size = kPem.size(), .state = app::ca::State::kValid};
    }

    /** @brief 借用试连用的假 PEM。 @return 证书字节。 */
    static std::span<const uint8_t> pem() noexcept
    {
        return kPem;
    }

    static constexpr app::mqtt::CaPort kPort{&request, nullptr, &candidate, &pem};
};

/** @brief 验证应答确认、试连、正式写入门槛，以及旧 OPEN 结果隔离。 */
void testCaRotation()
{
    enum class Outcome {
        kResponseLost,
        kTimeout,
        kSessionCacheFailed,
        kBadCa,
        kStorageFailed,
        kApplied
    };
    for (const auto outcome :
         {Outcome::kResponseLost, Outcome::kTimeout, Outcome::kSessionCacheFailed, Outcome::kBadCa,
          Outcome::kStorageFailed, Outcome::kApplied}) {
        RotationStore::staged = false;
        RotationStore::applying = nullptr;
        RotationStore::writes = 0U;
        Modem m;
        m.mqtt.bindCaPort(RotationStore::kPort);
        m.cfg.tls = true;
        m.tick();
        m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+QFLST: \"UFS:n3a.pem\",3\r\nOK\r\n");
        m.tlsSetup();
        m.connect();
        m.tick();
        m.feed(">");
        m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
        m.tick();
        constexpr std::string_view request =
            R"({"v":1,"id":42,"op":"cfg.ca.set","args":{"target":"mqtt","size":3,"page":0,"pages":1,"sha256":"0000000000000000000000000000000000000000000000000000000000000000","pem_b64":"Q0EK"}})";
        m.rx("p2/P2-001/req", request, request.size());
        m.tick();
        TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), "\"p2/P2-001/resp\""));
        m.feed("\r\n>");
        TEST_ASSERT_NOT_NULL(
            std::strstr(m.wire.back().c_str(), R"("staged":true,"applied":false)"));
        m.feed("OK\r\n+QMTPUBEX: 2,99,0\r\n");
        const auto beforeAck = m.wire.size();
        m.tick();
        TEST_ASSERT_EQUAL_UINT64(beforeAck, m.wire.size());
        if (outcome == Outcome::kResponseLost) {
            m.tick(25000U);
            m.tick();
            m.tick();
            TEST_ASSERT_FALSE(RotationStore::staged);
            TEST_ASSERT_EQUAL(State::kOnline, m.mqtt.status(m.now).state);
            TEST_ASSERT_NULL(RotationStore::applying);
            continue;
        }
        m.feed("+QMTPUBEX: 2,4,0\r\n");
        m.tick();
        m.expect("AT+QMTPUBEX=2,5,1,1,\"p2/P2-001/online\",16\r");
        m.feed("\r\n>");
        m.expect(R"({"online":false})");
        m.feed("OK\r\n+QMTPUBEX: 2,5,0\r\n");
        m.tick();
        m.exchange("AT+QMTDISC=2\r", "OK\r\n+QMTDISC: 2,0\r\n");
        m.exchange("AT+QFLST=\"UFS:n3a_trial.pem\"\r", "+QFLST: \"UFS:n3a_trial.pem\",3\r\nOK\r\n");
        m.exchange("AT+QFDEL=\"UFS:n3a_trial.pem\"\r");
        m.expect("AT+QFUPL=\"UFS:n3a_trial.pem\",3,3,0\r");
        m.feed("\r\nCONNECT\r\n");
        m.expect("CA\n");
        m.feed("\r\n+QFUPL: 3,4941\r\nOK\r\n");
        m.tick();
        if (outcome == Outcome::kSessionCacheFailed) {
            m.exchange("AT+QSSLCFG=\"sslversion\",2,3\r");
            m.exchange("AT+QSSLCFG=\"seclevel\",2,1\r");
            m.exchange("AT+QSSLCFG=\"cacert\",2,\"UFS:n3a_trial.pem\"\r");
            m.exchange("AT+QSSLCFG=\"ignorelocaltime\",2,0\r");
            m.exchange("AT+QSSLCFG=\"ignorecertitem\",2,0\r");
            m.exchange("AT+QSSLCFG=\"sni\",2,1\r");
            m.exchange("AT+QSSLCFG=\"session_cache\",2,0\r", "\r\nERROR\r\n");
            TEST_ASSERT_EQUAL(Action::kTlsSessionCache, m.mqtt.status(m.now).lastStep);
            m.tick();
            m.tick(1000U);
            TEST_ASSERT_FALSE(RotationStore::staged);
            TEST_ASSERT_NULL(RotationStore::applying);
            m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+QFLST: \"UFS:n3a.pem\",3\r\nOK\r\n");
            m.tlsSetup();
            m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
            m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
            m.exchange("AT+QMTSUB=2,6,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,6,0,1\r\n");
            m.expect("AT+QMTPUBEX=2,7,1,1,\"p2/P2-001/online\",15\r");
            m.feed(">");
            m.feed("OK\r\n+QMTPUBEX: 2,7,0\r\n");
            m.tick();
            m.tick();
            TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), "\"p2/P2-001/evt\""));
            m.feed(">");
            TEST_ASSERT_NOT_NULL(
                std::strstr(m.wire.back().c_str(), R"("applied":false,"reason":"tls")"));
            continue;
        }
        m.tlsSetup("UFS:n3a_trial.pem");
        if (outcome == Outcome::kTimeout) {
            m.exchange("AT+QMTOPEN=2,\"x\",8883\r");
            m.tick(60000U);
            TEST_ASSERT_TRUE(m.mqtt.caResetRequired());
            m.mqtt.caResetStarted(m.now);
            m.ready = false;
            m.feed("+QMTOPEN: 2,0\r\n");
            m.tick();
            m.tick();
            TEST_ASSERT_FALSE(RotationStore::staged);
            TEST_ASSERT_NULL(RotationStore::applying);
            m.ready = true;
            m.tick();
            m.expect("AT+QFLST=\"UFS:n3a.pem\"\r");
            continue;
        }
        if (outcome == Outcome::kBadCa) {
            m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,5\r\n");
            m.tick();
            m.tick(1000U);
            TEST_ASSERT_FALSE(RotationStore::staged);
            TEST_ASSERT_NULL(RotationStore::applying);
            m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+CME ERROR: 405\r\n");
            m.uploadCa("\r\n+QFUPL: 3,4941\r\nOK\r\n");
            m.tlsSetup();
            m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
            m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
            m.exchange("AT+QMTSUB=2,6,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,6,0,1\r\n");
            m.expect("AT+QMTPUBEX=2,7,1,1,\"p2/P2-001/online\",15\r");
            m.feed(">");
            m.feed("OK\r\n+QMTPUBEX: 2,7,0\r\n");
            m.tick();
            m.tick();
            TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), "\"p2/P2-001/evt\""));
            m.feed(">");
            TEST_ASSERT_NOT_NULL(
                std::strstr(m.wire.back().c_str(), R"("applied":false,"reason":"tls")"));
            continue;
        }
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
        m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
        m.exchange("AT+QMTSUB=2,6,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,6,0,1\r\n");
        TEST_ASSERT_NOT_NULL(RotationStore::applying);
        const auto pending = m.wire.size();
        m.tick();
        TEST_ASSERT_EQUAL_UINT64(pending, m.wire.size());
        RotationStore::staged = false;
        if (outcome == Outcome::kStorageFailed) {
            RotationStore::applying->result = app::ca::Result::kStorage;
        }
        RotationStore::applying->done.store(true, std::memory_order_release);
        m.tick();
        if (outcome == Outcome::kStorageFailed) {
            m.tick();
            m.exchange("AT+QMTCLOSE=2\r", "OK\r\n+QMTCLOSE: 2,0\r\n");
            m.tick();
            m.tick();
            m.expect("AT+QFLST=\"UFS:n3a.pem\"\r");
            continue;
        }
        TEST_ASSERT_TRUE(m.mqtt.adoptCa(app::ca::Hash{}));
        m.tick();
        m.expect("AT+QMTPUBEX=2,7,1,1,\"p2/P2-001/online\",15\r");
        m.feed("\r\n>");
        m.expect(R"({"online":true})");
        m.feed("OK\r\n+QMTPUBEX: 2,7,0\r\n");
        m.tick();
        m.tick();
        TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), "\"p2/P2-001/evt\""));
        m.feed("\r\n>");
        TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), R"("evt":"dev.ca")"));
        TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), R"("applied":true)"));
        m.feed("OK\r\n+QMTPUBEX: 2,8,0\r\n");
        m.tick();
        m.tick();
        m.feed(">");
        m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
        m.tick();
        m.rx("p2/P2-001/req", request, request.size());
        m.feed("\r\n>");
        TEST_ASSERT_NOT_NULL(
            std::strstr(m.wire.back().c_str(), R"("staged":true,"applied":false)"));
        TEST_ASSERT_EQUAL_UINT(1U, RotationStore::writes);
    }
}

/** @brief 区分 CA、OPEN 与 CONN 失败，验证清理、退避及上线清零。 */
void testFailureDiagnostics()
{
    Modem m;
    m.cfg.tls = true;
    m.now = UINT32_MAX - 500U; // 首轮退避跨越单调毫秒回绕。
    m.tick();
    m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+CME ERROR: 405\r\n");
    m.uploadCa("\r\n+QFUPL: 3,0000\r\nOK\r\n");
    auto status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(Action::kCaUpload, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(-103, status.lastError);
    TEST_ASSERT_EQUAL_STRING("ca_upload", app::mqtt::stepName(status.lastStep));
    TEST_ASSERT_EQUAL_STRING("CA length/checksum mismatch", app::mqtt::errorText(status));
    TEST_ASSERT_EQUAL_UINT32(m.now, status.lastErrorAt);
    TEST_ASSERT_EQUAL_UINT8(1U, status.fails);
    TEST_ASSERT_EQUAL_UINT32(1000U, status.backoffRemainingMs);

    m.tick(1000U);
    m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+CME ERROR: 405\r\n");
    m.uploadCa("\r\n+QFUPL: 3,4941\r\nOK\r\n");
    m.tlsSetup();
    const auto commands = m.wire.size();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,5\r\n");
    status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(Action::kOpen, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(5, status.lastError);
    TEST_ASSERT_EQUAL_STRING("open", app::mqtt::stepName(status.lastStep));
    TEST_ASSERT_EQUAL_STRING("network/TLS", app::mqtt::errorText(status));
    TEST_ASSERT_EQUAL_UINT32(m.now, status.lastErrorAt);
    TEST_ASSERT_EQUAL_UINT8(2U, status.fails);
    TEST_ASSERT_EQUAL_UINT32(2000U, status.backoffRemainingMs);
    m.tick(1999U);
    TEST_ASSERT_EQUAL_UINT(commands, m.wire.size());
    TEST_ASSERT_EQUAL_UINT32(1U, m.mqtt.status(m.now).backoffRemainingMs);

    m.tick();
    m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+QFLST: \"UFS:n3a.pem\",3\r\nOK\r\n");
    m.tlsSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,5\r\n");
    status = m.mqtt.status(m.now);
    const auto connErrorAt = m.now;
    TEST_ASSERT_EQUAL(State::kClosing, status.state);
    TEST_ASSERT_EQUAL(Action::kConnect, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(5, status.lastError);
    TEST_ASSERT_EQUAL_STRING("conn", app::mqtt::stepName(status.lastStep));
    TEST_ASSERT_EQUAL_STRING("not authorized", app::mqtt::errorText(status));
    TEST_ASSERT_EQUAL_UINT32(connErrorAt, status.lastErrorAt);
    TEST_ASSERT_EQUAL_UINT8(3U, status.fails);
    TEST_ASSERT_EQUAL_UINT32(0U, status.backoffRemainingMs);
    m.exchange("AT+QMTCLOSE=2\r", "OK\r\n+QMTCLOSE: 2,-1\r\n");
    status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(State::kBackoff, status.state);
    TEST_ASSERT_EQUAL(Action::kConnect, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(5, status.lastError);
    TEST_ASSERT_EQUAL_UINT32(connErrorAt, status.lastErrorAt);
    TEST_ASSERT_EQUAL_UINT8(3U, status.fails);
    TEST_ASSERT_EQUAL_UINT32(4000U, status.backoffRemainingMs);

    m.tick(4000U);
    m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+QFLST: \"UFS:n3a.pem\",3\r\nOK\r\n");
    m.tlsSetup();
    m.connect();
    status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(Action::kIdle, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(0, status.lastError);
    TEST_ASSERT_EQUAL_UINT32(0U, status.lastErrorAt);
    TEST_ASSERT_EQUAL_UINT8(0U, status.fails);
    TEST_ASSERT_EQUAL_UINT32(0U, status.backoffRemainingMs);
}

/** @brief Nav 0x33 v2 状态码只按步骤与来源折算，不透传模组原始码。 */
void testPhoneStatus()
{
    using app::mqtt::ErrorSource;
    using app::mqtt::State;
    const auto check = [](app::mqtt::Status status, bool enabled, uint8_t state, uint8_t error) {
        const auto out = app::mqtt::phoneStatus(status, enabled);
        TEST_ASSERT_EQUAL_UINT8(state, out.state);
        TEST_ASSERT_EQUAL_UINT8(error, out.error);
    };
    const app::mqtt::Status backoff{.state = State::kBackoff,
                                    .lastStep = Action::kOpen,
                                    .lastErrorSource = ErrorSource::kResult,
                                    .lastError = 3};
    check(backoff, false, 0U, 0U);
    check(backoff, true, 4U, 1U); // PDP 激活失败。
    auto status = backoff;
    status.lastError = 5;
    check(status, true, 4U, 2U);
    status.lastStep = Action::kTlsCa;
    status.lastErrorSource = ErrorSource::kAt;
    check(status, true, 4U, 2U);
    status.lastStep = Action::kCaUpload;
    status.lastErrorSource = ErrorSource::kLocal;
    status.lastError = app::mqtt::kCaMismatch;
    check(status, true, 4U, app::mqtt::kPhoneErrLinkOrTls);
    status.lastError = app::mqtt::kNoCa;
    check(status, true, 4U, app::mqtt::kPhoneErrNoCa);
    status.lastError = app::mqtt::kBadConfig;
    check(status, true, 4U, app::mqtt::kPhoneErrBadConfig);
    status.lastStep = Action::kOpen;
    status.lastErrorSource = ErrorSource::kResult;
    status.lastError = 1; // QMTOPEN invalid parameter
    check(status, true, 4U, app::mqtt::kPhoneErrBadConfig);
    status.lastStep = Action::kConnect;
    status.lastErrorSource = ErrorSource::kConnAck;
    status.lastError = 4;
    check(status, true, 4U, 3U);
    status.lastError = 2;
    check(status, true, 4U, 4U);
    status.lastStep = Action::kLinkLost;
    status.lastErrorSource = ErrorSource::kResult;
    status.lastError = 1;
    status.state = State::kClosing;
    check(status, true, 5U, 5U);
    status.state = State::kOnline;
    check(status, true, 3U, 0U);
    check({}, true, 1U, 0U);
    check({.state = State::kConnecting}, true, 2U, 0U);
}

/** @brief CA 上传命令的 CME 错误保留模组原码。 */
void testCaUploadAtFailure()
{
    Modem m;
    m.cfg.tls = true;
    m.tick();
    m.exchange("AT+QFLST=\"UFS:n3a.pem\"\r", "+CME ERROR: 405\r\n");
    m.exchange("AT+QFUPL=\"UFS:n3a.pem\",3,3,0\r", "+CME ERROR: 407\r\n");
    const auto status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(Action::kCaUpload, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(407, status.lastError);
    TEST_ASSERT_EQUAL_STRING("AT error", app::mqtt::errorText(status));
}

/** @brief OPEN 的 CME 码 5 与 QMTOPEN 结果 5 含义不同。 */
void testOpenAtFailure()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "+CME ERROR: 5\r\n");
    m.expect("AT+QMTCLOSE=2\r");
    const auto status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(Action::kOpen, status.lastStep);
    TEST_ASSERT_EQUAL(ErrorSource::kAt, status.lastErrorSource);
    TEST_ASSERT_EQUAL_INT32(5, status.lastError);
    TEST_ASSERT_EQUAL_STRING("AT error", app::mqtt::errorText(status));
}

/** @brief 区分同码的模组结果和 CONNACK，停用后仍保留原始故障。 */
void testConnFailureDuringStop()
{
    for (const bool connAck : {false, true}) {
        Modem m;
        m.tick();
        m.plainSetup();
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
        m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r",
                   connAck ? "OK\r\n+QMTCONN: 2,0,2\r\n" : "OK\r\n+QMTCONN: 2,2\r\n");
        const auto failure = m.mqtt.status(m.now);
        TEST_ASSERT_EQUAL(Action::kConnect, failure.lastStep);
        TEST_ASSERT_EQUAL_INT32(2, failure.lastError);
        TEST_ASSERT_EQUAL(connAck ? ErrorSource::kConnAck : ErrorSource::kResult,
                          failure.lastErrorSource);
        TEST_ASSERT_EQUAL_STRING(connAck ? "client ID rejected" : "CONNECT send failed",
                                 app::mqtt::errorText(failure));

        m.enabled = false;
        m.exchange("AT+QMTCLOSE=2\r", "OK\r\n");
        const auto closing = m.mqtt.status(m.now);
        TEST_ASSERT_EQUAL(State::kClosing, closing.state);
        TEST_ASSERT_EQUAL_UINT8(0U, closing.fails);
        m.feed("+QMTCLOSE: 2,-1\r\n");
        m.tick();
        const auto stopped = m.mqtt.status(m.now);
        TEST_ASSERT_EQUAL(State::kIdle, stopped.state);
        TEST_ASSERT_EQUAL(failure.lastStep, stopped.lastStep);
        TEST_ASSERT_EQUAL_INT32(failure.lastError, stopped.lastError);
        TEST_ASSERT_EQUAL(failure.lastErrorSource, stopped.lastErrorSource);
        TEST_ASSERT_EQUAL_UINT32(failure.lastErrorAt, stopped.lastErrorAt);
    }
}

/** @brief 核对全部动作短名与越界回退。 */
void testStepNames()
{
    struct Expected {
        Action action;
        const char *name;
    };
    constexpr auto kExpected = std::to_array<Expected>({
        {Action::kIdle, "none"},
        {Action::kCaList, "ca_list"},
        {Action::kCaDelete, "ca_delete"},
        {Action::kCaUpload, "ca_upload"},
        {Action::kTlsVersion, "ssl_cfg"},
        {Action::kTlsSecurity, "ssl_cfg"},
        {Action::kTlsCa, "ssl_cfg"},
        {Action::kTlsTime, "ssl_cfg"},
        {Action::kTlsCheck, "ssl_cfg"},
        {Action::kTlsSni, "ssl_cfg"},
        {Action::kTlsSessionCache, "ssl_cfg"},
        {Action::kSsl, "ssl_cfg"},
        {Action::kPdp, "mqtt_cfg"},
        {Action::kVersion, "mqtt_cfg"},
        {Action::kSession, "mqtt_cfg"},
        {Action::kKeepAlive, "mqtt_cfg"},
        {Action::kRecvMode, "mqtt_cfg"},
        {Action::kDataFormat, "mqtt_cfg"},
        {Action::kEditTimeout, "mqtt_cfg"},
        {Action::kWill, "will"},
        {Action::kOpen, "open"},
        {Action::kConnect, "conn"},
        {Action::kSubscribe, "sub"},
        {Action::kOnline, "pub"},
        {Action::kBoot, "pub"},
        {Action::kNet, "pub"},
        {Action::kEvent, "pub"},
        {Action::kRun, "run"},
        {Action::kReceive, "recv"},
        {Action::kResponse, "pub"},
        {Action::kTelemetry, "pub"},
        {Action::kOffline, "pub"},
        {Action::kDisconnect, "disc"},
        {Action::kClose, "close"},
        {Action::kConfig, "config"},
        {Action::kLinkLost, "link"},
    });
    static_assert(kExpected.size() == static_cast<size_t>(Action::kCount));
    for (const auto &item : kExpected) {
        TEST_ASSERT_EQUAL_STRING(item.name, app::mqtt::stepName(item.action));
    }
    TEST_ASSERT_EQUAL_STRING("unknown", app::mqtt::stepName(Action::kCount));
}

/** @brief 同批 CONNACK 和 QMTSTAT 优先保留更具体的 CONN 结果。 */
void testConnFailureWithLinkLost()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.expect("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r");
    m.feed("OK\r\n+QMTCONN: 2,0,2\r\n+QMTSTAT: 2,1\r\n");
    const auto status = m.mqtt.status(m.now);
    TEST_ASSERT_EQUAL(State::kBackoff, status.state);
    TEST_ASSERT_EQUAL(Action::kConnect, status.lastStep);
    TEST_ASSERT_EQUAL_INT32(2, status.lastError);
    TEST_ASSERT_EQUAL_STRING("client ID rejected", app::mqtt::errorText(status));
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
    m.expect(R"({"v":1,"fix":"fixed","alarm":1,"set_ver":0,"profile_rev":0,"gga":"$GPGGA,1"})");
    m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
    m.tick();

    // 标准 S0 alarm.remote 控制远程报警，并在 dev.status 反映 remote_alarm。
    constexpr std::string_view kRemoteOn =
        R"({"v":1,"id":40,"op":"alarm.remote","args":{"active":1}})";
    m.rx("p2/P2-001/req", kRemoteOn, kRemoteOn.size());
    m.feed("\r\n>");
    m.expect(R"({"v":1,"id":40,"code":0,"msg":"ok","data":{"active":1}})");
    m.feed("OK\r\n+QMTPUBEX: 2,4,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL_UINT8(1U, m.mqtt.warning().value);

    constexpr std::string_view kReq = R"({"v":1,"id":42,"op":"dev.status","args":{}})";
    m.rx("p2/P2-001/req", kReq, kReq.size());
    m.feed("\r\n>");
    m.expect(
        R"({"v":1,"id":42,"code":0,"msg":"ok","data":{"net":"online","fix":"fixed","set_ver":0,"alarm":1,"profile_rev":0,"remote_alarm":1}})");
    m.feed("OK\r\n+QMTPUBEX: 2,5,0\r\n");
    m.tick();

    m.rx("p2/P2-001/req", kReq, kReq.size() + 1U);
    m.rx("p2/P2-001/req", std::string(400U, 'X'), 400U);
    constexpr std::string_view kNoId = "{\"op\": ";
    m.rx("p2/P2-001/req", kNoId, kNoId.size());
    TEST_ASSERT_EQUAL_UINT32(3U, m.mqtt.status(m.now).rxDropped);

    const uint32_t shutdownAt = m.now;
    m.enabled = false;
    m.tick();
    m.expect("AT+QMTPUBEX=2,6,1,1,\"p2/P2-001/online\",16\r");
    m.feed("\r\n>");
    m.expect(R"({"online":false})");
    m.feed("OK\r\n+QMTPUBEX: 2,6,0\r\n");
    m.tick();
    m.exchange("AT+QMTDISC=2\r", "OK\r\n+QMTDISC: 2,0\r\n");
    TEST_ASSERT_FALSE(m.mqtt.needsClose());
    TEST_ASSERT_TRUE(m.now - shutdownAt < app::mqtt::kDisconnectBudgetMs);
}

/** @brief 验证 fence.alarm 仅在 QoS 1 PUBACK 后确认出队，发包失败时保留重试。 */
void testReliableAlarmEventAck()
{
    struct Queue {
        app::mqtt::Event alarm{.position = {312304160, 1214737010},
                               .ver = 4U,
                               .seq = 7U,
                               .slot = 0U,
                               .type = 1U,
                               .kind = app::mqtt::EventKind::kAlarm,
                               .enter = true,
                               .alarm = true};
        bool pending{true};
        uint32_t ackedSeq{};
    } q;
    Modem m;
    m.mqtt.bindFence({.ctx = &q,
                      .ackAlarm =
                          [](void *ctx, uint32_t seq) noexcept {
                              auto &s = *static_cast<Queue *>(ctx);
                              if (s.pending && s.alarm.seq == seq) {
                                  s.pending = false;
                                  s.ackedSeq = seq;
                              }
                          },
                      .snapshot =
                          [](void *ctx, app::mqtt::DeviceState &, app::fence::Stamp &,
                             app::mqtt::Event *evt) noexcept {
                              auto &s = *static_cast<Queue *>(ctx);
                              if (evt != nullptr && s.pending) {
                                  *evt = s.alarm;
                              }
                          }});
    m.tick();
    m.plainSetup();
    m.connect();
    // 先消费掉首次遥测。
    m.tick();
    m.feed(">");
    m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
    m.tick();

    // 首次发布 fence.alarm 失败：不得调用 ackAlarm，事件留队重试。
    m.tick();
    TEST_ASSERT_TRUE(m.wire.back().starts_with("AT+QMTPUBEX=2,4,1,0,\"p2/P2-001/evt\","));
    m.feed(">");
    TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), R"("evt":"fence.alarm")"));
    m.feed("OK\r\n+QMTPUBEX: 2,4,2\r\n");
    m.tick();
    TEST_ASSERT_TRUE(q.pending);
    TEST_ASSERT_EQUAL_UINT32(0U, q.ackedSeq);

    // 失败后在退避期内不得紧循环重发：推进不足 kEventRetryMs 时不出现新的 QMTPUBEX。
    const size_t sentBefore = m.wire.size();
    for (uint32_t elapsed = 0U; elapsed + 100U < app::mqtt::kEventRetryMs; elapsed += 100U) {
        m.tick(100U);
    }
    TEST_ASSERT_EQUAL_UINT32(sentBefore, m.wire.size());
    TEST_ASSERT_TRUE(q.pending);

    // 退避到期后再次发送成功：PUBACK 后调用 ackAlarm 弹出。
    m.tick(100U);
    m.tick();
    TEST_ASSERT_TRUE(m.wire.back().starts_with("AT+QMTPUBEX=2,5,1,0,\"p2/P2-001/evt\","));
    m.feed(">");
    m.feed("OK\r\n+QMTPUBEX: 2,5,0\r\n");
    m.tick();
    TEST_ASSERT_FALSE(q.pending);
    TEST_ASSERT_EQUAL_UINT32(7U, q.ackedSeq);
}

/** @brief 远程报警标志：active:1 上报、10 min 安全超时清零、同毫秒连发时间戳严格变化、停用后清零。 */
void testRemoteAlarmFlag()
{
    constexpr std::string_view kOn1 = R"({"v":1,"id":40,"op":"alarm.remote","args":{"active":1}})";
    constexpr std::string_view kOff = R"({"v":1,"id":41,"op":"alarm.remote","args":{"active":0}})";
    constexpr std::string_view kOn2 = R"({"v":1,"id":42,"op":"alarm.remote","args":{"active":1}})";
    constexpr std::string_view kOn3 = R"({"v":1,"id":45,"op":"alarm.remote","args":{"active":1}})";
    constexpr std::string_view kStatus = R"({"v":1,"id":43,"op":"dev.status","args":{}})";
    constexpr std::string_view kStatusAfter = R"({"v":1,"id":44,"op":"dev.status","args":{}})";
    Modem m;
    m.cfg.interval = 3600U; // 遥测间隔远大于安全超时，避免干扰计时。
    m.tick();
    m.plainSetup();
    m.connect();
    m.tick();
    m.feed(">");
    m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
    m.tick();

    // ① active:1 → dev.status 报 remote_alarm:1。
    m.rx("p2/P2-001/req", kOn1, kOn1.size());
    m.feed("\r\n>");
    m.feed("OK\r\n+QMTPUBEX: 2,4,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL_UINT8(1U, m.mqtt.warning().value);
    const uint32_t onAt = m.mqtt.warning().receivedMs;
    m.rx("p2/P2-001/req", kStatus, kStatus.size());
    m.feed("\r\n>");
    TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), R"("remote_alarm":1)"));
    m.feed("OK\r\n+QMTPUBEX: 2,5,0\r\n");
    m.tick();

    // ② 超过安全超时仍无刷新 → remote_alarm 回到 0；刷新时间戳不变，不会被判为新消息。
    m.tick(app::mqtt::kRemoteAlarmTimeoutMs - 1000U);
    TEST_ASSERT_EQUAL_UINT8(1U, m.mqtt.warning().value);
    m.tick(1000U);
    TEST_ASSERT_EQUAL_UINT8(2U, m.mqtt.warning().value);
    TEST_ASSERT_EQUAL_UINT32(onAt, m.mqtt.warning().receivedMs);
    m.rx("p2/P2-001/req", kStatusAfter, kStatusAfter.size());
    m.feed("\r\n>");
    TEST_ASSERT_NOT_NULL(std::strstr(m.wire.back().c_str(), R"("remote_alarm":0)"));
    m.feed("OK\r\n+QMTPUBEX: 2,6,0\r\n");
    m.tick();

    // ③ 同一毫秒内先开后关（不同 id）：receivedMs 必须严格变化，stepServerWarning 才不漏判。
    m.rx("p2/P2-001/req", kOn2, kOn2.size());
    m.feed("\r\n>");
    m.feed("OK\r\n+QMTPUBEX: 2,7,0\r\n");
    m.tick(0U);
    TEST_ASSERT_EQUAL_UINT8(1U, m.mqtt.warning().value);
    const uint32_t first = m.mqtt.warning().receivedMs;
    m.rx("p2/P2-001/req", kOff, kOff.size(), 0U);
    m.feed("\r\n>");
    m.feed("OK\r\n+QMTPUBEX: 2,8,0\r\n");
    m.tick(0U);
    TEST_ASSERT_EQUAL_UINT8(2U, m.mqtt.warning().value);
    TEST_ASSERT_NOT_EQUAL_UINT32(first, m.mqtt.warning().receivedMs);
    app::net::ServerWarningState tracker{};
    TEST_ASSERT_EQUAL(app::net::ServerWarningAction::kStart,
                      app::net::stepServerWarning(
                          tracker, {.receivedMs = first, .value = 1U, .present = true}, true));
    TEST_ASSERT_EQUAL(app::net::ServerWarningAction::kStop,
                      app::net::stepServerWarning(tracker, m.mqtt.warning(), true));

    // ④ 重新开启后通过 mqtt.enable=0 / 清空 host / 停用链路关闭：remote_alarm 均立即清零。
    m.rx("p2/P2-001/req", kOn3, kOn3.size());
    m.feed("\r\n>");
    m.feed("OK\r\n+QMTPUBEX: 2,9,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL_UINT8(1U, m.mqtt.warning().value);
    m.cfg.enable = false;
    m.tick();
    TEST_ASSERT_EQUAL_UINT8(2U, m.mqtt.warning().value);
    m.cfg.enable = true;
    m.enabled = false;
    m.tick();
    TEST_ASSERT_EQUAL_UINT8(2U, m.mqtt.warning().value);
    m.enabled = true;
    m.tick();
    TEST_ASSERT_EQUAL_UINT8(2U, m.mqtt.warning().value);
}

/** @brief dev.boot 发布失败且 TCP 未断时，经 2 s 退避后自动补发。 */
void testBootPublishRetryBackoff()
{
    Modem m;
    m.cfg.interval = 3600U;
    m.tick();
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.exchange("AT+QMTCONN=2,\"P2-001\",\"P2-001\",\"\"\r", "OK\r\n+QMTCONN: 2,0,0\r\n");
    m.exchange("AT+QMTSUB=2,1,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,1,0,1\r\n");
    m.expect("AT+QMTPUBEX=2,2,1,1,\"p2/P2-001/online\",15\r");
    m.feed(">");
    m.expect(R"({"online":true})");
    m.feed("OK\r\n+QMTPUBEX: 2,2,0\r\n");
    m.tick();
    // 首次 dev.boot 发布返回失败（非 0），TCP 保持在线。
    m.expect("AT+QMTPUBEX=2,3,1,0,\"p2/P2-001/evt\",64\r");
    m.feed(">");
    m.expect(R"({"v":1,"evt":"dev.boot","fw":"test","set_ver":0,"profile_rev":0})");
    m.feed("OK\r\n+QMTPUBEX: 2,3,2\r\n");
    m.tick();
    m.tick();
    // 首次遥测仍正常发送（未被退避阻塞）。
    m.expect("AT+QMTPUBEX=2,0,0,0,\"p2/P2-001/telemetry\",76\r");
    m.feed(">");
    m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
    m.tick();
    const size_t beforeRetry = m.wire.size();
    m.tick(1000U);
    TEST_ASSERT_EQUAL_UINT(beforeRetry, m.wire.size());
    // 2 s 退避到期后自动补发 dev.boot，成功后不再重复发送。
    m.tick(1500U);
    m.expect("AT+QMTPUBEX=2,4,1,0,\"p2/P2-001/evt\",64\r");
    m.feed(">");
    m.expect(R"({"v":1,"evt":"dev.boot","fw":"test","set_ver":0,"profile_rev":0})");
    m.feed("OK\r\n+QMTPUBEX: 2,4,0\r\n");
    m.tick();
    const size_t afterOk = m.wire.size();
    m.tick(3000U);
    TEST_ASSERT_EQUAL_UINT(afterOk, m.wire.size());
}

/** @brief 连续配置写入不会压住旧连接的关闭，也不会在关闭确认前重配。 */
void testReconnectWhileConfigUnstable()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.connect();
    m.cfg.clientId.front() = 'a';
    m.tick();
    m.expect("AT+QMTPUBEX=2,4,1,1,\"p2/P2-001/online\",16\r");
    m.feed(">");
    m.feed("OK\r\n");

    m.cfg.user.front() = 'b';
    m.configStable = false;
    m.tick(120U); // 离线发布的 URC 未在预算内到达。
    m.expect("AT+QMTCLOSE=2\r");
    m.feed("OK\r\n");
    m.cfg.pass.front() = 'c';
    m.mqtt.reconnect();
    const size_t sent = m.wire.size();
    m.tick(1000U); // 已超过关机预算，运行期仍等关闭 URC。
    TEST_ASSERT_EQUAL(State::kClosing, m.mqtt.status(m.now).state);
    TEST_ASSERT_EQUAL_UINT(sent, m.wire.size());
    m.feed("+QMTCLOSE: 2,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL_UINT(sent, m.wire.size());

    m.configStable = true;
    m.tick();
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,0\r\n");
    m.expect("AT+QMTCONN=2,\"a\",\"b\",\"c\"\r");
}

/** @brief recv/mode 被旧模组会话占用时，先关闭再退避，随后恢复最新配置。 */
void testConfigErrorClosesModemSlot()
{
    Modem m;
    m.tick();
    m.exchange("AT+QMTCFG=\"ssl\",2,0\r");
    m.exchange("AT+QMTCFG=\"pdpcid\",2,1\r");
    m.exchange("AT+QMTCFG=\"version\",2,4\r");
    m.exchange("AT+QMTCFG=\"session\",2,1\r");
    m.exchange("AT+QMTCFG=\"keepalive\",2,60\r");
    m.exchange("AT+QMTCFG=\"recv/mode\",2,1,1\r", "ERROR\r\n");
    m.expect("AT+QMTCLOSE=2\r");
    TEST_ASSERT_EQUAL(Action::kRecvMode, m.mqtt.status(m.now).lastStep);
    TEST_ASSERT_EQUAL_INT32(-100, m.mqtt.status(m.now).lastError);

    m.exchange("AT+QMTCLOSE=2\r", "OK\r\n");
    m.tick(1000U);
    TEST_ASSERT_EQUAL(State::kClosing, m.mqtt.status(m.now).state);
    m.feed("+QMTCLOSE: 2,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL(State::kBackoff, m.mqtt.status(m.now).state);
    m.tick(1000U);
    m.plainSetup();
    m.connect();
    TEST_ASSERT_EQUAL(State::kOnline, m.mqtt.status(m.now).state);
    TEST_ASSERT_EQUAL_INT32(0, m.mqtt.status(m.now).lastError);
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
        TEST_ASSERT_EQUAL_INT(code, m.mqtt.status(m.now).lastError);
        const size_t count = m.wire.size();
        m.tick(998U);
        TEST_ASSERT_EQUAL_UINT(count, m.wire.size());
        m.tick();
        m.expect("AT+QMTCFG=\"ssl\",2,0\r");
    }
    Modem m;
    m.tick();
    constexpr std::array<uint32_t, 7U> kDelays{1000U, 2000U, 4000U, 8000U, 16000U, 30000U, 30000U};
    unsigned failures = 0U;
    for (const auto delay : kDelays) {
        m.plainSetup();
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,5\r\n");
        ++failures;
        TEST_ASSERT_EQUAL_UINT(std::min(failures, 6U), m.mqtt.status(m.now).fails);
        const size_t count = m.wire.size();
        m.tick(delay - 1U);
        TEST_ASSERT_EQUAL_UINT(count, m.wire.size());
        m.tick();
        m.expect("AT+QMTCFG=\"ssl\",2,0\r");
    }
    m.plainSetup();
    m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,2\r\n");
    TEST_ASSERT_EQUAL(State::kClosing, m.mqtt.status(m.now).state);
    TEST_ASSERT_EQUAL_UINT8(6U, m.mqtt.status(m.now).fails);
    m.exchange("AT+QMTCLOSE=2\r", "OK\r\n+QMTCLOSE: 2,0\r\n");
    TEST_ASSERT_EQUAL(State::kBackoff, m.mqtt.status(m.now).state);
    TEST_ASSERT_EQUAL_UINT8(6U, m.mqtt.status(m.now).fails);
    m.tick(60000U);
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

/** @brief 首次上线不计断线，跨回绕后两项服务可乱序恢复。 */
void testRecoveryTiming()
{
    app::NetRecovery r;
    TEST_ASSERT_TRUE(r.observe(1U, true, true, true));
    TEST_ASSERT_FALSE(r.valid);
    TEST_ASSERT_TRUE(r.observe(UINT32_MAX - 9U, false, false, false));
    TEST_ASSERT_FALSE(r.observe(0U, false, false, false));
    TEST_ASSERT_TRUE(r.observe(1U, true, false, false));
    TEST_ASSERT_TRUE(r.observe(2U, true, false, true));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, r.streamMs);
    TEST_ASSERT_TRUE(r.observe(5U, true, true, true));
    TEST_ASSERT_EQUAL_UINT32(11U, r.pdpMs);
    TEST_ASSERT_EQUAL_UINT32(12U, r.mqttMs);
    TEST_ASSERT_EQUAL_UINT32(15U, r.streamMs);
    TEST_ASSERT_TRUE(r.observe(6U, true, true, false));
    TEST_ASSERT_EQUAL_UINT32(6U, r.downMs);
    TEST_ASSERT_EQUAL_UINT32(0U, r.streamMs);
    TEST_ASSERT_EQUAL_UINT32(0U, r.pdpMs);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, r.mqttMs);
}

/** @brief PDP 或串流恢复跳过旧退避，下一次失败从 1 s 起算。 */
void testLinkRecovery()
{
    for (const bool pdpLost : {true, false}) {
        Modem m;
        m.tick();
        for (unsigned i = 0U; i < 2U; ++i) {
            m.plainSetup();
            m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,5\r\n");
            if (i == 0U) {
                m.tick(1000U);
            }
        }
        TEST_ASSERT_EQUAL_UINT32(2000U, m.mqtt.status(m.now).backoffRemainingMs);
        if (pdpLost) {
            m.ready = false;
            m.tick();
            m.ready = true;
        } else {
            m.mqtt.streamOpened();
        }
        m.tick();
        TEST_ASSERT_EQUAL_UINT8(0U, m.mqtt.status(m.now).fails);
        m.plainSetup();
        m.exchange("AT+QMTOPEN=2,\"x\",8883\r", "OK\r\n+QMTOPEN: 2,5\r\n");
        TEST_ASSERT_EQUAL_UINT32(1000U, m.mqtt.status(m.now).backoffRemainingMs);
        m.tick(1000U);
        m.plainSetup();
        m.connect();
        m.mqtt.streamOpened();
        TEST_ASSERT_EQUAL(State::kOnline, m.mqtt.status(m.now).state);
        TEST_ASSERT_EQUAL_UINT8(0U, m.mqtt.status(m.now).fails);
    }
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
    m.exchange("AT+QMTSUB=2,4,\"p2/P2-001/req\",1\r", "OK\r\n+QMTSUB: 2,4,0,1\r\n");
    m.expect("AT+QMTPUBEX=2,5,1,1,\"p2/P2-001/online\",15\r");
    m.feed("\r\n>");
    m.feed("OK\r\n+QMTPUBEX: 2,5,0\r\n");
    m.tick();
    m.feed("\r\n>");
    TEST_ASSERT_TRUE(m.wire.back().starts_with(R"({"v":1,"evt":"net","since_ms":60)"));
    m.feed("OK\r\n+QMTPUBEX: 2,6,0\r\n");
    m.tick();
    TEST_ASSERT_EQUAL_UINT32(2U, m.mqtt.status(m.now).connects);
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
    m.expect("AT+QMTSUB=2,1,\"p2/P2-001/req\",1\r");
}

using namespace app::mqtt;
using app::fence::FenceStore;

/** @brief 以词法等价之外的 JSON 语义比较测试期望。 @param a: 实际文档。 @param ai: token。 @param b: 期望文档。 @param bi: token。 @retval 相等。 */
bool equalJson(const web::JsonDoc &a, int32_t ai, const web::JsonDoc &b, int32_t bi)
{
    web::JsonType ta{};
    web::JsonType tb{};
    if (!a.typeOf(ai, ta) || !b.typeOf(bi, tb) || ta != tb) {
        return false;
    }
    if (ta == web::JsonType::kObject || ta == web::JsonType::kArray) {
        if (a.childCount(ai) != b.childCount(bi)) {
            return false;
        }
        int32_t j = b.firstChild(bi);
        for (int32_t i = a.firstChild(ai); i != web::kJsonNoToken; i = a.nextSibling(i, ai)) {
            if (ta == web::JsonType::kObject) {
                j = b.findChild(bi, a.keyRaw(i));
            }
            if (!equalJson(a, i, b, j)) {
                return false;
            }
            if (ta == web::JsonType::kArray) {
                j = b.nextSibling(j, bi);
            }
        }
        return true;
    }
    if (ta == web::JsonType::kNumber) {
        return std::strtod(std::string(a.raw(ai)).c_str(), nullptr) ==
               std::strtod(std::string(b.raw(bi)).c_str(), nullptr);
    }
    return a.raw(ai) == b.raw(bi);
}

/** @brief 解析并比较两个完整 JSON。 @param actual: 实际载荷。 @param expected: 期望载荷。 @param label: 用例名。 */
void expectJson(std::string_view actual, std::string_view expected, std::string_view label)
{
    std::array<web::JsonToken, 128U> aTokens{};
    std::array<web::JsonToken, 128U> bTokens{};
    web::JsonDoc a;
    web::JsonDoc b;
    TEST_ASSERT_EQUAL(web::JsonParseStatus::kOk, web::parseJson(actual, aTokens, {}, a));
    TEST_ASSERT_EQUAL(web::JsonParseStatus::kOk, web::parseJson(expected, bTokens, {}, b));
    const auto diagnostic = std::string(label) + "\nactual: " + std::string(actual) +
                            "\nexpected: " + std::string(expected);
    TEST_ASSERT_TRUE_MESSAGE(equalJson(a, a.root(), b, b.root()), diagnostic.c_str());
}

/** @brief 向缓冲解码冻结十六进制样例。 @param hex: 成对字符。 @retval 字节。 */
std::vector<uint8_t> unhex(std::string_view hex)
{
    constexpr std::string_view kHex = "0123456789abcdef";
    std::vector<uint8_t> bytes;
    for (size_t i = 0U; i < hex.size(); i += 2U) {
        bytes.push_back(static_cast<uint8_t>((kHex.find(hex[i]) << 4U) | kHex.find(hex[i + 1U])));
    }
    return bytes;
}

struct Fixture {
    struct Blob {
        std::array<uint8_t, app::fence::kBlobBytes> bytes{};
        size_t size{};
    };
    static constexpr size_t kMeta = 2U * app::fence::kSlots;
    using Memory = std::array<Blob, kMeta + 2U>;
    Memory keys{};
    FenceStore store;
    Requests requests;
    web::JsonWriter writer;
    std::array<uint8_t, 1048> scratch{};
    std::array<char, kRxBytes> rx{};
    std::array<char, kTxBytes> tx{};
    Exchange *pending{};
    uint32_t now{};
    uint64_t epoch{};
    bool accept = true;

    /** @brief 映射持久化键到测试镜像。 @param key: 固件后端键。 @retval 介质下标。 */
    static size_t index(std::string_view key)
    {
        if (key == "meta") {
            return kMeta;
        }
        if (key == "pending") {
            return kMeta + 1U;
        }
        TEST_ASSERT_TRUE(key.size() == 2U && (key[0] == 's' || key[0] == 't') && key[1] >= '0' &&
                         key[1] <= '9');
        return (key[0] == 's' ? 0U : app::fence::kSlots) + static_cast<size_t>(key[1] - '0');
    }

    /** @brief 原子写入测试介质中的单键。 @param dest: 目标。 @param payload: 数据。 */
    static void save(Blob &dest, std::span<const uint8_t> payload)
    {
        TEST_ASSERT_TRUE(payload.size() <= dest.bytes.size());
        std::ranges::copy(payload, dest.bytes.begin());
        dest.size = payload.size();
    }

    /** @brief 将三角形槽和版本写入 v1 介质构造一个独立测试初态。 @param versions: 各槽版本，0 表示初始空槽。 @param mask: 占用槽位图。 @param profileRev: 报警档案版本。 */
    void load(const std::array<uint32_t, app::fence::kSlots> &versions = {}, uint16_t mask = 0U,
              uint32_t profileRev = 0U)
    {
        uint32_t setVer = 0U;
        for (const auto ver : versions) {
            setVer += ver;
        }
        std::array<uint8_t, 68U> meta{};
        proto::ByteWriter writerMeta{meta};
        writerMeta.u8(1U);
        writerMeta.zeros(3U);
        writerMeta.u32(setVer);
        writerMeta.u32(profileRev);
        for (size_t i = 0U; i < app::fence::kTypes; ++i) {
            writerMeta.u8(7U);
        }
        for (size_t i = 0U; i < versions.size(); ++i) {
            writerMeta.u32(versions[i]);
            if ((mask & (1U << i)) == 0U) {
                continue;
            }
            auto triangle = unhex(vectors::kRecords[0].hex);
            triangle[0] = static_cast<uint8_t>('A' + i);
            std::array<uint8_t, app::fence::kBlobBytes> blob{};
            proto::ByteWriter payload{blob};
            payload.u32(versions[i]);
            payload.zeros(4U);
            payload.u32(proto::crc32(triangle));
            payload.bytes(triangle);
            save(keys[i], payload.written());
        }
        save(keys[kMeta], meta);
        const app::fence::Backend backend{
            &keys,
            [](void *ctx, const char *key, std::span<uint8_t> out, size_t &length) noexcept {
                auto &mem = *static_cast<Memory *>(ctx);
                const auto &src = mem[index(key)];
                length = src.size;
                if (length == 0U) {
                    return fw::Status::kNotFound;
                }
                if (out.size() < length) {
                    return fw::Status::kNoSpace;
                }
                std::copy_n(src.bytes.begin(), length, out.begin());
                return fw::Status::kOk;
            },
            [](void *ctx, const char *key, std::span<const uint8_t> input) noexcept {
                auto &mem = *static_cast<Memory *>(ctx);
                save(mem[index(key)], input);
                return fw::Status::kOk;
            },
            [](void *ctx, const char *key) noexcept {
                auto &mem = *static_cast<Memory *>(ctx);
                auto &size = mem[index(key)].size;
                const bool existed = size != 0U;
                size = 0U;
                return existed ? fw::Status::kOk : fw::Status::kNotFound;
            }};
        TEST_ASSERT_TRUE(fw::isOk(store.load(backend, scratch)));
    }

    /** @brief 以生产端口接纳请求，延迟到显式 pump。 @param json: JSON。 @param state: 状态快照。 @retval 调度结果。 */
    Dispatch dispatch(std::string_view json, DeviceState state = {"fixed", 0U})
    {
        if (!requests.pending() && json.size() <= rx.size()) {
            if (!json.empty()) {
                std::memcpy(rx.data(), json.data(), json.size());
            }
            json = {rx.data(), json.size()};
        }
        state.setVer = store.setVer();
        state.profileRev = store.getProfile().rev;
        return requests.handle(json, rx,
                               {.ctx = this,
                                .post =
                                    [](void *ctx, Exchange &req) noexcept {
                                        auto &self = *static_cast<Fixture *>(ctx);
                                        if (!self.accept) {
                                            return false;
                                        }
                                        self.pending = &req;
                                        return true;
                                    }},
                               state, now, false);
    }

    /** @brief 模拟 kLink 完成交换。 */
    void pump()
    {
        TEST_ASSERT_NOT_NULL(pending);
        if (pending->timePresent) {
            epoch = pending->epoch;
        }
        static_cast<void>(execute(*pending, store, scratch, now, {}));
        pending->done.store(true, std::memory_order_release);
        pending = nullptr;
        TEST_ASSERT_TRUE(requests.complete());
    }

    /** @brief 取得完整应答。 @retval 复制后的载荷。 */
    std::string response()
    {
        return std::string(requests.response(writer, tx, rx, "1.2.3"));
    }

    /** @brief 提交并执行一次协议请求。 @param json: 请求。 @param state: 设备状态。 @retval 完整应答，丢弃为空。 */
    std::string call(std::string_view json, DeviceState state = {"fixed", 0U})
    {
        const auto action = dispatch(json, state);
        if (action == Dispatch::kDrop) {
            return {};
        }
        if (action == Dispatch::kPending) {
            pump();
        }
        return response();
    }
};

/** @brief 提取协议 code。 @param json: 应答。 @retval 结果码。 */
uint32_t codeOf(std::string_view json)
{
    web::JsonDoc doc;
    std::array<web::JsonToken, 128> tokens{};
    uint32_t code{};
    TEST_ASSERT_EQUAL(web::JsonParseStatus::kOk, web::parseJson(json, tokens, {}, doc));
    TEST_ASSERT_TRUE(doc.getUInt32("code", code));
    return code;
}

/** @brief 验证 CA3 能力宣告、空槽、TLS 权限及请求长度与分片边界。 */
void testCaProtocol()
{
    using namespace app::mqtt;
    Requests requests;
    web::JsonWriter writer;
    std::array<char, kRxBytes> rx{};
    std::array<char, kTxBytes> tx{};
    const auto reply = [&](std::string_view input, bool secure, CaPort port) {
        const auto size = std::min(input.size(), rx.size());
        std::copy_n(input.begin(), size, rx.begin());
        TEST_ASSERT_EQUAL(Dispatch::kReply,
                          requests.handle({rx.data(), size}, rx, {}, {}, 1U,
                                          input.size() > rx.size(), port, secure));
        return std::string{requests.response(writer, tx, rx, "test")};
    };
    constexpr std::string_view kGet =
        R"({"v":1,"id":1,"op":"cfg.ca.get","args":{"target":"mqtt"}})";
    TEST_ASSERT_EQUAL_UINT(2U, codeOf(reply(kGet, true, {})));
    requests.clear();
    auto input = std::string{kGet};
    input.resize(1500U, ' ');
    TEST_ASSERT_TRUE(
        reply(input, false, RotationStore::kPort)
            .ends_with(R"("data":{"target":"mqtt","state":"none","pending_sha256":null}})"));
    input = std::string{kGet};
    input[input.find("\"id\":1") + 5U] = '2';
    input.resize(1501U, ' ');
    TEST_ASSERT_EQUAL_UINT(10U, codeOf(reply(input, false, RotationStore::kPort)));
    TEST_ASSERT_EQUAL_UINT(
        7U, codeOf(reply(R"({"v":1,"id":3,"op":"cfg.ca.reset","args":{"target":"ntrip"}})", false,
                         RotationStore::kPort)));
    const auto set = [](unsigned id, unsigned bytes, std::string_view b64) {
        return R"({"v":1,"op":"cfg.ca.set","args":{"target":"http","page":0,"sha256":"ca978112ca1bbdcafac231b39a23dc4da786eff8147c4e72b9807785afee48bb","size":)" +
               std::to_string(bytes) + ",\"pages\":" + std::to_string((bytes + 767U) / 768U) +
               ",\"pem_b64\":\"" + std::string{b64} + "\"},\"id\":" + std::to_string(id) + "}";
    };
    TEST_ASSERT_EQUAL_UINT(3U, codeOf(reply(set(4U, 4097U, "YQ=="), true, RotationStore::kPort)));
    TEST_ASSERT_EQUAL_UINT(1U, codeOf(reply(set(5U, 1U, "YR=="), true, RotationStore::kPort)));
    TEST_ASSERT_EQUAL_UINT(7U, codeOf(reply(set(6U, 1U, "YQ=="), false, RotationStore::kPort)));
    const auto caps =
        reply(R"({"v":1,"id":7,"op":"dev.caps","args":{}})", false, RotationStore::kPort);
    TEST_ASSERT_NOT_NULL(std::strstr(caps.c_str(), R"("op":"cfg.ca.reset","ver":1)"));
}

/** @brief 核对信封词法、范围、合法时戳和状态精确重放。 */
void testJson()
{
    Fixture f;
    f.load();
    const auto ping =
        R"({"id":4294967295,"op":"dev.status","v":1,"args":{},"ts":9007199254740991})";
    const auto fixed = f.call(ping, {"fixed", 1U});
    TEST_ASSERT_TRUE(fixed.find("\"fix\":\"fixed\"") != fixed.npos);
    TEST_ASSERT_EQUAL_UINT64(kMaxEpoch, f.epoch);
    f.epoch = 0U;
    TEST_ASSERT_TRUE(f.call(ping, {"none", 0U}) == fixed);
    TEST_ASSERT_EQUAL_UINT64(0U, f.epoch);
    TEST_ASSERT_EQUAL_UINT32(2U, codeOf(f.call(R"({"id":1,"op":"no","v":1,"args":{}})")));
    TEST_ASSERT_EQUAL_UINT32(2U, codeOf(f.call(R"({"id":2,"op":"dev.caps","v":2,"args":{}})")));
    TEST_ASSERT_EQUAL_UINT32(1U, codeOf(f.call(R"({"id":3,"op":"dev.caps","v":1})")));
    TEST_ASSERT_EQUAL_UINT32(1U, codeOf(f.call(R"({"id":4,"op":)")));
    TEST_ASSERT_TRUE(f.call(R"({"args":{"id":8})").empty());
    TEST_ASSERT_TRUE(f.call(R"({"id":4,"\u0069d":5})").empty());
    TEST_ASSERT_TRUE(f.call(R"({"id":00})").empty());
    TEST_ASSERT_TRUE(f.call(std::string(kRxBytes + 1U, ' ')).empty());
    TEST_ASSERT_EQUAL_UINT32(1U,
                             codeOf(f.call("{\"id\":6,\"v\":1,\"op\":\"bad\xff\",\"args\":{}}")));
    TEST_ASSERT_EQUAL_UINT32(1U, codeOf(f.call(R"({"id":7,"op":"dev.caps","v":1e0,"args":{}})")));
    TEST_ASSERT_EQUAL_UINT32(
        3U, codeOf(f.call(R"({"id":8,"op":"fence.get","v":1,"args":{"slot":10}})")));
    TEST_ASSERT_EQUAL_UINT32(
        1U, codeOf(f.call(R"({"id":9,"op":"fence.get","v":1,"args":{"slot":0,"page":1}})")));
    TEST_ASSERT_EQUAL_UINT32(
        3U, codeOf(f.call(R"({"id":10,"op":"dev.status","v":1,"args":{},"ts":9007199254740992})")));
}

/** @brief 验证 UART 分块、大小边界（含内嵌换行/引号）、非法尾引号与随后的 OK。 */
void testLongReceive()
{
    Modem m;
    m.tick();
    m.plainSetup();
    m.connect();
    m.tick();
    m.feed(">");
    m.feed("OK\r\n+QMTPUBEX: 2,0,0\r\n");
    m.tick();
    unsigned txId = 4U;
    for (const size_t length : {512U, 1024U, 1500U, 1501U}) {
        const auto token = std::to_string(length);
        auto json = "{\"id\":" + token + ",\r\n\"v\":1,\"op\":\"dev.status\",\"args\":{}}";
        json.resize(length, ' ');
        m.rx("p2/P2-001/req", json, length);
        m.feed(">");
        TEST_ASSERT_TRUE(m.wire.back().find("\"id\":" + token) != std::string::npos);
        TEST_ASSERT_EQUAL_UINT32(length > kRxBytes ? 10U : 0U, codeOf(m.wire.back()));
        m.feed("OK\r\n+QMTPUBEX: 2," + std::to_string(txId++) + ",0\r\n");
        m.tick();
    }
    // 超限时借用 TX 扫完整 JSON，ID 可以出现在 1500 B 之后。
    const auto longJson = R"({"v":1,"op":"dev.status","args":{},"padding":")" +
                          std::string(1500U, 'x') + R"(","id":1777})";
    m.rx("p2/P2-001/req", longJson, longJson.size());
    m.feed(">");
    TEST_ASSERT_EQUAL_UINT32(10U, codeOf(m.wire.back()));
    m.feed("OK\r\n+QMTPUBEX: 2," + std::to_string(txId) + ",0\r\n");
    m.tick();
    const auto dropBefore = m.mqtt.status(m.now).rxDropped;
    // 缺少闭合引号、尾部多余字符、非目标主题均安全丢弃并保持 AT 同步。
    for (const auto *badLine : {"+QMTRECV: 2,1,\"p2/P2-001/req\",1,\"x\r\nOK\r\n",
                                "+QMTRECV: 2,1,\"p2/P2-001/req\",1,\"x\"extra\r\nOK\r\n",
                                "+QMTRECV: 2,1,\"p2/OTHER/req\",4,\"abcd\"\r\nOK\r\n"}) {
        m.feed("+QMTRECV: 2,0\r\n");
        m.tick();
        m.expect("AT+QMTRECV=2,0\r");
        m.feed(badLine);
        m.tick();
        TEST_ASSERT_FALSE(m.at.busy());
    }
    m.rx("p2/P2-001/req", std::string(1501U, 'x'), 1501U);
    const auto duplicate = R"({"id":17,"v":1,"op":"dev.status","args":{},"padding":")" +
                           std::string(1500U, 'x') + R"(","\u0069d":18})";
    m.rx("p2/P2-001/req", duplicate, duplicate.size());
    TEST_ASSERT_EQUAL_UINT32(dropBefore + 5U, m.mqtt.status(m.now).rxDropped);
    TEST_ASSERT_EQUAL_UINT32(0U, m.at.stats().overflow);
    constexpr std::string_view kValid = R"({"id":2000,"v":1,"op":"dev.status","args":{}})";
    m.rx("p2/P2-001/req", kValid, kValid.size());
    m.feed(">");
    TEST_ASSERT_EQUAL_UINT32(0U, codeOf(m.wire.back()));
}

/** @brief 依据冻结业务上下文初始化存储并执行每个操作样例。 */
void testOperationVectors()
{
    for (const auto &v : vectors::kOperations) {
        Fixture f;
        if (v.name == "dev.status-ok") {
            f.load({3U, 4U}, 1U, 2U);
        } else if (v.name == "fence.sync.commit-ok") {
            f.load({3U, 0U, 4U}, 5U);
        } else if (v.name == "fence.sync.begin-conflict") {
            f.load({3U, 5U}, 1U);
        } else if (v.name == "alarm.profile.set-ok" || v.name == "alarm.profile.set-conflict") {
            f.load({}, 0U, v.name == "alarm.profile.set-ok" ? 2U : 3U);
        } else if (v.name == "fence.list-ok" || v.name.starts_with("fence.get-") ||
                   v.name.starts_with("fence.patch-") || v.name.starts_with("fence.del-") ||
                   v.name.starts_with("fence.sync.") || v.name == "fence.put-staged") {
            f.load({3U, 4U}, 1U);
        } else {
            f.load();
        }
        if (v.name == "fence.put-staged" || v.name == "fence.sync.commit-ok" ||
            v.name == "fence.sync.commit-expired" || v.name == "fence.sync.abort-ok") {
            TEST_ASSERT_EQUAL_UINT32(
                0U,
                codeOf(f.call(
                    R"({"id":1,"v":1,"op":"fence.sync.begin","args":{"txn":55,"if_set_ver":7,"count":1}})")));
            if (v.name == "fence.sync.commit-ok") {
                TEST_ASSERT_EQUAL_UINT32(0U, codeOf(f.call(vectors::kOperations[18].request)));
            } else if (v.name == "fence.sync.commit-expired") {
                f.now = app::fence::kTxnIdleMs;
            }
        }
        const auto actual = f.call(v.request);
        if (v.name.starts_with("fence.get-paged-")) {
            // 冻结的 256 槽/344 B 模型不属于 P2 caps；槽 255 在 P2 应回范围错误。
            TEST_ASSERT_EQUAL_UINT32(3U, codeOf(actual));
        } else if (v.name == "dev.caps-ok" || v.name == "dev.caps-extension" ||
                   v.name == "dev.caps-paged-reader" || v.name == "dev.caps-wire-max") {
            TEST_ASSERT_EQUAL_UINT32(0U, codeOf(actual));
            TEST_ASSERT_NOT_NULL(std::strstr(actual.c_str(), R"("op":"alarm.profile.list")"));
            TEST_ASSERT_NOT_NULL(std::strstr(actual.c_str(), R"("op":"alarm.remote")"));
            const auto canonical = f.call(vectors::kOperations[0].request);
            TEST_ASSERT_TRUE(actual.substr(actual.find("\"data\":")) ==
                             canonical.substr(canonical.find("\"data\":")));
        } else {
            expectJson(actual, v.response, v.name);
        }
        if (v.name == "dev.caps-extension") {
            TEST_ASSERT_EQUAL_UINT64(1796173200000ULL, f.epoch);
        }
    }
}

/** @brief 将记录向量经过固件的 put 解码及两个 get 页读回。 */
void testRecordVectors()
{
    for (const auto &vector : vectors::kRecords) {
        Fixture f;
        f.load();
        const auto put =
            std::string(R"({"id":1,"v":1,"op":"fence.put","args":{"slot":0,"if_ver":0,"rec":")") +
            std::string(vector.rec) + "\",\"crc\":" + std::to_string(vector.crc) + "}}";
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(vector.code, codeOf(f.call(put)), vector.name.data());
        if (vector.code != 0U) {
            TEST_ASSERT_EQUAL_UINT32(0U, f.store.setVer());
            continue;
        }
        const auto bytes = unhex(vector.hex);
        std::span<uint8_t> record;
        TEST_ASSERT_TRUE(fw::isOk(f.store.get(0U, f.scratch, record)));
        TEST_ASSERT_TRUE(std::ranges::equal(record, bytes));
        const auto page0 = f.call(R"({"id":2,"v":1,"op":"fence.get","args":{"slot":0}})");
        const auto start = page0.find("\"rec\":\"") + 7U;
        TEST_ASSERT_TRUE(
            page0.find(std::string(vector.rec.substr(0U, (kPageBytes / 3U) * 4U)), start) == start);
        const bool paged = bytes.size() > kPageBytes;
        const auto page1 =
            f.call(R"({"id":3,"v":1,"op":"fence.get","args":{"slot":0,"page":1,"if_ver":1}})");
        TEST_ASSERT_EQUAL_UINT32(paged ? 0U : 3U, codeOf(page1));
        if (paged) {
            TEST_ASSERT_TRUE(page1.find(vector.rec.substr((kPageBytes / 3U) * 4U)) != page1.npos);
        }
    }
    Fixture f;
    f.load();
    for (const auto value : {"AB==", "AAB=", "--__", "AA A", "AA=A"}) {
        const auto request =
            std::string(
                R"({"id":1,"v":1,"op":"fence.put","args":{"slot":0,"if_ver":0,"crc":0,"rec":")") +
            value + "\"}}";
        TEST_ASSERT_EQUAL_UINT32(1U, codeOf(f.call(request)));
        f.requests.clear();
    }
}

/** @brief 按冻结事件向量核对设备编码，并验证 v1.1 结构化遥测与扩展操作。 */
void testMessageVectors()
{
    web::JsonWriter writer;
    std::array<char, kTxBytes> out{};
    unsigned alarmCase = 0U;
    for (const auto &v : vectors::kMessages) {
        if (v.valid && v.schema == "fence.changed") {
            Event value{.ver = 4U,
                        .setVer = 8U,
                        .slot = 0U,
                        .source = app::fence::Src::kWeb,
                        .kind = EventKind::kChanged};
            if (v.payload.find("\"scope\":\"set\"") != v.payload.npos) {
                value.setVer = 9U;
                value.slot = app::fence::kNoSlot;
                value.source = app::fence::Src::kMqtt;
            }
            expectJson(event(writer, out, value, "1.2.3"), v.payload, v.schema);
        } else if (v.valid && v.schema == "fence.alarm") {
            const bool enter = alarmCase++ == 0U;
            Event value{.position = {-300000000, 1200000000},
                        .ver = 4U,
                        .slot = 0U,
                        .kind = EventKind::kAlarm,
                        .enter = enter,
                        .alarm = enter};
            if (enter) {
                value.stamp = {1796173200000ULL, app::fence::TimeSource::kGnss};
            }
            expectJson(event(writer, out, value, "1.2.3"), v.payload, v.schema);
        } else if (v.valid && v.schema == "dev.boot") {
            expectJson(event(writer, out, {.setVer = 7U, .kind = EventKind::kBoot}, "1.2.3"),
                       v.payload, v.schema);
        } else if (v.valid && v.schema == "net") {
            expectJson(event(writer, out, {.ver = 60000U, .kind = EventKind::kNet}, "1.2.3"),
                       v.payload, v.schema);
        }
    }
}

/** @brief 核对 v1.1 结构化遥测、dev.status 健康字段、alarm.profile.list 与 alarm.remote。 */
void testV11Extensions()
{
    web::JsonWriter writer;
    std::array<char, kTxBytes> out{};
    const DeviceState full{.fix = "fixed",
                           .alarm = 1U,
                           .setVer = 7U,
                           .profileRev = 2U,
                           .netRtk = true,
                           .posValid = true,
                           .latE7 = 312304160,
                           .lonE7 = -1214737010,
                           .altMm = -3500,
                           .sats = 18U,
                           .soc = 85U,
                           .charging = false,
                           .csq = 24U,
                           .uptimeS = 3600U,
                           .remoteAlarm = true};
    expectJson(
        telemetry(writer, out, "$GPGGA,1\r\n", full),
        R"({"v":1,"fix":"fixed","alarm":1,"set_ver":7,"profile_rev":2,"net_rtk":1,"lat":31.2304160,"lon":-121.4737010,"alt_m":-3.500,"sats":18,"soc":85,"charging":0,"csq":24,"gga":"$GPGGA,1"})",
        "v11-telemetry-full");
    expectJson(telemetry(writer, out, {}, {"none", 2U, 0U, 0U}),
               R"({"v":1,"fix":"none","alarm":2,"set_ver":0,"profile_rev":0})",
               "v11-telemetry-minimal");

    Fixture f;
    f.load();
    expectJson(
        f.call(R"({"v":1,"id":500,"op":"dev.status","args":{}})", full),
        R"({"v":1,"id":500,"code":0,"msg":"ok","data":{"net":"online","fix":"fixed","set_ver":0,"alarm":1,"profile_rev":0,"soc":85,"charging":0,"csq":24,"uptime_s":3600,"net_rtk":1,"remote_alarm":1}})",
        "v11-status-health");

    // 写入全部 16 条档案（含最宽 4 位 blink_ms），验证 alarm.profile.list 单包 <=1024 B。
    for (uint32_t i = 0U; i < app::fence::kTypes; ++i) {
        const std::string blink = i == 0U ? "null" : i == 1U ? "0" : "2000";
        const std::string setReq = R"({"v":1,"id":)" + std::to_string(600U + i) +
                                   R"(,"op":"alarm.profile.set","args":{"type":)" +
                                   std::to_string(i) + R"(,"if_profile_rev":)" + std::to_string(i) +
                                   R"(,"mode":)" + std::to_string(i % 4U) + R"(,"sound":)" +
                                   std::to_string(i % 4U) + R"(,"blink_ms":)" + blink +
                                   R"(,"motor":)" + std::to_string(i % 2U) + "}}";
        TEST_ASSERT_EQUAL_UINT32(0U, codeOf(f.call(setReq)));
    }
    const auto listResp = f.call(R"({"v":1,"id":4294967295,"op":"alarm.profile.list","args":{}})");
    TEST_ASSERT_EQUAL_UINT32(0U, codeOf(listResp));
    TEST_ASSERT_TRUE(listResp.size() <= kTxBytes);
    TEST_ASSERT_NOT_NULL(std::strstr(listResp.c_str(), R"("profile_rev":16)"));
    TEST_ASSERT_NOT_NULL(std::strstr(listResp.c_str(),
                                     R"({"type":0,"mode":0,"sound":0,"blink_ms":null,"motor":0})"));
    TEST_ASSERT_NOT_NULL(
        std::strstr(listResp.c_str(), R"({"type":1,"mode":1,"sound":1,"blink_ms":0,"motor":1})"));
    TEST_ASSERT_NOT_NULL(std::strstr(
        listResp.c_str(), R"({"type":15,"mode":3,"sound":3,"blink_ms":2000,"motor":1})"));
    // 缓存重放返回完全一致的 16 条档案。
    TEST_ASSERT_TRUE(f.call(R"({"v":1,"id":4294967295,"op":"alarm.profile.list","args":{}})") ==
                     listResp);

    // alarm.remote：合法开/关、同 ID 幂等重放不重复触发、非法参数回 1/3、带 ts 走 kLink 校时。
    expectJson(f.call(R"({"v":1,"id":700,"op":"alarm.remote","args":{"active":1}})"),
               R"({"v":1,"id":700,"code":0,"msg":"ok","data":{"active":1}})", "alarm-remote-on");
    const auto onEvt = f.requests.takeRemoteAlarm();
    TEST_ASSERT_TRUE(onEvt.has_value() && *onEvt);
    expectJson(f.call(R"({"v":1,"id":700,"op":"alarm.remote","args":{"active":1}})"),
               R"({"v":1,"id":700,"code":0,"msg":"ok","data":{"active":1}})",
               "alarm-remote-replay");
    TEST_ASSERT_FALSE(f.requests.takeRemoteAlarm().has_value());
    expectJson(
        f.call(R"({"v":1,"id":701,"op":"alarm.remote","args":{"active":0},"ts":1796282400000})"),
        R"({"v":1,"id":701,"code":0,"msg":"ok","data":{"active":0}})", "alarm-remote-off");
    const auto offEvt = f.requests.takeRemoteAlarm();
    TEST_ASSERT_TRUE(offEvt.has_value() && !*offEvt);
    TEST_ASSERT_EQUAL_UINT64(1796282400000ULL, f.epoch);
    TEST_ASSERT_EQUAL_UINT32(1U,
                             codeOf(f.call(R"({"v":1,"id":702,"op":"alarm.remote","args":{}})")));
    TEST_ASSERT_EQUAL_UINT32(
        3U, codeOf(f.call(R"({"v":1,"id":703,"op":"alarm.remote","args":{"active":2}})")));
    TEST_ASSERT_FALSE(f.requests.takeRemoteAlarm().has_value());
}

/** @brief 验证缓存消重、旧页重建、最近页保证及断线事务拒绝。 */
void testCacheAndSession()
{
    Fixture f;
    f.load({3U, 1U}, 3U);
    constexpr auto first = R"({"id":30,"v":1,"op":"fence.get","args":{"slot":0,"if_ver":3}})";
    constexpr auto second = R"({"id":31,"v":1,"op":"fence.get","args":{"slot":1}})";
    constexpr auto patch0 =
        R"({"id":32,"v":1,"op":"fence.patch","args":{"slot":0,"if_ver":3,"enable":0}})";
    constexpr auto patch1 =
        R"({"id":33,"v":1,"op":"fence.patch","args":{"slot":1,"if_ver":1,"enable":0}})";
    TEST_ASSERT_EQUAL(Dispatch::kPending, f.dispatch(first));
    TEST_ASSERT_EQUAL(Dispatch::kDrop, f.dispatch(first));
    f.pump();
    const auto old0 = f.response();
    const auto old1 = f.call(second);
    TEST_ASSERT_EQUAL_UINT32(0U, codeOf(f.call(patch1)));
    TEST_ASSERT_TRUE(f.call(first) == old0);  // 另一个槽推进 set_ver，原 get 页不变。
    TEST_ASSERT_TRUE(f.call(second) == old1); // 较老页重建不会驱逐最新页。
    const auto write = f.call(patch0);
    TEST_ASSERT_EQUAL_UINT32(0U, codeOf(write));
    TEST_ASSERT_EQUAL_UINT32(9U, codeOf(f.call(first)));
    TEST_ASSERT_TRUE(f.call(patch0) == write);
    for (uint32_t i = 40U; i < 48U; ++i) {
        TEST_ASSERT_EQUAL_UINT32(0U, codeOf(f.call("{\"id\":" + std::to_string(i) +
                                                   ",\"v\":1,\"op\":\"dev.caps\",\"args\":{}}")));
    }
    TEST_ASSERT_EQUAL_UINT32(9U, codeOf(f.call(patch0)));
    f.accept = false;
    const auto busy = f.call(vectors::kOperations[4].request);
    TEST_ASSERT_EQUAL_UINT32(5U, codeOf(busy));
    f.accept = true;
    TEST_ASSERT_TRUE(f.call(vectors::kOperations[4].request) == busy);

    TEST_ASSERT_EQUAL_UINT32(
        0U,
        codeOf(f.call(
            R"({"id":60,"v":1,"op":"fence.sync.begin","args":{"txn":12,"count":0,"if_set_ver":6}})")));
    f.store.expire(f.now, true);
    TEST_ASSERT_EQUAL_UINT32(
        8U, codeOf(f.call(R"({"id":61,"v":1,"op":"fence.sync.commit","args":{"txn":12}})")));
}

} // namespace

extern "C" {
/** @brief Unity 用例初始化。 */
void setUp() {}
/** @brief Unity 用例清理。 */
void tearDown() {}
}

/** @brief 运行 MQTT 主机测试。 @retval Unity 状态。 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testTls);
    RUN_TEST(testCaProtocol);
    RUN_TEST(testCaRotation);
    RUN_TEST(testRecoveryTiming);
    RUN_TEST(testLinkRecovery);
    RUN_TEST(testFailureDiagnostics);
    RUN_TEST(testPhoneStatus);
    RUN_TEST(testCaUploadAtFailure);
    RUN_TEST(testOpenAtFailure);
    RUN_TEST(testConnFailureDuringStop);
    RUN_TEST(testStepNames);
    RUN_TEST(testConnFailureWithLinkLost);
    RUN_TEST(testTranscript);
    RUN_TEST(testSubscribeRejectedStaysStandard);
    RUN_TEST(testReliableAlarmEventAck);
    RUN_TEST(testRemoteAlarmFlag);
    RUN_TEST(testBootPublishRetryBackoff);
    RUN_TEST(testConnectIdentity);
    RUN_TEST(testConnectIdentityMax);
    RUN_TEST(testConnectIdentityDuringBackoff);
    RUN_TEST(testReconnectWhileConfigUnstable);
    RUN_TEST(testConfigErrorClosesModemSlot);
    RUN_TEST(testRecovery);
    RUN_TEST(testRecoveryEvent);
    RUN_TEST(testAtSharing);
    RUN_TEST(testJson);
    RUN_TEST(testLongReceive);
    RUN_TEST(testOperationVectors);
    RUN_TEST(testRecordVectors);
    RUN_TEST(testMessageVectors);
    RUN_TEST(testV11Extensions);
    RUN_TEST(testCacheAndSession);
    return UNITY_END();
}
