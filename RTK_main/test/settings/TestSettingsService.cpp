// settings::Service host 单元测试（ADR-0018 §2.3/§2.4/§6 Q2）。
// 覆盖查键、权限（含 MQTT 白名单与工厂解锁）、动态能力域、编码、异步 post/poll/cancel、get 与 forEach。
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "settings/Service.hpp"
#include "settings/CfgKeys.hpp"
#include "unity.h"

namespace {

/** 主机桩后端状态：记录最后一次 post 的命令与模拟响应。 */
struct MockBackendState final {
    settings::GnssCaps caps{};
    bool gnssEnabled = true;
    fw::Result nextPostResult = fw::Result::kOk;
    settings::PollState nextPollState = settings::PollState::kDone;
    fw::CommandResult nextPollResult{};

    int postCalls = 0;
    int cancelCalls = 0;
    settings::Owner lastOwner = settings::Owner::kNone;
    settings::Caller lastCaller = settings::Caller::kConsole;
    fw::Command lastCmd{};
    uint32_t nextSeq = 1U;
    settings::Ticket lastCancelled{};

    int32_t curRateHz = 10;
    bool curPairNext = true;
    std::string_view curSn = "P2A0001";
};

/**
 * @brief  构造 CM680 10 Hz 测试能力快照
 * @retval 填充好的 GnssCaps
 */
settings::GnssCaps makeCm680Caps() noexcept
{
    settings::GnssCaps caps{};
    caps.valid = true;
    caps.navRateHz = 10U;
    caps.navRatesHz = {1, 2, 5, 10};
    caps.navRateCount = 4U;
    const settings::PeriodDomain std10{{0, 100, 200, 500, 1000}, 5U, true};
    caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGga)] = std10;
    caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGsa)] = {{0, 1000}, 2U, true};
    caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGsv)] = {{0, 1000, 5000}, 3U, true};
    caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGst)] = std10;
    caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kRmc)] = std10;
    caps.constMask = 0U;
    return caps;
}

/**
 * @brief  把 MockBackendState 绑定到 settings::Service
 * @param  st:  桩状态
 * @param  svc: 待绑定服务
 */
void bindMock(MockBackendState &st, settings::Service &svc) noexcept
{
    settings::Backend b{};
    b.ctx = &st;
    b.post = [](void *ctx, settings::Owner owner, const fw::Command &cmd, settings::Caller caller,
                settings::Ticket &out) noexcept -> fw::Result {
        auto &s = *static_cast<MockBackendState *>(ctx);
        ++s.postCalls;
        s.lastOwner = owner;
        s.lastCaller = caller;
        s.lastCmd = cmd;
        if (!fw::isOk(s.nextPostResult)) {
            out = settings::Ticket{};
            return s.nextPostResult;
        }
        out = settings::Ticket{.seq = s.nextSeq++, .slot = 0U, .owner = owner};
        return fw::Result::kOk;
    };
    b.poll = [](void *ctx, const settings::Ticket &t,
                fw::CommandResult &out) noexcept -> settings::PollState {
        const auto &s = *static_cast<const MockBackendState *>(ctx);
        if (s.nextPollState == settings::PollState::kDone) {
            out = s.nextPollResult;
            out.seq = t.seq;
        }
        return s.nextPollState;
    };
    b.cancel = [](void *ctx, const settings::Ticket &t) noexcept {
        auto &s = *static_cast<MockBackendState *>(ctx);
        ++s.cancelCalls;
        s.lastCancelled = t;
    };
    b.get = [](void *ctx, settings::KeyId id, settings::Value &out) noexcept -> bool {
        const auto &s = *static_cast<const MockBackendState *>(ctx);
        switch (id) {
        case settings::KeyId::kGnssRate:
            out = settings::Value{.kind = settings::ValueKind::kInt, .number = s.curRateHz};
            return true;
        case settings::KeyId::kBtPairNext:
            out = settings::Value{.kind = settings::ValueKind::kBool, .boolVal = s.curPairNext};
            return true;
        case settings::KeyId::kFactorySn:
            out = settings::Value{.kind = settings::ValueKind::kString};
            std::memcpy(out.text.data(), s.curSn.data(), s.curSn.size());
            out.textLen = static_cast<uint8_t>(s.curSn.size());
            return true;
        default:
            return false;
        }
    };
    b.gnssCaps = [](void *ctx) noexcept -> settings::GnssCaps {
        return static_cast<const MockBackendState *>(ctx)->caps;
    };
    b.gnssEnabled = [](void *ctx) noexcept -> bool {
        return static_cast<const MockBackendState *>(ctx)->gnssEnabled;
    };
    svc.bindBackend(b);
}

/**
 * @brief  校验权限规则：MQTT 对只读及未开放键返回 kLocked，factory.sn 未解锁返回 kLocked
 */
void testPermissionsAndFactoryLock()
{
    MockBackendState st{};
    st.caps = makeCm680Caps();
    settings::Service svc{};
    bindMock(st, svc);

    settings::Ticket t{};
    // 只读和未开放键都拒绝 MQTT 写。
    for (const auto &spec : settings::keyTable()) {
        if ((spec.access & settings::access::kMqtt) != 0U) {
            continue;
        }
        TEST_ASSERT_EQUAL(
            static_cast<int>(settings::Error::kLocked),
            static_cast<int>(svc.set(spec.name, "1", settings::Caller::kMqtt, t, true)));
        TEST_ASSERT_EQUAL_UINT32(0U, t.seq);
    }
    TEST_ASSERT_EQUAL_INT(0, st.postCalls);

    // factory.sn 未解锁拒绝，解锁后成功 post。
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kLocked),
        static_cast<int>(svc.set("factory.sn", "P2B0001", settings::Caller::kWeb, t, false)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kOk),
        static_cast<int>(svc.set("factory.sn", "P2B0001", settings::Caller::kWeb, t, true)));
    TEST_ASSERT_EQUAL_UINT32(1U, t.seq);
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kStorage), static_cast<int>(t.owner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbStorageSaveSn, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(7U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_MEMORY("P2B0001", st.lastCmd.args.data(), 7U);
}

/**
 * @brief  校验未知键、域外值 bad_value、未支持键 unsupported、队列满 busy 与编码正确性
 */
void testValidationEncodingAndErrors()
{
    MockBackendState st{};
    st.caps = makeCm680Caps();
    settings::Service svc{};
    bindMock(st, svc);

    settings::Ticket t{};
    // 未知键
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kUnknownKey),
                      static_cast<int>(svc.set("no.such.key", "1", settings::Caller::kWeb, t)));
    // 星座 v1 未支持
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kUnsupported),
                      static_cast<int>(svc.set("gnss.const.gps", "1", settings::Caller::kWeb, t)));
    // CM680 GSA 域外值 -> bad_value
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kBadValue),
                      static_cast<int>(svc.set("gnss.out.gsa", "100", settings::Caller::kWeb, t)));
    // CM680 GSV 5000 ms (0.2 Hz) -> 合法并编码为 -5
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.out.gsv", "5000", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kGnss), static_cast<int>(st.lastOwner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetOut, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(2U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_UINT8(1U, st.lastCmd.args[0]);
    TEST_ASSERT_EQUAL_INT8(-5, static_cast<int8_t>(st.lastCmd.args[1])); // index 1 (kSatsInfo)

    // 后端返回 kBusy -> Error::kBusy 且票据保持无效
    st.nextPostResult = fw::Result::kBusy;
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kBusy),
                      static_cast<int>(svc.set("gnss.rate", "5", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL_UINT32(0U, t.seq);

    // poll / cancel 透传
    st.nextPostResult = fw::Result::kOk;
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.rate", "10", settings::Caller::kWeb, t)));
    fw::CommandResult res{};
    st.nextPollState = settings::PollState::kDone;
    st.nextPollResult = {.seq = 0U, .status = fw::Result::kOk, .detail = 0};
    TEST_ASSERT_EQUAL(static_cast<int>(settings::PollState::kDone),
                      static_cast<int>(svc.poll(t, res)));
    TEST_ASSERT_EQUAL_UINT32(t.seq, res.seq);

    svc.cancel(t);
    TEST_ASSERT_EQUAL_INT(1, st.cancelCalls);
    TEST_ASSERT_EQUAL_UINT32(t.seq, st.lastCancelled.seq);
}

/**
 * @brief  校验 get()、domain()、forEach() 与未探测/禁用 GNSS 时隐藏对应键
 */
void testGetDomainAndForEach()
{
    MockBackendState st{};
    st.caps = makeCm680Caps();
    settings::Service svc{};
    bindMock(st, svc);

    settings::Value v{};
    TEST_ASSERT_TRUE(svc.get("gnss.rate", v));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::ValueKind::kInt), static_cast<int>(v.kind));
    TEST_ASSERT_EQUAL_INT32(10, v.number);
    TEST_ASSERT_TRUE(svc.get("bt.pair_next", v));
    TEST_ASSERT_TRUE(v.boolVal);
    TEST_ASSERT_TRUE(svc.get("factory.sn", v));
    TEST_ASSERT_TRUE(v.textView() == "P2A0001");
    // 只写键不返回快照
    TEST_ASSERT_FALSE(svc.get("bt.wl.add", v));
    TEST_ASSERT_FALSE(svc.get("bt.wl.del", v));

    settings::Domain d{};
    TEST_ASSERT_TRUE(svc.domain("gnss.out.gsv", d));
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_EQUAL_size_t(3U, d.values().size());
    TEST_ASSERT_EQUAL_INT32(5000, d.values()[2]);

    // 未识别 GNSS 型号时，gnss.rate 与 gnss.out.* 的 domain.supported 必须为 false。
    st.caps = settings::GnssCaps{};
    TEST_ASSERT_TRUE(svc.domain("gnss.rate", d));
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_TRUE(svc.domain("gnss.gga_gate.min_sats", d));
    TEST_ASSERT_TRUE(d.supported);
    TEST_ASSERT_EQUAL_INT32(0, d.minValue);
    TEST_ASSERT_EQUAL_INT32(40, d.maxValue);

    // 禁用 GNSS 时，GGA 门控与预探测静态回退均变为不支持。
    st.gnssEnabled = false;
    TEST_ASSERT_TRUE(svc.domain("gnss.gga_gate.enabled", d));
    TEST_ASSERT_FALSE(d.supported);
    settings::Ticket t{};
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kUnsupported),
                      static_cast<int>(svc.set("gnss.rate", "5", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kUnsupported),
        static_cast<int>(svc.set("gnss.out.gga", "1000", settings::Caller::kConsole, t)));

    // 探测未完成（gnssEnabled && !caps.valid）时：domain 仍为 false（隐藏网页 caps），
    // 但 set() 对 gnss.rate / gnss.out.* 按静态范围校验放行（P2-1/P2-2），对 gnss.ppp 仍报 unsupported。
    st.gnssEnabled = true;
    st.caps = settings::GnssCaps{};
    TEST_ASSERT_TRUE(svc.domain("gnss.rate", d));
    TEST_ASSERT_FALSE(d.supported);
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.rate", "20", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetRate, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(20U, st.lastCmd.args[0]);
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kBadValue),
                      static_cast<int>(svc.set("gnss.rate", "3", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kOk),
        static_cast<int>(svc.set("gnss.out.gga", "5000", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetOut, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_INT8(-5, static_cast<int8_t>(st.lastCmd.args[1]));
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kBadValue),
        static_cast<int>(svc.set("gnss.out.gga", "150", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kUnsupported),
                      static_cast<int>(svc.set("gnss.ppp", "1", settings::Caller::kPhone, t)));

    size_t count = 0U;
    svc.forEach([&count](const settings::KeySpec &) { ++count; });
    TEST_ASSERT_EQUAL_size_t(57U, count);
}

/**
 * @brief  校验 factory.pn：须解锁、不对 MQTT 与手机开放，只接受空串或 13 位数字
 */
void testFactoryPn()
{
    using settings::Caller;
    using settings::Error;
    MockBackendState st{};
    settings::Service svc{};
    bindMock(st, svc);
    settings::Ticket t{};
    constexpr const char *kPn = "1221160311112";
    TEST_ASSERT_EQUAL(Error::kLocked, svc.set("factory.pn", kPn, Caller::kWeb, t, false));
    TEST_ASSERT_EQUAL(Error::kLocked, svc.set("factory.pn", kPn, Caller::kMqtt, t, true));
    TEST_ASSERT_EQUAL(Error::kLocked, svc.set("factory.pn", kPn, Caller::kPhone, t, true));
    TEST_ASSERT_EQUAL(Error::kOk, svc.set("factory.pn", kPn, Caller::kWeb, t, true));
    TEST_ASSERT_EQUAL_UINT8(settings::kSetPn, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(settings::kPnDigits, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_MEMORY(kPn, st.lastCmd.args.data(), settings::kPnDigits);
    TEST_ASSERT_EQUAL(Error::kOk, svc.set("factory.pn", "", Caller::kConsole, t, true));
    TEST_ASSERT_EQUAL_UINT8(0U, st.lastCmd.argLen);
    for (const char *bad : {"122116031111", "12211603111121", "122116031111A", "1221160311 12"}) {
        TEST_ASSERT_EQUAL(Error::kBadValue, svc.set("factory.pn", bad, Caller::kWeb, t, true));
    }
}

/**
 * @brief  校验 4G 键经 Service 的权限与投递：本地调用方可写并投递到 kStorage，MQTT 仅拒绝未开放项
 */
void testNetKeysPermissionsAndPost()
{
    MockBackendState st{};
    st.caps = makeCm680Caps();
    settings::Service svc{};
    bindMock(st, svc);
    settings::Ticket t{};
    for (const char *name : {"net.enable", "net.apn", "net.user", "net.pass", "ntrip.host",
                             "ntrip.enable", "ntrip.port", "ntrip.mount", "ntrip.user",
                             "ntrip.pass", "ntrip.gga_interval", "rtcm.source"}) {
        const auto status = svc.set(name, "1", settings::Caller::kMqtt, t);
        const std::string_view key{name};
        TEST_ASSERT_EQUAL(key == "net.enable"       ? settings::Error::kLocked
                          : key.starts_with("net.") ? settings::Error::kOk
                          : key == "rtcm.source"    ? settings::Error::kBadValue
                                                    : settings::Error::kUnsupported,
                          status);
    }
    TEST_ASSERT_EQUAL_INT(3, st.postCalls);
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("net.apn", "cmnet", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kStorage), static_cast<int>(t.owner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbStorageSetNetApn, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(5U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kLocked),
                      static_cast<int>(svc.set("net.enable", "1", settings::Caller::kPhone, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("net.enable", "1", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbStorageSetNetEnable, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(1U, st.lastCmd.args[0]);
    // net.* 读回由 SettingsBackend 实现（见 tools/main_host_check 的 NetSettingsCheck）。
}

/** @brief 验证组写校验、长主机名和 MQTT 配置的手机权限。 */
void testNtripGroupValidation()
{
    using settings::Caller;
    using settings::Error;
    using settings::KeyId;
    struct State {
        size_t calls = 0U;
        size_t fieldCount = 0U;
        size_t hostLength = 0U;
    } state;
    settings::Service service{};
    service.bindBackend({.ctx = &state,
                         .postNetGroup = [](void *ctx, std::span<const settings::FieldWrite> fields,
                                            Caller, settings::Ticket &ticket) noexcept {
                             auto &capture = *static_cast<State *>(ctx);
                             ++capture.calls;
                             capture.fieldCount = fields.size();
                             capture.hostLength = fields.front().value.size();
                             ticket = {.seq = 1U, .slot = 0U, .owner = settings::Owner::kNet};
                             return fw::Result::kOk;
                         }});
    std::array writes{settings::FieldWrite{KeyId::kNtripHost, "caster.example"},
                      settings::FieldWrite{KeyId::kNtripPort, "65536"},
                      settings::FieldWrite{KeyId::kNtripPass, "fake"}};
    settings::Ticket ticket{};
    TEST_ASSERT_EQUAL(Error::kBadValue, service.setNetGroup(writes, Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL_size_t(0U, state.calls);
    writes[1].value = "2101";
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(writes, Caller::kMqtt, ticket));
    TEST_ASSERT_EQUAL_size_t(1U, state.calls);
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(writes, Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL_size_t(2U, state.calls);
    TEST_ASSERT_EQUAL_size_t(3U, state.fieldCount);
    std::array<char, 64U> host{};
    host.fill('a');
    TEST_ASSERT_EQUAL(Error::kOk, service.set("ntrip.host", {host.data(), host.size() - 1U},
                                              Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL_size_t(3U, state.calls);
    TEST_ASSERT_EQUAL_size_t(63U, state.hostLength);
    TEST_ASSERT_EQUAL(Error::kBadValue,
                      service.set("ntrip.host", {host.data(), host.size()}, Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL_size_t(3U, state.calls);

    const std::array mqttWrites{settings::FieldWrite{KeyId::kMqttHost, "broker.example"},
                                settings::FieldWrite{KeyId::kMqttPort, "8883"},
                                settings::FieldWrite{KeyId::kMqttTls, "1"}};
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(mqttWrites, Caller::kMqtt, ticket));
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(mqttWrites, Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL_size_t(5U, state.calls);
    TEST_ASSERT_EQUAL(Error::kBadValue, service.set("mqtt.interval", "3601", Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL(Error::kBadValue, service.set("mqtt.pass", "bad;val", Caller::kWeb, ticket));
    const std::array mixed{mqttWrites.front(), writes.front()};
    TEST_ASSERT_EQUAL(Error::kUnknownKey, service.setNetGroup(mixed, Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL_size_t(5U, state.calls);

    const std::array phoneMqttWrites{settings::FieldWrite{KeyId::kMqttEnable, "1"},
                                     settings::FieldWrite{KeyId::kMqttHost, "broker.example"},
                                     settings::FieldWrite{KeyId::kMqttPort, "8883"},
                                     settings::FieldWrite{KeyId::kMqttPass, "fake"}};
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(phoneMqttWrites, Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL_size_t(6U, state.calls);
    TEST_ASSERT_EQUAL_size_t(4U, state.fieldCount);
    // 0x33 v3 允许 Nav App 写 TLS 与上报间隔。
    const std::array tls{settings::FieldWrite{KeyId::kMqttTls, "1"}};
    const std::array interval{settings::FieldWrite{KeyId::kMqttInterval, "5"}};
    const std::array badInterval{settings::FieldWrite{KeyId::kMqttInterval, "0"}};
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(tls, Caller::kMqtt, ticket));
    TEST_ASSERT_EQUAL(Error::kBadValue, service.setNetGroup(badInterval, Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL_size_t(7U, state.calls);
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(tls, Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL(Error::kOk, service.setNetGroup(interval, Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL_size_t(9U, state.calls);
    TEST_ASSERT_EQUAL(Error::kOk, service.set("ntrip.tls", "1", Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL(Error::kBadValue, service.set("ntrip.tls", "2", Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL(Error::kOk, service.set("ntrip.tls", "1", Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL(Error::kOk, service.set("ntrip.tls", "0", Caller::kConsole, ticket));
    TEST_ASSERT_EQUAL_size_t(12U, state.calls);

    for (const auto key : {"ntrip.user", "ntrip.pass"}) {
        TEST_ASSERT_EQUAL(Error::kOk, service.set(key, {host.data(), 63U}, Caller::kWeb, ticket));
        TEST_ASSERT_EQUAL(Error::kBadValue,
                          service.set(key, {host.data(), 64U}, Caller::kWeb, ticket));
    }
    TEST_ASSERT_EQUAL(Error::kLocked, service.set("ntrip.rev2", "1", Caller::kPhone, ticket));
    TEST_ASSERT_EQUAL(Error::kBadValue, service.set("ntrip.rev2", "2", Caller::kWeb, ticket));
    TEST_ASSERT_EQUAL(Error::kOk, service.set("ntrip.rev2", "1", Caller::kConsole, ticket));
    std::array<char, 64U> longId{};
    longId.fill('i');
    for (const auto key : {"mqtt.client_id", "mqtt.user"}) {
        const auto *spec = settings::findKey(key);
        TEST_ASSERT_NOT_NULL(spec);
        TEST_ASSERT_EQUAL_PTR(spec, settings::keyAt(spec->id));
        TEST_ASSERT_EQUAL(Error::kOk, service.set(key, "subway1", Caller::kMqtt, ticket));
        for (const auto caller : {Caller::kPhone, Caller::kWeb, Caller::kConsole}) {
            TEST_ASSERT_EQUAL(Error::kOk, service.set(key, "123456789012345", caller, ticket));
            TEST_ASSERT_EQUAL(Error::kOk, service.set(key, "", caller, ticket));
        }
        TEST_ASSERT_EQUAL(Error::kOk, service.set(key, {longId.data(), longId.size() - 1U},
                                                  Caller::kWeb, ticket));
        const auto calls = state.calls;
        TEST_ASSERT_EQUAL(Error::kBadValue,
                          service.set(key, {longId.data(), longId.size()}, Caller::kWeb, ticket));
        for (const auto value : {"a b", "a\"b", "a\\b", "a;b", "a,b", "a\x7f"}) {
            TEST_ASSERT_EQUAL(Error::kBadValue, service.set(key, value, Caller::kWeb, ticket));
        }
        TEST_ASSERT_EQUAL_size_t(calls, state.calls);
    }
    TEST_ASSERT_NULL(settings::findKey("mqtt.tb"));
    TEST_ASSERT_EQUAL(Error::kUnknownKey, service.set("mqtt.tb", "1", Caller::kConsole, ticket));
}

/**
 * @brief  校验 SV3 手机来源（Caller::kPhone）权限与网页隔离（phone.* 不允许 kWeb）
 */
void testPhoneCallerPermissionsAndEncoding()
{
    MockBackendState st{};
    st.caps = makeCm680Caps();
    st.caps.pppSupported = true;
    st.caps.constMask = settings::const_bit::kGps | settings::const_bit::kBds |
                        settings::const_bit::kGlo | settings::const_bit::kGal |
                        settings::const_bit::kSbas;
    settings::Service svc{};
    bindMock(st, svc);

    settings::Ticket t{};
    // 网页不能直接写 phone.height / phone.sn_pn / gnss.ppp / gnss.sat_track。
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kLocked),
        static_cast<int>(svc.set("phone.height", "000000000000F83F", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kLocked),
                      static_cast<int>(svc.set("gnss.ppp", "1", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kLocked),
        static_cast<int>(svc.set("gnss.sat_track", "10,1,1,1,1,1", settings::Caller::kWeb, t)));

    // 手机来源允许写 gnss.ppp / gnss.sat_track / phone.height / phone.sn_pn。
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.ppp", "1", settings::Caller::kPhone, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kGnss), static_cast<int>(st.lastOwner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetPpp, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(1U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_UINT8(1U, st.lastCmd.args[0]);

    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kOk),
        static_cast<int>(svc.set("gnss.sat_track", "12,1,0,1,1,0", settings::Caller::kPhone, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetSatTrack, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(6U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_UINT8(12U, st.lastCmd.args[0]);

    // 网页可写单星座键 gnss.const.*（编码为 2 字节 {constBit, 0/1} 复用 kVerbGnssSetSatTrack）。
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.const.glo", "0", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kGnss), static_cast<int>(st.lastOwner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetSatTrack, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(2U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_UINT8(settings::const_bit::kGlo, st.lastCmd.args[0]);
    TEST_ASSERT_EQUAL_UINT8(0U, st.lastCmd.args[1]);

    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.const.gps", "1", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::const_bit::kGps, st.lastCmd.args[0]);
    TEST_ASSERT_EQUAL_UINT8(1U, st.lastCmd.args[1]);

    // RU1-08：网页可写 gnss.cutoff（0..90），编码为 1 字节角度并复用 kVerbGnssSetSatTrack。
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.cutoff", "20", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kGnss), static_cast<int>(st.lastOwner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetSatTrack, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(1U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_UINT8(20U, st.lastCmd.args[0]);
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kBadValue),
                      static_cast<int>(svc.set("gnss.cutoff", "91", settings::Caller::kWeb, t)));

    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kOk),
        static_cast<int>(svc.set("phone.height", "000000000000F83F", settings::Caller::kPhone, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Owner::kStorage), static_cast<int>(st.lastOwner));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbStorageSetHeight, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(8U, st.lastCmd.argLen);

    const char *snPnHex = "534E3031000000000000000000000000"
                          "504E3031000000000000000000000000";
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kOk),
        static_cast<int>(svc.set("phone.sn_pn", snPnHex, settings::Caller::kPhone, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbStorageSetSnPn, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(32U, st.lastCmd.argLen);
}

/**
 * @brief  校验 ZED-F9P 5 Hz 能力域：拒绝 10 Hz、拒绝 500 ms 非整倍周期，放行 0/200/1000 与 GSV=0
 */
void testF9pFiveHzDomainValidation()
{
    MockBackendState st{};
    st.caps.valid = true;
    st.caps.navRateHz = 5U;
    st.caps.navRatesHz = {1U, 2U, 5U};
    st.caps.navRateCount = 3U;
    const settings::PeriodDomain f9p5Hz{{0U, 200U, 1000U}, 3U, true};
    st.caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGga)] = f9p5Hz;
    st.caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGsa)] = {{0U, 1000U}, 2U, true};
    st.caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGsv)] = {
        {0U, 1000U, 5000U}, 3U, true};
    st.caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kGst)] = f9p5Hz;
    st.caps.outPeriods[static_cast<size_t>(settings::OutKeyIndex::kRmc)] = f9p5Hz;
    settings::Service svc{};
    bindMock(st, svc);

    settings::Ticket t{};
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kBadValue),
                      static_cast<int>(svc.set("gnss.rate", "10", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kBadValue),
                      static_cast<int>(svc.set("gnss.out.gga", "500", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.out.gga", "200", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(static_cast<int>(settings::Error::kOk),
                      static_cast<int>(svc.set("gnss.out.gga", "1000", settings::Caller::kWeb, t)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(settings::Error::kOk),
        static_cast<int>(svc.set("gnss.out.gsv", "0", settings::Caller::kConsole, t)));
    TEST_ASSERT_EQUAL_UINT8(settings::kVerbGnssSetOut, st.lastCmd.verb);
    TEST_ASSERT_EQUAL_UINT8(2U, st.lastCmd.argLen);
    TEST_ASSERT_EQUAL_UINT8(0U, st.lastCmd.args[1]);
}

/** @brief 逐项对照 ADR-0030 §2，独立核对权限位。 */
void testCfgMetadata()
{
    using namespace settings;
    struct Row {
        std::string_view name;
        CfgGroup group;
        MqttMode mode;
    };
    constexpr Row rows[]{
        {"ntrip.enable", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.host", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.port", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.mount", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.user", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.pass", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.rev2", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.gga_interval", CfgGroup::kNtrip, MqttMode::kRw},
        {"rtcm.source", CfgGroup::kNtrip, MqttMode::kRw},
        {"ntrip.tls", CfgGroup::kNtrip, MqttMode::kRw},
        {"gnss.rate", CfgGroup::kGnss, MqttMode::kRw},
        {"gnss.gga_gate.min_sats", CfgGroup::kGnss, MqttMode::kRw},
        {"mqtt.interval", CfgGroup::kReport, MqttMode::kRw},
        {"ind.netlost.enable", CfgGroup::kNetLost, MqttMode::kRw},
        {"ind.netlost.threshold_s", CfgGroup::kNetLost, MqttMode::kRw},
        {"ind.netlost.beep", CfgGroup::kNetLost, MqttMode::kRw},
        {"ind.netlost.mask", CfgGroup::kNetLost, MqttMode::kRw},
        {"spk.volume", CfgGroup::kSpk, MqttMode::kRw},
        {"spk.mute_s", CfgGroup::kSpk, MqttMode::kRw},
        {"spk.delay_s", CfgGroup::kSpk, MqttMode::kRw},
        {"spk.lost_volume", CfgGroup::kSpk, MqttMode::kRw},
        {"spk.lost_tone", CfgGroup::kSpk, MqttMode::kRw},
        {"spk.led", CfgGroup::kSpk, MqttMode::kRw},
        {"spk.vibrate", CfgGroup::kSpk, MqttMode::kRw},
        {"net.apn", CfgGroup::kBearer, MqttMode::kStaged},
        {"net.user", CfgGroup::kBearer, MqttMode::kStaged},
        {"net.pass", CfgGroup::kBearer, MqttMode::kStaged},
        {"net.auth", CfgGroup::kBearer, MqttMode::kStaged},
        {"mqtt.host", CfgGroup::kBearer, MqttMode::kStaged},
        {"mqtt.port", CfgGroup::kBearer, MqttMode::kStaged},
        {"mqtt.user", CfgGroup::kBearer, MqttMode::kStaged},
        {"mqtt.pass", CfgGroup::kBearer, MqttMode::kStaged},
        {"mqtt.client_id", CfgGroup::kBearer, MqttMode::kStaged},
        {"mqtt.tls", CfgGroup::kBearer, MqttMode::kStaged},
        {"gnss.const.gps", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.const.bds", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.const.glo", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.const.gal", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.out.gga", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.out.gsa", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.out.gsv", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.out.gst", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.out.rmc", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.ppp", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.sat_track", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.cutoff", CfgGroup::kNone, MqttMode::kRo},
        {"gnss.gga_gate.enabled", CfgGroup::kNone, MqttMode::kRo},
        {"net.enable", CfgGroup::kNone, MqttMode::kRo},
        {"mqtt.enable", CfgGroup::kNone, MqttMode::kRo},
        {"bt.wl.add", CfgGroup::kNone, MqttMode::kNone},
        {"bt.wl.del", CfgGroup::kNone, MqttMode::kNone},
        {"bt.pair_next", CfgGroup::kNone, MqttMode::kNone},
        {"factory.sn", CfgGroup::kNone, MqttMode::kNone},
        {"factory.pn", CfgGroup::kNone, MqttMode::kNone},
        {"factory.hw_rev", CfgGroup::kNone, MqttMode::kNone},
        {"phone.height", CfgGroup::kNone, MqttMode::kNone},
        {"phone.sn_pn", CfgGroup::kNone, MqttMode::kNone},
    };
    TEST_ASSERT_EQUAL_size_t(keyTable().size(), std::size(rows));
    for (const auto &row : rows) {
        const auto *spec = findKey(row.name);
        TEST_ASSERT_NOT_NULL(spec);
        const auto meta = cfgMeta(spec->id);
        TEST_ASSERT_EQUAL(row.group, meta.group);
        TEST_ASSERT_EQUAL(row.mode, meta.mqtt);
        TEST_ASSERT_EQUAL(row.mode == MqttMode::kRw || row.mode == MqttMode::kStaged,
                          (spec->access & access::kMqtt) != 0U);
    }
    TEST_ASSERT_NULL(findKey("pair.phone_confirm"));
    TEST_ASSERT_NULL(findKey("pair.factory_bypass"));
}

/** @brief 验证每个告警键的边界和四种调用方。 */
void testAlarmMatrix()
{
    using namespace settings;
    struct Row {
        KeyId id;
        const char *min;
        const char *max;
        const char *low;
        const char *high;
    };
    constexpr Row rows[]{
        {kNetLostEnable, "0", "1", "-1", "2"},   {kNetLostThreshold, "10", "3600", "9", "3601"},
        {kNetLostBeep, "0", "1", "-1", "2"},     {kNetLostMask, "1", "7", "0", "8"},
        {kSpkVolume, "0", "100", "-1", "101"},   {kSpkMute, "0", "65535", "-1", "65536"},
        {kSpkDelay, "0", "60", "-1", "61"},      {kSpkLostVolume, "0", "255", "101", "256"},
        {kSpkLostTone, "0", "255", "-1", "256"}, {kSpkLed, "0", "1", "-1", "2"},
        {kSpkVibrate, "0", "1", "-1", "2"}};
    MockBackendState state{};
    Service service{};
    bindMock(state, service);
    Ticket ticket{};
    for (const auto &row : rows) {
        const auto *spec = keyAt(row.id);
        TEST_ASSERT_NOT_NULL(spec);
        for (const auto caller : {Caller::kConsole, Caller::kWeb, Caller::kPhone, Caller::kMqtt}) {
            const bool locked = caller == Caller::kPhone && row.id >= kSpkVolume;
            for (const auto *value : {row.min, row.max, row.low, row.high}) {
                const bool valid = value == row.min || value == row.max;
                const auto before = state.postCalls;
                TEST_ASSERT_EQUAL(locked  ? Error::kLocked
                                  : valid ? Error::kOk
                                          : Error::kBadValue,
                                  service.set(spec->name, value, caller, ticket));
                TEST_ASSERT_EQUAL_INT(before + (valid && !locked ? 1 : 0), state.postCalls);
            }
        }
    }
    const std::array mixed{FieldWrite{kSpkVolume, "100"}, FieldWrite{kNetLostBeep, "1"}};
    TEST_ASSERT_EQUAL(Error::kUnknownKey, service.setNetGroup(mixed, Caller::kMqtt, ticket));
}

} // namespace

/** @brief Unity 每用例前置钩子。 */
void setUp() {}

/** @brief Unity 每用例后置钩子。 */
void tearDown() {}

/**
 * @brief  运行全部 settings::Service 单元测试
 * @retval 0 全部通过
 */
int main()
{
    UNITY_BEGIN();
    RUN_TEST(testCfgMetadata);
    RUN_TEST(testAlarmMatrix);
    RUN_TEST(testPermissionsAndFactoryLock);
    RUN_TEST(testFactoryPn);
    RUN_TEST(testNetKeysPermissionsAndPost);
    RUN_TEST(testNtripGroupValidation);
    RUN_TEST(testValidationEncodingAndErrors);
    RUN_TEST(testGetDomainAndForEach);
    RUN_TEST(testPhoneCallerPermissionsAndEncoding);
    RUN_TEST(testF9pFiveHzDomainValidation);
    return UNITY_END();
}
