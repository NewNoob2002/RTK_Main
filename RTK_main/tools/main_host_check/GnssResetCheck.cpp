// 用真实 GnssModule 和内存 NVS 重现接收机延迟重启与启动切速。
#include "modules/net/NtripGga.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "../../test/fixtures/Cm680Version.hpp"

#include "AppContext.hpp"
#include "BestPosFixture.hpp"
#include "app/SettingsBackend.hpp"
#include "BareBoard.hpp"
#include "board/BoardProfile.hpp"
#include "def/GnssSubDef.hpp"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "fw/Log.hpp"
#include "fw/Trace.hpp"
#include "modules/gnss/GnssCmdPack.hpp"
#include "modules/gnss/GnssKeys.hpp"
#include "modules/storage/StoreKeys.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "rtos/EspStatus.hpp"
#include "settings/Types.hpp"
#include "UbloxExt.hpp"

extern "C" {
#include "nvs.h"
}

namespace rtos {

/** 以测试线程模拟 kIo，并手动推进真实执行器队列。 */
struct ExecutorTestAccess {
    /** @brief 绑定测试线程为执行器所有者。 @param exec: 测试执行器。 @param owner: 测试 TCB。 */
    static void bind(Executor &exec, TaskHandle_t owner) noexcept
    {
        exec.task_ = owner;
        fake_current_task = owner;
    }

    /** @brief 消费本轮排队命令。 @param exec: 测试执行器。 */
    static void drain(Executor &exec) noexcept
    {
        fw::Command cmd{};
        uint32_t count = 0U;
        while (xQueueReceive(exec.cmd_q_, &cmd, 0) == pdTRUE) {
            exec.processCommand(cmd, count);
        }
    }
};

} // namespace rtos

namespace {

constinit app::AppContext s_initialContext{};
constinit app::AppContext s_failureContext{};
constinit app::AppContext s_dispatchContext{};
constinit app::AppContext s_pppContext{};
constinit app::AppContext s_dispatchCmdContext{};
constinit std::array<app::AppContext, 16U> s_targetBaudContexts{};
constinit std::array<app::AppContext, 8U> s_f9pContexts{};
constinit app::AppContext *s_context = &s_initialContext;
uint32_t s_now = 0;
uint32_t s_hostBaud = 0;
uint32_t s_receiverBaud = 460800;
uint32_t s_readyAt = 0;
unsigned s_baudCommands = 0;
unsigned s_gpioChanges = 0;
unsigned s_gpioConfigs = 0;
bool s_p2 = false;
bool s_sentSatsInfo = false;
std::string_view s_bestPosCommand{};
unsigned s_saveCommands = 0;
unsigned s_fresetCommands = 0;
unsigned s_modeBaseCommands = 0;
unsigned s_pppCommands = 0;
unsigned s_satMaskCommands = 0;
bool s_applyBaud = true;
bool s_rejectBaud = false;
bool s_rejectSave = false;
bool s_rejectSatMask = false;
bool s_expectBaudSave = false;
bool s_bootBaudMode = false;
bool s_verifiedAfterBaud = false;
bool s_saveAfterVerify = false;
uint32_t s_baudFailTraces = 0U;
uint32_t s_lastBaudFailTarget = 0U;
uint32_t s_lastBaudFailResult = 0U;
nvs_handle_t s_nvs = 0U;
std::string s_rx;
bool s_f9pMode = false;
std::string_view s_f9pFw = "HPG 1.32";
bool s_f9pDropSatAck = false;
bool s_f9pRecordTx = false;
bool s_f9pFailNextWrite = false;
unsigned s_f9pSatValsets = 0U;
std::string s_f9pTxLog;
std::array<uint8_t, 128U> s_lastF9pSatValset{};
size_t s_lastF9pSatValsetLen = 0U;
bool s_f9pNakGgaMsgout = false;
bool s_f9pDropOtherMsgoutAcks = false;
bool s_f9pNakHighPrecPort = false;
uint16_t s_f9pLastRateMeasMs = 0U;
unsigned s_f9pRateMeasWrites = 0U;
uint8_t s_f9pLastGgaEpochs = 0xFFU;
unsigned s_f9pGgaWrites = 0U;
uint8_t s_f9pLastGsvEpochs = 0xFFU;
unsigned s_f9pGsvWrites = 0U;
uint8_t s_f9pLastNavSatEpochs = 0xFFU;
unsigned s_f9pHighPrecNaks = 0U;

/** @brief 构造完整 UBX 帧并追加到模拟串口接收缓冲。 @param cls: 类别。 @param id: 编号。 @param payload: 载荷。 */
void pushUbxRx(uint8_t cls, uint8_t id, std::span<const uint8_t> payload)
{
    gnss::CmdBuf frame{};
    if (!gnss::ublox::encodeUbxFrame(frame, cls, id, payload)) {
        std::abort();
    }
    const auto bytes = frame.view();
    s_rx.append(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

/** @brief 生成并注入 F9P MON-VER 响应帧。 @param fw: FWVER 文本。 */
void pushF9pMonVer(std::string_view fw)
{
    std::array<uint8_t, 100U> payload{};
    std::memcpy(payload.data(), "EXT CORE 1.00", 13U);
    std::memcpy(payload.data() + 30U, "00190000", 8U);
    std::memcpy(payload.data() + 40U, "MOD=ZED-F9P", 11U);
    std::string fwExt = "FWVER=";
    fwExt += fw;
    std::memcpy(payload.data() + 70U, fwExt.data(), std::min(fwExt.size(), size_t{29U}));
    pushUbxRx(0x0AU, 0x04U, payload);
}

/** @brief 读取 VALSET 帧内指定键的小端值（1/2/4 字节）。 @param raw: 完整 UBX 帧。 @param targetKey: 目标键。 @param[out] outVal: 输出值。 @retval true 命中；false 未包含。 */
bool findValsetKeyValue(std::span<const uint8_t> raw, uint32_t targetKey, uint32_t &outVal)
{
    if (!gnss::ublox::isValsetFrame(raw)) {
        return false;
    }
    const size_t end = raw.size() - 2U;
    size_t pos = 10U;
    while (pos + 4U <= end) {
        const uint32_t key = static_cast<uint32_t>(raw[pos]) |
                             (static_cast<uint32_t>(raw[pos + 1U]) << 8U) |
                             (static_cast<uint32_t>(raw[pos + 2U]) << 16U) |
                             (static_cast<uint32_t>(raw[pos + 3U]) << 24U);
        const uint32_t sizeCode = (key >> 28U) & 0x07U;
        size_t width = 0U;
        if (sizeCode == 1U || sizeCode == 2U) {
            width = 1U;
        } else if (sizeCode == 3U) {
            width = 2U;
        } else if (sizeCode == 4U) {
            width = 4U;
        } else if (sizeCode == 5U) {
            width = 8U;
        } else {
            return false;
        }
        if (pos + 4U + width > end) {
            return false;
        }
        if (key == targetKey && width <= 4U) {
            uint32_t val = 0U;
            for (size_t i = 0U; i < width; ++i) {
                val |= static_cast<uint32_t>(raw[pos + 4U + i]) << (8U * i);
            }
            outVal = val;
            return true;
        }
        pos += 4U + width;
    }
    return false;
}

/** @brief 处理 F9P 模拟模式下的串口下行字节流（记录原始字节、响应 MON-VER/SEC-UNIQID/VALSET）。 @param bytes: 写入字节。 */
void handleF9pUartWrite(std::string_view bytes)
{
    if (s_f9pRecordTx) {
        s_f9pTxLog.append(bytes.data(), bytes.size());
    }
    const auto raw =
        std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size()};
    if ((raw.size() == 8U) && (raw[0] == 0xB5U) && (raw[1] == 0x62U)) {
        if ((raw[2] == 0x0AU) && (raw[3] == 0x04U)) {
            pushF9pMonVer(s_f9pFw);
            return;
        }
        if ((raw[2] == 0x27U) && (raw[3] == 0x03U)) {
            constexpr std::array<uint8_t, 9U> kUniq{0x01U, 0x00U, 0x00U, 0x00U, 0xA1U,
                                                    0x0BU, 0xC2U, 0x3DU, 0x4EU};
            pushUbxRx(0x27U, 0x03U, kUniq);
            return;
        }
    }
    if ((raw.size() >= 12U) && (raw[0] == 0xB5U) && (raw[1] == 0x62U) && (raw[2] == 0x06U) &&
        (raw[3] == 0x8AU)) {
        std::array<uint32_t, gnss::ublox::kMaxExtractedValsetKeys> keys{};
        const size_t keyCount = gnss::ublox::extractValsetKeys(raw, keys);
        if ((keyCount > 0U) && (keys[0] == 0x40520001U) && (raw.size() >= 20U)) {
            s_receiverBaud =
                static_cast<uint32_t>(raw[14]) | (static_cast<uint32_t>(raw[15]) << 8U) |
                (static_cast<uint32_t>(raw[16]) << 16U) | (static_cast<uint32_t>(raw[17]) << 24U);
            return;
        }
        constexpr std::array<uint8_t, 2U> kAckPayload{0x06U, 0x8AU};
        if (s_f9pNakHighPrecPort) {
            uint32_t dummy = 0U;
            if (findValsetKeyValue(raw, 0x10930006U, dummy) ||
                findValsetKeyValue(raw, 0x20930007U, dummy)) {
                ++s_f9pHighPrecNaks;
                pushUbxRx(0x05U, 0x00U, kAckPayload);
                return;
            }
        }
        if (s_f9pNakGgaMsgout && (keyCount == 1U) && (keys[0] == 0x209100BBU)) {
            pushUbxRx(0x05U, 0x00U, kAckPayload);
            return;
        }
        if (s_f9pDropOtherMsgoutAcks && keyCount == 1U && keys[0] >= 0x20910000U &&
            keys[0] < 0x20910100U && keys[0] != 0x209100BBU) {
            return;
        }
        uint32_t val = 0U;
        if (findValsetKeyValue(raw, 0x30210001U, val)) {
            s_f9pLastRateMeasMs = static_cast<uint16_t>(val);
            ++s_f9pRateMeasWrites;
        }
        if ((keyCount == 1U) && findValsetKeyValue(raw, 0x209100BBU, val)) {
            s_f9pLastGgaEpochs = static_cast<uint8_t>(val);
            ++s_f9pGgaWrites;
        }
        if ((keyCount == 1U) && findValsetKeyValue(raw, 0x209100C5U, val)) {
            s_f9pLastGsvEpochs = static_cast<uint8_t>(val);
            ++s_f9pGsvWrites;
        }
        if ((keyCount == 1U) && findValsetKeyValue(raw, 0x20910016U, val)) {
            s_f9pLastNavSatEpochs = static_cast<uint8_t>(val); // MSGOUT NAV-SAT 是 U1。
        }
        const bool isSat = (keyCount > 0U) && (keys[0] == 0x201100A4U);
        if (isSat) {
            ++s_f9pSatValsets;
            s_lastF9pSatValsetLen = std::min(raw.size(), s_lastF9pSatValset.size());
            std::memcpy(s_lastF9pSatValset.data(), raw.data(), s_lastF9pSatValsetLen);
            if (s_f9pDropSatAck) {
                return;
            }
        }
        pushUbxRx(0x05U, 0x01U, kAckPayload);
    }
}

/** @brief 生成定长 RTCM3 帧字节串（0xD3 + 10 位长度 + 载荷 + 3 字节 CRC 占位）。 @param payloadLen: 载荷字节数。 @retval 完整帧。 */
std::string makeRtcm3Frame(size_t payloadLen)
{
    std::string out(3U + payloadLen + 3U, '\x55');
    out[0] = static_cast<char>(0xD3U);
    out[1] = static_cast<char>((payloadLen >> 8U) & 0x03U);
    out[2] = static_cast<char>(payloadLen & 0xFFU);
    return out;
}

/** @brief 捕获测试期间发出的 GNSS 切速失败 trace 事件。 @param ctx: 未使用。 @param ev: 追踪事件。 @note 单线程主机测试。 */
void captureBaudTrace(void *ctx, const fw::TraceEvent &ev) noexcept
{
    static_cast<void>(ctx);
    if ((ev.cat == fw::TraceCat::kGnss) &&
        (ev.code == static_cast<uint8_t>(app::GnssSubTrace::kBaudFail))) {
        ++s_baudFailTraces;
        s_lastBaudFailTarget = ev.a;
        s_lastBaudFailResult = ev.b;
    }
}

void check(bool ok, const char *expr, int line)
{
    if (!ok) {
        std::fprintf(stderr, "GNSS line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void advance(uint32_t ms)
{
    for (uint32_t end = s_now + ms; s_now < end; s_now += 20U) {
        s_context->gnss.wait(0U);
        static_cast<void>(s_context->gnss.poll(s_now));
    }
}

/** @brief 验证模拟串口原始帧到达 App 环，latest 按查询上限存正文。 @param type: 预期类型。 @param frame: 含校验的整帧。 */
void verifyN5RawFrame(gnss::OutputMsg type, std::span<const uint8_t> frame)
{
    auto &data = s_context->data;
    std::array<uint8_t, app::kGnssAppRingBytes> ringBuf{};
    std::array<uint8_t, app::data::kGnssLatestTotalBytes> latestBuf{};
    CHECK(fw::isOk(data.initGnssBuffers(ringBuf, latestBuf)));
    uint8_t reader = 0U;
    const auto index = static_cast<uint8_t>(type);
    CHECK(fw::isOk(data.gnssAppRing.attach(1U << index, reader)));
    s_rx.append(reinterpret_cast<const char *>(frame.data()), frame.size());
    advance(200U);

    std::array<uint8_t, app::data::kGnssMaxQueryBytes> readback{};
    const auto latest = data.gnssLatest.query(index, readback);
    if (frame.size() <= readback.size()) {
        CHECK(latest.ok && latest.len == frame.size());
        CHECK(std::ranges::equal(std::span{readback}.first(latest.len), frame));
    } else {
        CHECK(!latest.ok && latest.oversize && latest.len == 0U);
        CHECK(data.gnssLatest.snapshot()[index].len == frame.size());
    }
    fw::FanoutView view{};
    CHECK(fw::isOk(data.gnssAppRing.peek(reader, view)) && view.type == index);
    CHECK(view.first.size() + view.second.size() == frame.size());
    CHECK(std::ranges::equal(view.first, frame.first(view.first.size())));
    CHECK(std::ranges::equal(view.second, frame.subspan(view.first.size())));
    CHECK(fw::isOk(data.gnssAppRing.commit(view.lease)));
    data.unbindGnssBuffers();
}

/** @brief 验证分流后的超长 NAV-SAT 只计丢弃，保留先前的缓存帧。 */
void verifyOversizeNavSat()
{
    auto &data = s_context->data;
    std::array<uint8_t, app::kGnssAppRingBytes> ringBuf{};
    std::array<uint8_t, app::data::kGnssLatestTotalBytes> latestBuf{};
    CHECK(fw::isOk(data.initGnssBuffers(ringBuf, latestBuf)));
    constexpr auto kNav = static_cast<uint8_t>(gnss::OutputMsg::kNavSat);
    uint8_t reader = 0U;
    CHECK(fw::isOk(data.gnssAppRing.attach(1U << kNav, reader)));

    constexpr std::array<uint8_t, 2U> kOldFrame{0xB5U, 0x62U};
    CHECK(data.gnssLatest.update(kNav, kOldFrame));
    std::array<uint8_t, 3073U> oversized{0xB5U, 0x62U, 0x01U, 0x35U, 0xF9U, 0x0BU};
    uint8_t ckA = 0U;
    uint8_t ckB = 0U;
    for (const uint8_t byte : std::span{oversized}.subspan(2U, oversized.size() - 4U)) {
        gnss::ublox::stepFletcher(byte, ckA, ckB);
    }
    oversized[oversized.size() - 2U] = ckA;
    oversized.back() = ckB;
    s_rx.append(reinterpret_cast<const char *>(oversized.data()), oversized.size());
    advance(200U);
    const auto stats = data.gnssLatest.snapshot()[kNav];
    CHECK(stats.oversizeDrops == 1U && stats.updates == 1U && stats.len == kOldFrame.size());
    fw::FanoutView view{};
    CHECK(data.gnssAppRing.peek(reader, view) == fw::Result::kNotFound);
    data.unbindGnssBuffers();
}

fw::CommandResult command(uint8_t verb, std::span<const uint8_t> args = {})
{
    fw::Command cmd{};
    cmd.verb = verb;
    CHECK(args.size() <= cmd.args.size());
    cmd.argLen = static_cast<uint8_t>(args.size());
    std::ranges::copy(args, cmd.args.begin());
    fw::CommandResult result{};
    s_context->gnss.onCommand(cmd, result);
    return result;
}

/** @brief 写入测试用 cfg_v1。 @param nvs: 句柄。 @param cfg: 定长记录。 */
void putUserConfig(nvs_handle_t nvs, const app::gnss_store::ConfigRecord &cfg)
{
    const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(cfg)>>(cfg);
    CHECK(nvs_set_blob(nvs, "cfg_v1", bytes.data(), bytes.size()) == ESP_OK);
}

/** @brief 读取测试用 cfg_v1。 @param nvs: 句柄。 @retval 有效记录或缺失。 */
std::optional<app::gnss_store::ConfigRecord> getUserConfig(nvs_handle_t nvs)
{
    using app::gnss_store::ConfigRecord;
    std::array<uint8_t, sizeof(ConfigRecord)> bytes{};
    size_t len = bytes.size();
    if (nvs_get_blob(nvs, "cfg_v1", bytes.data(), &len) != ESP_OK ||
        !app::gnss_store::validConfigRecord(std::span{bytes}.first(len))) {
        return {};
    }
    return std::bit_cast<ConfigRecord>(bytes);
}

/** @brief 构造测试用户记录。 @param out: 输出表。 @param rate: 定位频率。 @param gsv: GSV 开关。 @retval 完整记录。 */
app::gnss_store::ConfigRecord userConfigFixture(const app::data::GnssOutConfig &out, uint8_t rate,
                                                bool gsv = true)
{
    app::gnss_store::ConfigRecord cfg{};
    cfg.rate = rate;
    cfg.gsv = gsv ? 1U : 0U;
    cfg.ggaMinSats = gnss::GgaGateConfig::kDefaultMinSats;
    size_t len = 0U;
    CHECK(fw::isOk(out.encode(cfg.out, len)));
    cfg.outLen = static_cast<uint8_t>(len); // 输出表长度最多 106 B。
    return cfg;
}

/** @brief 更新测试用户记录的频率，保留其余字段。 @param nvs: 句柄。 @param rate: 定位频率。 */
void putUserRate(nvs_handle_t nvs, uint8_t rate)
{
    auto cfg = getUserConfig(nvs).value_or(userConfigFixture({}, rate));
    cfg.rate = rate;
    putUserConfig(nvs, cfg);
}

void startModule(nvs_handle_t handle, uint32_t preferred, bool applyBaud, bool p2 = false)
{
    s_rx.clear();
    s_readyAt = 0U;
    s_receiverBaud = 460800U;
    s_baudCommands = 0U;
    s_gpioChanges = 0U;
    s_gpioConfigs = 0U;
    s_p2 = p2;
    s_sentSatsInfo = false;
    s_bestPosCommand = {};
    s_saveCommands = 0U;
    s_applyBaud = applyBaud;
    s_expectBaudSave = false;
    s_bootBaudMode = false;
    s_verifiedAfterBaud = false;
    s_saveAfterVerify = false;
    CHECK(nvs_set_u32(handle, "baud", preferred) == ESP_OK);
    CHECK(nvs_set_u32(handle, "cache_baud", 460800U) == ESP_OK);
    CHECK(nvs_set_u8(handle, "family", static_cast<uint8_t>(gnss::Family::kUnicore)) == ESP_OK);
    CHECK(nvs_set_u8(handle, "model", static_cast<uint8_t>(gnss::Model::kUm980)) == ESP_OK);
    auto out = app::data::GnssOutConfig::defaults();
    CHECK(fw::isOk(out.set(gnss::outputMsgId(gnss::OutputMsg::kGga), 3000U)));
    putUserConfig(handle, userConfigFixture(out, p2 ? 1U : 5U, false));
    CHECK(s_context->storage.loadKeys(app::gnss_store::kUserConfigKeys).failed == 0U);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kCacheKeys).failed == 0U);
    s_context->bootConfig.gnssBaud = preferred;
    s_context->bootConfig.userNvsReady = true;
    s_context->boardProfile =
        p2 ? app::board::byId(app::board::BoardId::kP2V141) : &main_host_check::kBareBoard;
    CHECK(s_context->boardProfile != nullptr);
    CHECK(fw::isOk(s_context->gnss.init()));
    CHECK(s_hostBaud == preferred);
    CHECK(s_gpioConfigs == (p2 ? 0U : 1U));
    CHECK(s_gpioChanges == (p2 ? 0U : 1U));
    CHECK(fw::isOk(s_context->gnss.start()));
}

void checkStoredDefaults(nvs_handle_t handle)
{
    uint32_t baud = 0U;
    uint8_t value = 0U;
    CHECK(nvs_get_u32(handle, "baud", &baud) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(!getUserConfig(handle).has_value());
    CHECK(nvs_get_u8(handle, "family", &value) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(nvs_get_u8(handle, "model", &value) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(nvs_get_u32(handle, "cache_baud", &baud) == ESP_ERR_NVS_NOT_FOUND);
    size_t len = 0U;
    CHECK(nvs_get_blob(handle, "base_v1", nullptr, &len) == ESP_ERR_NVS_NOT_FOUND);
    const auto base = s_context->gnss.readBaseConfig();
    CHECK(base.mode == app::WorkModeKind::kRover && base.baseType == app::BaseType::kSurvey);
    CHECK(base.svyS == 20U && base.svyAccCm == 150U && base.svyToS == 120U && base.msm == 4U);
}

} // namespace

app::AppContext &app::appContext() noexcept
{
    return *s_context;
}
uint32_t rtos::nowMs() noexcept
{
    return s_now;
}
fw::Status rtos::fromEspErr(esp_err_t code) noexcept
{
    return code == ESP_OK ? fw::Status::kOk : fw::Status::kIoError;
}
extern "C" void vTaskDelay(TickType_t ticks)
{
    s_now += ticks;
}

/** @brief 验证无选配板的电源只驱动 GPIO25。 */
esp_err_t gpio_set_level(gpio_num_t gpio, uint32_t level)
{
    CHECK(!s_p2 && gpio == 25 && level <= 1U);
    if (s_gpioChanges == 0U) {
        CHECK(level == 0U);
    }
    ++s_gpioChanges;
    return ESP_OK;
}

/** @brief 验证无选配板 GPIO25 的输出配置。 */
esp_err_t gpio_config(const gpio_config_t *config)
{
    CHECK(!s_p2 && config->pin_bit_mask == (1ULL << 25U) && config->mode == GPIO_MODE_OUTPUT);
    ++s_gpioConfigs;
    return ESP_OK;
}

esp_err_t uart_set_baudrate(uart_port_t, uint32_t baud)
{
    s_hostBaud = baud;
    return ESP_OK;
}
esp_err_t uart_param_config(uart_port_t port, const uart_config_t *config)
{
    return uart_set_baudrate(port, static_cast<uint32_t>(config->baud_rate));
}
esp_err_t uart_flush_input(uart_port_t)
{
    s_rx.clear();
    return ESP_OK;
}

int uart_read_bytes(uart_port_t, void *out, size_t max, TickType_t)
{
    const size_t count = std::min(s_rx.size(), max);
    std::memcpy(out, s_rx.data(), count);
    s_rx.erase(0, count);
    return static_cast<int>(count);
}

int uart_write_bytes(uart_port_t, const void *raw, size_t len)
{
    const std::string_view bytes{static_cast<const char *>(raw), len};
    if (s_hostBaud != s_receiverBaud || s_now < s_readyAt) {
        return static_cast<int>(len);
    }
    if (s_f9pMode) {
        if (s_f9pFailNextWrite) {
            s_f9pFailNextWrite = false;
            return -1;
        }
        handleF9pUartWrite(bytes);
        return static_cast<int>(len);
    }
    const std::string_view baudDefault = s_p2 ? "CONFIG COM1 115200\r\n" : "CONFIG COM2 115200\r\n";
    const std::string_view baudMid = s_p2 ? "CONFIG COM1 230400\r\n" : "CONFIG COM2 230400\r\n";
    const std::string_view baudFast = s_p2 ? "CONFIG COM1 460800\r\n" : "CONFIG COM2 460800\r\n";
    if (bytes == "FRESET\r\n") {
        ++s_fresetCommands;
        s_readyAt = s_now + 3500U;
        s_receiverBaud = 115200U;
    } else if (bytes == baudDefault || bytes == baudMid || bytes == baudFast) {
        ++s_baudCommands;
        if (s_rejectBaud) {
            std::string reply{"command,"};
            reply += bytes.substr(0, bytes.size() - 2U);
            reply += ",response: ERROR";
            unsigned checksum = s_p2 ? static_cast<unsigned>('$') : 0U;
            for (char ch : reply) {
                checksum ^= static_cast<unsigned char>(ch);
            }
            std::array<char, 6> suffix{};
            (void)std::snprintf(suffix.data(), suffix.size(), "*%02X\r\n", checksum);
            s_rx += "$" + reply + suffix.data();
        } else if (s_applyBaud) {
            s_receiverBaud =
                (bytes == baudDefault) ? 115200U : ((bytes == baudMid) ? 230400U : 460800U);
            s_expectBaudSave = true;
            s_verifiedAfterBaud = false;
            s_saveAfterVerify = false;
        }
    } else if (bytes == "VERSIONA\r\n") {
        s_verifiedAfterBaud = true;
        constexpr std::string_view kUm980Version =
            "#VERSIONA,0,GPS,UNKNOWN,0,0,0,0,0,249;\"UM980\",\"R4.10Build11833\",\"HRPT00-S10C-P\","
            "\"2310415000001-MD22A2244202679\",\"ff3b7c6f3c5fd90b\",\"2023/11/24\"*3f55fb4d\r\n";
        if (s_p2) {
            s_rx += "$command,VERSIONA,response: OK*45\r\n";
            s_rx += gnss_test::kCm680VersionFrames.front();
        } else {
            s_rx += kUm980Version;
        }
    } else if (s_p2 && bytes == "UNLOG COM1\r\n") {
        s_rx += "$command,UNLOG COM1,response: ERROR*0D\r\n"
                "$command,LOG COM1,response: ERROR*16\r\n";
    } else if (bytes.ends_with("\r\n")) {
        if (bytes.starts_with("LOG COM1 BESTPOSB ONTIME ")) {
            CHECK(s_p2);
            CHECK(bytes == "LOG COM1 BESTPOSB ONTIME 1\r\n" ||
                  bytes == "LOG COM1 BESTPOSB ONTIME 0.5\r\n" ||
                  bytes == "LOG COM1 BESTPOSB ONTIME 0.2\r\n" ||
                  bytes == "LOG COM1 BESTPOSB ONTIME 0.1\r\n");
            s_bestPosCommand = bytes == "LOG COM1 BESTPOSB ONTIME 0.5\r\n" ? "2Hz" : "other";
        }
        if (bytes.starts_with("MODE BASE")) {
            ++s_modeBaseCommands;
        }
        if (bytes.starts_with("CONFIG PPP") || bytes.starts_with("CONFIG SIGNALGROUP")) {
            ++s_pppCommands;
        }
        if (bytes.starts_with("MASK ") || bytes.starts_with("UNMASK ")) {
            ++s_satMaskCommands;
        }
        const bool save = bytes == "SAVECONFIG\r\n";
        if (save) {
            ++s_saveCommands;
            s_saveAfterVerify = s_verifiedAfterBaud;
            if (s_expectBaudSave) {
                uint32_t stored = 0U;
                if (!s_bootBaudMode) {
                    CHECK(nvs_get_u32(s_nvs, "baud", &stored) == ESP_OK &&
                          stored == s_receiverBaud);
                }
                CHECK(nvs_get_u32(s_nvs, "cache_baud", &stored) == ESP_OK &&
                      stored == s_receiverBaud);
                s_expectBaudSave = false;
            }
        }
        const bool satsInfo = s_p2 && bytes.find("SATSINFOA") != std::string_view::npos;
        s_sentSatsInfo = s_sentSatsInfo || satsInfo;
        if (satsInfo && bytes.starts_with("SATSINFOA ")) {
            s_rx += "PARSING FAILD NO MATCHING FUNC SATSINFOA\r\n";
            return static_cast<int>(len);
        }
        const bool subsecondGsa = s_p2 && bytes.starts_with("GPGSA COM1 0.");
        std::string reply{"command,"};
        reply += bytes.substr(0, bytes.size() - 2U);
        const bool rejectSat = s_rejectSatMask && (bytes == "MASK GLO\r\n");
        const bool reject = satsInfo || subsecondGsa || (save && s_rejectSave) || rejectSat;
        reply += reject ? ",response: ERROR" : ",response: OK";
        unsigned checksum = s_p2 ? static_cast<unsigned>('$') : 0U;
        for (char ch : reply) {
            checksum ^= static_cast<unsigned char>(ch);
        }
        std::array<char, 6> suffix{};
        (void)std::snprintf(suffix.data(), suffix.size(), "*%02X\r\n", checksum);
        s_rx += "$" + reply + suffix.data();
    }
    return static_cast<int>(len);
}

/** @brief 验证启用 GNSS 的真实模块只尝试一次启动切速，复位写出后立即恢复 NVS。 */
void testGnssFactoryReset()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;

    startModule(nvs, 115200U, true);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    {
        const auto status = s_context->data.gnssStatus.read();
        CHECK(status.catalogPeriodMs[gnss::catalogSlot(2U)] == 3000U);
        CHECK(status.catalogPeriodMs[gnss::catalogSlot(gnss::kBaseInfoId)] == 5000U);
        constexpr std::string_view kBaseInfo =
            "#BASEINFOA,56,GPS,FINE,2190,376748000,0,0,18,153;00000000,-2160493.199,"
            "4383620.763,4084734.120,\"0000\",0*2edbd87a\r\n";
        verifyN5RawFrame(gnss::OutputMsg::kBaseInfo,
                         {reinterpret_cast<const uint8_t *>(kBaseInfo.data()), kBaseInfo.size()});
    }
    // G-baud-save：启动从 460800 切到 115200 成功后发送一次 SAVECONFIG（在切速验证之后）。
    CHECK(s_hostBaud == 115200U && s_baudCommands == 1U && s_saveCommands == 1U &&
          s_saveAfterVerify);

    const std::array<uint8_t, 1> rate{2U};
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kSetRate), rate).status));
    advance(500U);
    CHECK(getUserConfig(nvs)->rate == 2U);
    auto out = app::data::GnssOutConfig::defaults();
    CHECK(fw::isOk(out.set(gnss::outputMsgId(gnss::OutputMsg::kGga), 5000U)));
    std::array<uint8_t, decltype(out)::kBlobBytes> outBytes{};
    size_t len = 0U;
    CHECK(fw::isOk(out.encode(outBytes, len)));
    CHECK(fw::isOk(
        command(static_cast<uint8_t>(app::GnssSubVerb::kSetOut), std::span{outBytes}.first(len))
            .status));
    advance(500U);
    CHECK(s_context->data.gnssOutCfg.read() == out && s_saveCommands == 1U);

    constexpr std::array<uint8_t, 4> kBaud460800{0x00U, 0x08U, 0x07U, 0x00U};
    s_rejectSave = true;
    const auto result = command(static_cast<uint8_t>(app::GnssMaintenanceVerb::kBaud), kBaud460800);
    CHECK(fw::isOk(result.status));
    CHECK(s_context->data.gnssPendingNvs.load(std::memory_order_acquire));
    // 接收机可完成切速，但超过保存期限不得启动 NVS 提交。
    app::store::startPowerSave(s_now - app::board::kShutdownSaveTimeoutMs);
    advance(500U);
    uint32_t stored = 0U;
    CHECK(nvs_get_u32(nvs, "baud", &stored) == ESP_OK && stored == 115200U);
    CHECK(s_hostBaud == 460800U && s_saveCommands == 1U);
    CHECK(s_context->data.gnssPendingNvs.load(std::memory_order_acquire));
    app::store::resumePowerSave();
    advance(500U);
    CHECK(nvs_get_u32(nvs, "baud", &stored) == ESP_OK && stored == 460800U);
    CHECK(!s_context->data.gnssPendingNvs.load(std::memory_order_acquire));
    CHECK(s_hostBaud == 460800U && s_saveCommands == 2U);
    CHECK(s_context->data.gnssStatus.read().ctrl.maintenanceResult == gnss::MaintenanceResult::kOk);
    s_rejectSave = false;

    const auto reset = command(static_cast<uint8_t>(app::GnssMaintenanceVerb::kFactoryReset));
    CHECK(fw::isOk(reset.status));
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kProbing);
    CHECK(s_context->data.gnssStatus.read().ctrl.maintenanceResult == gnss::MaintenanceResult::kOk);
    checkStoredDefaults(nvs);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kProbing);
    advance(8000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_hostBaud == 115200U && s_saveCommands == 2U);
    checkStoredDefaults(nvs);
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssMaintenanceVerb::kSave)).status));
    advance(100U);
    CHECK(s_saveCommands == 3U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    s_context = &s_failureContext;
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    startModule(nvs, 115200U, false);
    advance(4000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_hostBaud == 460800U && s_baudCommands == 1U && s_saveCommands == 0U);
    CHECK(s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 1U);
    CHECK(nvs_get_u32(nvs, "baud", &stored) == ESP_OK && stored == 115200U);
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 460800U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    nvs_close(nvs);
}

/** @brief 用真实 kIo 模块与执行器验证 PPP/0x06 延迟结单、失败保留 NVS 与重探重放。 @note 主机单线程。 */
void testGnssPhonePpp()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    s_context = &s_pppContext;
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;
    startModule(nvs, 460800U, true);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    const auto um980Caps = s_context->data.gnssCaps.read();
    CHECK(um980Caps.valid && um980Caps.pppSupported && (um980Caps.constMask == 0x1FU));

    rtos::Executor executor{};
    app::ExecutorControlStorage<4U> control{};
    std::array<StackType_t, 256U> stack{};
    const auto execId = app::id(app::ExecKind::kIo);
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::ModuleOps ops{};
    ops.onCommand = [](void *self, const fw::Command &cmd, fw::CommandResult &out) noexcept {
        static_cast<app::GnssModule *>(self)->onCommand(cmd, out);
    };
    const std::array modules{fw::Module{
        .name = "gnss", .id = target, .executor = execId, .self = &s_context->gnss, .ops = &ops}};
    CHECK(fw::isOk(executor.init({.name = "io", .id = execId, .priority = 9U}, modules,
                                 app::viewOf(control, stack))));
    s_context->ioExecutor = &executor;
    rtos::ExecutorTestAccess::bind(executor, &control.tcb);

    auto postPhone = [&](const fw::Command &cmd) {
        rtos::Ticket ticket{};
        CHECK(fw::isOk(executor.post(cmd, rtos::Caller::kPhone, ticket)));
        return ticket;
    };

    fw::Command request{
        .target = target, .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplyPpp), .argLen = 1U};
    request.args[0] = 1U;
    const auto pppOn = postPhone(request);
    rtos::ExecutorTestAccess::drain(executor);
    fw::CommandResult pollRes{};
    advance(20U);
    CHECK(executor.poll(pppOn, pollRes) == rtos::PollState::kPending);
    advance(200U);
    CHECK(executor.poll(pppOn, pollRes) == rtos::PollState::kDone);
    CHECK(pollRes.seq == pppOn.seq && pollRes.status == fw::Result::kOk);
    CHECK(s_context->data.gnssPppEnabled.read() == true);
    uint32_t stored = 0U;
    CHECK(app::store::readValue(app::store::kPhonePppKey, stored) == ESP_OK && stored == 1U);

    s_rejectSave = true;
    request.args[0] = 0U;
    const auto pppOffFail = postPhone(request);
    rtos::ExecutorTestAccess::drain(executor);
    advance(200U);
    s_rejectSave = false;
    CHECK(executor.poll(pppOffFail, pollRes) == rtos::PollState::kDone);
    CHECK(pollRes.seq == pppOffFail.seq && pollRes.status == fw::Result::kIoError);
    CHECK(s_context->data.gnssPppEnabled.read() == true);
    CHECK(app::store::readValue(app::store::kPhonePppKey, stored) == ESP_OK && stored == 1U);

    const auto saves = s_saveCommands;
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kProbe)).status));
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_saveCommands == saves + 1U);

    // 0x06 截止角/星座：成功写入 NVS、NACK 保留旧值、重探后重放。
    const core::SatTrackConfig satOk{
        .cutoffDeg = 10U, .gps = 1U, .glo = 0U, .bds = 1U, .gal = 1U, .sbas = 0U};
    fw::Command satCmd{.target = target,
                       .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack)};
    const auto satEncoded = core::encodeSatTrackConfig(satOk);
    satCmd.argLen = static_cast<uint8_t>(satEncoded.size());
    std::copy(satEncoded.begin(), satEncoded.end(), satCmd.args.begin());
    s_satMaskCommands = 0U;
    const auto satTicket = postPhone(satCmd);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(satTicket, pollRes) == rtos::PollState::kPending);
    advance(300U);
    CHECK(executor.poll(satTicket, pollRes) == rtos::PollState::kDone);
    CHECK(pollRes.seq == satTicket.seq && pollRes.status == fw::Result::kOk);
    CHECK(s_satMaskCommands == 5U);
    CHECK(s_context->data.gnssSatTrack.read() == satOk);
    std::array<uint8_t, core::kSatConfigBlobBytes> storedSat{};
    size_t storedSatLen = 0U;
    CHECK(app::store::readBlob(app::store::kPhoneSatCfgKey, storedSat, storedSatLen) == ESP_OK);
    CHECK(storedSatLen == satEncoded.size() && storedSat == satEncoded);

    // NACK 失败时保留旧 NVS 值
    s_rejectSatMask = true;
    satCmd.args[0] = 20U;
    const auto satFailTicket = postPhone(satCmd);
    rtos::ExecutorTestAccess::drain(executor);
    advance(300U);
    s_rejectSatMask = false;
    CHECK(executor.poll(satFailTicket, pollRes) == rtos::PollState::kDone);
    CHECK(pollRes.seq == satFailTicket.seq && pollRes.status == fw::Result::kIoError);
    CHECK(s_context->data.gnssSatTrack.read() == satOk);

    // 重探后重放 0x06 配置，并验证 GGA 边界发布完整 GSV 历元。
    const unsigned satBeforeReprobe = s_satMaskCommands;
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kProbe)).status));
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_satMaskCommands == satBeforeReprobe + 5U);
    s_context->data.gnssSats.bindLock({});
    s_rx += "$GPGSV,1,1,01,01,45,120,42*4D\r\n";
    s_rx += "$GBGSV,1,1,00,B*05\r\n";
    advance(40U);
    CHECK(s_context->data.gnssSats.read().count == 0U);
    s_rx += "$GNGGA,080000.00,3112.34567,N,12123.45678,E,4,10,0.8,15.2,M,-5.0,M,1.0,0001*7F\r\n";
    advance(40U);
    const auto table = s_context->data.gnssSats.read();
    CHECK(table.count == 1U && table.updateMs != 0U);
    const auto &sat = table.sats[0];
    CHECK(sat.system == gnss::Constellation::kGps && sat.prn == 1U && sat.elevDeg == 45 &&
          sat.azimDeg == 120U && sat.snrDbhz == 42U);

    // T2：PPP 与星座序列在途时 kProbe 必须能打断序列并以 kInvalidState 结单。
    request.args[0] = 0U;
    const auto pppAbort = postPhone(request);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(pppAbort, pollRes) == rtos::PollState::kPending);
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kProbe)).status));
    CHECK(executor.poll(pppAbort, pollRes) == rtos::PollState::kDone);
    CHECK(pollRes.seq == pppAbort.seq && pollRes.status == fw::Result::kInvalidState);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);

    satCmd.args[0] = 15U;
    const auto satAbort = postPhone(satCmd);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(satAbort, pollRes) == rtos::PollState::kPending);
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kProbe)).status));
    CHECK(executor.poll(satAbort, pollRes) == rtos::PollState::kDone);
    CHECK(pollRes.seq == satAbort.seq && pollRes.status == fw::Result::kInvalidState);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);

    rtos::ExecutorTestAccess::bind(executor, nullptr);
    s_context->ioExecutor = nullptr;
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    nvs_close(nvs);
}

namespace {

/**
 * @brief 验证整条基站记录的单次提交、往返和损坏拒绝。
 * @param nvs: 已打开的测试 NVS 句柄。
 */
void testBaseRecordRoundTrip(nvs_handle_t nvs)
{
    using namespace app;
    const auto run = [](const fw::Command &cmd) {
        fw::CommandResult result{};
        s_context->gnss.onCommand(cmd, result);
        return result.status;
    };
    CHECK(fw::isOk(run(detail::packGnssBaseMode(WorkModeKind::kBase))));
    CHECK(fw::isOk(run(detail::packGnssBaseSurvey(123U, 450U, 600U))));
    auto rates = GnssBaseConfig::defaultRtcmOut(GnssBaseConfig::kMsm7);
    rates[0U] = -2;
    CHECK(fw::isOk(run(detail::packGnssBaseRtcm(GnssBaseConfig::kMsm7, rates))));
    const auto fixed = detail::packGnssBaseFixed(-31234567890LL, 121473701000LL, -54321);
    const auto writes = nvs_shim_blob_writes();
    CHECK(fw::isOk(run(fixed)) && nvs_shim_blob_writes() == writes + 1U);

    std::array<uint8_t, sizeof(gnss_store::BaseRecord)> saved{};
    size_t len = saved.size();
    CHECK(nvs_get_blob(nvs, "base_v1", saved.data(), &len) == ESP_OK && len == saved.size());
    const auto defaults = GnssBaseConfig::defaults();
    s_context->gnss.writeBaseConfig(defaults, false);
    CHECK(s_context->storage.loadKeys({&gnss_store::kBaseRecordKey, 1U}).saved == 1U);
    const auto got = s_context->gnss.readBaseConfig();
    CHECK(got.mode == WorkModeKind::kBase && got.baseType == BaseType::kFixed);
    CHECK(got.svyS == 123U && got.svyAccCm == 450U && got.svyToS == 600U);
    CHECK(got.fixLatE9 == -31234567890LL && got.fixLonE9 == 121473701000LL &&
          got.fixHeightMm == -54321);
    CHECK(got.msm == GnssBaseConfig::kMsm7 && got.rtcmOut == rates);

    nvs_shim_add_key_fail("base_v1", ESP_FAIL, 0U);
    CHECK(run(detail::packGnssBaseSurvey(40U, 200U, 60U)) == fw::Result::kIoError);
    nvs_shim_clear_key_fail();
    CHECK(s_context->gnss.readBaseConfig().baseType == BaseType::kFixed);
    decltype(saved) after{};
    CHECK(nvs_get_blob(nvs, "base_v1", after.data(), &len) == ESP_OK && after == saved);

    s_context->gnss.writeBaseConfig(defaults, false);
    for (const auto size : {saved.size() - 1U, saved.size()}) {
        auto bad = saved;
        if (size == saved.size()) {
            bad[offsetof(gnss_store::BaseRecord, msm)] = 5U;
        }
        CHECK(nvs_set_blob(nvs, "base_v1", bad.data(), size) == ESP_OK);
        CHECK(s_context->storage.loadKeys({&gnss_store::kBaseRecordKey, 1U}).failed == 1U);
        CHECK(s_context->gnss.readBaseConfig().mode == defaults.mode);
        CHECK(s_context->gnss.readBaseConfig().svyS == defaults.svyS);
    }
    CHECK(nvs_erase_key(nvs, "base_v1") == ESP_OK);
    CHECK(nvs_set_u8(nvs, "mode", static_cast<uint8_t>(WorkModeKind::kBase)) == ESP_OK);
    CHECK(s_context->storage.loadKeys({&gnss_store::kBaseRecordKey, 1U}).defaults == 1U);
    CHECK(s_context->gnss.readBaseConfig().mode == defaults.mode);

    // 验证 StoreGroupReader 对 gnss.base 的默认值、已保存记录（含枚举显示名）和损坏记录格式。
    const auto baseValueName = +[](std::string_view key, uint32_t val) noexcept -> const char * {
        if (key == "mode") {
            return val == 0U ? "rover" : (val == 1U ? "base" : (val == 2U ? "smartbase" : nullptr));
        }
        if (key == "base_type") {
            return val == 0U ? "survey" : (val == 1U ? "fixed" : nullptr);
        }
        return nullptr;
    };
    const StoreGroup baseGroup{"gnss.base",
                               "GNSS work mode & base settings",
                               gnss_store::kBaseKeys,
                               baseValueName,
                               &gnss_store::kBaseRecordKey,
                               &gnss_store::validBaseRecord,
                               gnss_store::kBaseKeys.size()};
    const auto lineOf = [&](const store::StoreGroupReader &reader, size_t idx) {
        std::array<char, store::kKeyLineBytes> buf{};
        reader.format(buf, idx);
        return std::string{buf.data()};
    };
    const store::StoreGroupReader defReader(baseGroup);
    CHECK(lineOf(defReader, gnss_store::kBaseModeKeyIdx) ==
          "  mode           = default       GNSS work mode (0=rover, 1=base, 2=smartbase)");
    CHECK(nvs_set_blob(nvs, "base_v1", saved.data(), saved.size()) == ESP_OK);
    const store::StoreGroupReader savedReader(baseGroup);
    CHECK(lineOf(savedReader, gnss_store::kBaseModeKeyIdx) ==
          "  mode           = 1 (base)      GNSS work mode (0=rover, 1=base, 2=smartbase)");
    CHECK(lineOf(savedReader, gnss_store::kBaseTypeKeyIdx) ==
          "  base_type      = 1 (fixed)     Base position source (0=survey, 1=fixed)");
    CHECK(lineOf(savedReader, gnss_store::kBaseSvySKeyIdx) ==
          "  svy_s          = 123           Survey-in minimum duration (s)");
    CHECK(lineOf(savedReader, gnss_store::kBaseFixLatKeyIdx) ==
          "  fix_lat        = blob(8B)      Fixed base latitude (int64 LE 1e-9 deg)");
    CHECK(lineOf(savedReader, gnss_store::kBaseRtcmOutKeyIdx) ==
          "  rtcm_out       = blob(14B)     Base RTCM3 output rates (14B blob v1)");
    CHECK(lineOf(savedReader, gnss_store::kBaseMsmKeyIdx) ==
          "  msm            = 7             Base MSM version (4 or 7)");
    auto badBase = saved;
    badBase[offsetof(gnss_store::BaseRecord, msm)] = 5U;
    CHECK(nvs_set_blob(nvs, "base_v1", badBase.data(), badBase.size()) == ESP_OK);
    const store::StoreGroupReader badReader(baseGroup);
    CHECK(lineOf(badReader, gnss_store::kBaseModeKeyIdx) ==
          "  mode           = error         GNSS work mode (0=rover, 1=base, 2=smartbase)");
    CHECK(nvs_set_blob(nvs, "base_v1", saved.data(), saved.size() - 1U) == ESP_OK);
    const store::StoreGroupReader shortReader(baseGroup);
    CHECK(lineOf(shortReader, gnss_store::kBaseModeKeyIdx) ==
          "  mode           = error         GNSS work mode (0=rover, 1=base, 2=smartbase)");
    CHECK(nvs_erase_key(nvs, "base_v1") == ESP_OK);
    CHECK(nvs_erase_key(nvs, "mode") == ESP_OK);
}

/**
 * @brief 验证控制台打包函数产生的命令经 GnssModule::onCommand 正确落到各处理分支。
 * @param nvs: 已打开的测试 NVS 句柄。
 */
void testConsoleCommandDispatch(nvs_handle_t nvs)
{
    const auto runPack = [](const fw::Command &cmd) noexcept {
        fw::CommandResult res{};
        s_context->gnss.onCommand(cmd, res);
        return res;
    };

    // 1. kSetBase（4 种分包子包）：各自校验并原子落盘，非法子包拒绝。
    CHECK(fw::isOk(runPack(app::detail::packGnssBaseSurvey(45U, 200U, 300U)).status));
    CHECK(runPack(app::detail::packGnssBaseSurvey(1U, 200U, 300U)).status ==
          fw::Result::kInvalidArg);
    CHECK(s_context->gnss.readBaseConfig().svyS == 45U);
    CHECK(fw::isOk(
        runPack(app::detail::packGnssBaseFixed(31234567890LL, -121473701000LL, 12345)).status));
    auto rtcm = app::GnssBaseConfig::defaultRtcmOut(app::GnssBaseConfig::kMsm7);
    rtcm[0U] = -2;
    CHECK(
        fw::isOk(runPack(app::detail::packGnssBaseRtcm(app::GnssBaseConfig::kMsm7, rtcm)).status));
    CHECK(fw::isOk(runPack(app::detail::packGnssBaseMode(app::WorkModeKind::kBase)).status));
    const auto cfg = s_context->gnss.readBaseConfig();
    CHECK((cfg.mode == app::WorkModeKind::kBase) && (cfg.baseType == app::BaseType::kFixed) &&
          (cfg.msm == app::GnssBaseConfig::kMsm7) && (cfg.rtcmOut[0U] == -2));

    // 2. gnss mode base / gnss out / gnss config / gnss baud / gnss save / gnss freset。
    s_modeBaseCommands = 0U;
    CHECK(fw::isOk(runPack(app::detail::packGnssMode(app::WorkModeKind::kBase, true)).status));
    advance(500U);
    CHECK(s_modeBaseCommands >= 1U);

    auto outCfg = app::data::GnssOutConfig::defaults();
    CHECK(fw::isOk(outCfg.set(gnss::outputMsgId(gnss::OutputMsg::kGga), 5000U)));
    bool packed = false;
    CHECK(fw::isOk(runPack(app::detail::packGnssOut(outCfg, packed)).status) && packed);
    advance(500U);
    CHECK(s_context->data.gnssOutCfg.read() == outCfg);

    const uint32_t rbBefore = s_context->data.gnssReadback.read().seq;
    CHECK(fw::isOk(runPack(app::detail::packGnssReadback()).status));
    advance(2500U);
    CHECK(s_context->data.gnssReadback.read().seq != rbBefore);

    CHECK(
        fw::isOk(runPack(app::detail::packGnssMaintenance(app::GnssMaintenanceVerb::kBaud, 460800U))
                     .status));
    advance(500U);
    CHECK(s_hostBaud == 460800U);

    const unsigned savesBefore = s_saveCommands;
    CHECK(fw::isOk(
        runPack(app::detail::packGnssMaintenance(app::GnssMaintenanceVerb::kSave)).status));
    advance(100U);
    CHECK(s_saveCommands == savesBefore + 1U);

    const unsigned fresetsBefore = s_fresetCommands;
    CHECK(fw::isOk(
        runPack(app::detail::packGnssMaintenance(app::GnssMaintenanceVerb::kFactoryReset)).status));
    CHECK(s_fresetCommands == fresetsBefore + 1U);
    checkStoredDefaults(nvs);
}

/**
 * @brief 用会拒绝亚秒 GSA 的 CM680 替身验证 rate 10 完成配置和持久化。
 * @param nvs: 已打开的 GNSS NVS 替身句柄。
 * @note 单线程主机测试。
 */
void testCm680Rate10(nvs_handle_t nvs)
{
    CHECK(s_bestPosCommand == "2Hz");
    constexpr size_t kGsaIndex = static_cast<size_t>(gnss::OutputMsg::kGsa);
    const uint32_t before = s_context->data.gnssStatus.read().applySeq;
    fw::Command cmd{};
    cmd.target = app::id(app::ModuleKind::kGnss);
    cmd.verb = static_cast<uint8_t>(app::GnssVerb::kSetRate);
    cmd.argLen = 1U;
    cmd.args[0] = 10U;
    fw::CommandResult result{};
    s_context->gnss.onCommand(cmd, result);
    CHECK(fw::isOk(result.status));
    advance(500U);
    const auto status = s_context->data.gnssStatus.read();
    CHECK(status.applySeq != before && status.lastApply == app::GnssApply::kOk);
    CHECK(status.state == gnss::State::kRunning && status.failedMask == 0U);
    CHECK(status.rxPeriodMs[kGsaIndex] == 1000U);
    CHECK(s_bestPosCommand == "2Hz");
    CHECK((status.appliedMask & gnss::bestpos::kOutputBit) != 0U);
    CHECK(getUserConfig(nvs)->rate == 10U);
}

} // namespace

/**
 * @brief 执行 gnss.base 表驱动往返及 console->onCommand 分流集成验证。
 */
void testBaseKeysAndCommandDispatch()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    s_context = &s_dispatchContext;
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));

    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;
    startModule(nvs, 115200U, true);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);

    testBaseRecordRoundTrip(nvs);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 使用全新 AppContext 并恢复默认 gnss.base 键后测试命令打包 -> onCommand 分流。
    s_context = &s_dispatchCmdContext;
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    s_context->gnss.writeBaseConfig(app::GnssBaseConfig::defaults(), false);
    CHECK(nvs_erase_all(nvs) == ESP_OK && nvs_commit(nvs) == ESP_OK);
    startModule(nvs, 115200U, true, true);
    advance(3000U);
    const auto status = s_context->data.gnssStatus.read();
    CHECK(status.state == gnss::State::kRunning && status.family == gnss::Family::kOptisens &&
          status.model == gnss::Model::kCm680);
    uint8_t cachedFamily = 0U;
    uint8_t cachedModel = 0U;
    CHECK(nvs_get_u8(nvs, "family", &cachedFamily) == ESP_OK && cachedFamily == 4U);
    CHECK(nvs_get_u8(nvs, "model", &cachedModel) == ESP_OK && cachedModel == 6U);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kCacheKeys).failed == 0U);
    testCm680Rate10(nvs);
    s_context->data.gnssFix.bindLock({});
    s_rx += gnss_test::kValidGga;
    s_rx += gnss_test::kRawGst;
    advance(20U);
    CHECK(s_context->data.gnssFix.read().fix.valid &&
          s_context->data.gnssFix.read().hAccMm == 1500U);
    const auto &best = gnss_test::kBestPos;
    s_rx.append(reinterpret_cast<const char *>(best.data()), best.size());
    advance(20U);
    CHECK(s_context->data.gnssFix.read().hAccMm == 5U);
    CHECK((s_context->data.gnssAccuracy.read().source == app::data::GnssAccuracySource::kBestPos));
    s_rx += gnss_test::kRawGst;
    advance(1500U);
    CHECK(s_context->data.gnssFix.read().hAccMm == 5U);
    advance(20U);
    CHECK(s_context->data.gnssFix.read().hAccMm == 1500U);
    CHECK(s_context->data.gnssAccuracy.read().source == app::data::GnssAccuracySource::kGst);
    // CM680 不支持 PPP 但支持 MASK/UNMASK（含 SBAS）：gnssCaps 与命令结果一致且不下发 CONFIG PPP。
    const auto cm680Caps = s_context->data.gnssCaps.read();
    CHECK(cm680Caps.valid && !cm680Caps.pppSupported && (cm680Caps.constMask == 0x1FU));
    s_pppCommands = 0U;
    fw::Command cm680Ppp{};
    cm680Ppp.verb = static_cast<uint8_t>(app::GnssSubVerb::kApplyPpp);
    cm680Ppp.seq = 1U;
    cm680Ppp.argLen = 1U;
    cm680Ppp.args[0] = 1U;
    fw::CommandResult cm680PppRes{};
    s_context->gnss.onCommand(cm680Ppp, cm680PppRes);
    CHECK(cm680PppRes.status == fw::Result::kNotSupported);
    CHECK(s_pppCommands == 0U);
    testConsoleCommandDispatch(nvs);
    CHECK(!s_sentSatsInfo);
    CHECK(s_gpioConfigs == 0U && s_gpioChanges == 0U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    nvs_close(nvs);
}

namespace {

/**
 * @brief 擦除 GNSS 命名空间下的探测缓存与用户波特率覆盖键。
 * @param nvs: 已打开的 NVS 句柄。
 * @note 仅单线程主机测试调用。
 */
void eraseGnssBaudAndCache(nvs_handle_t nvs)
{
    for (const char *key : {"baud", "family", "model", "cache_baud"}) {
        const esp_err_t err = nvs_erase_key(nvs, key);
        CHECK((err == ESP_OK) || (err == ESP_ERR_NVS_NOT_FOUND));
    }
    CHECK(nvs_commit(nvs) == ESP_OK);
}

/**
 * @brief 在独立 AppContext 上以给定接收机速率与 NVS 覆盖启动 P2(CM680) GNSS 模块。
 * @param slot: s_targetBaudContexts 数组下标。
 * @param nvs: 已打开的 NVS 句柄。
 * @param demux: 外供分流区。
 * @param pipe: 外供 RTCM 管道区。
 * @param receiverBaud: 模拟接收机当前串口波特率。
 * @param userBaud: 用户 NVS gnss/baud 值（0 表示不设置）。
 * @param applyBaud: 接收机是否响应改速命令。
 * @param rejectBaud: 接收机是否对改速命令返回 ERROR。
 * @note 仅单线程主机测试调用。
 */
void bootP2TargetCase(size_t slot, nvs_handle_t nvs, std::span<uint8_t> demux,
                      std::span<uint8_t> pipe, uint32_t receiverBaud, uint32_t userBaud,
                      bool applyBaud, bool rejectBaud)
{
    s_context = &s_targetBaudContexts[slot];
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    s_rx.clear();
    s_readyAt = 0U;
    s_receiverBaud = receiverBaud;
    s_baudCommands = 0U;
    s_saveCommands = 0U;
    s_gpioChanges = 0U;
    s_gpioConfigs = 0U;
    s_p2 = true;
    s_sentSatsInfo = false;
    s_applyBaud = applyBaud;
    s_rejectBaud = rejectBaud;
    s_expectBaudSave = false;
    s_bootBaudMode = true;
    s_verifiedAfterBaud = false;
    s_saveAfterVerify = false;
    if (userBaud != 0U) {
        CHECK(nvs_set_u32(nvs, "baud", userBaud) == ESP_OK);
    } else {
        const esp_err_t err = nvs_erase_key(nvs, "baud");
        CHECK((err == ESP_OK) || (err == ESP_ERR_NVS_NOT_FOUND));
    }
    CHECK(nvs_commit(nvs) == ESP_OK);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kUserConfigKeys).failed == 0U);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kCacheKeys).failed == 0U);
    s_context->bootConfig.gnssBaud = userBaud;
    s_context->bootConfig.userNvsReady = true;
    s_context->boardProfile = app::board::byId(app::board::BoardId::kP2V141);
    CHECK(s_context->boardProfile != nullptr);
    CHECK(fw::isOk(s_context->gnss.init()));
    CHECK(fw::isOk(s_context->gnss.start()));
}

} // namespace

/**
 * @brief 验证 G-baud460k 启动运行切速策略：默认 460800 不写 SAVECONFIG、同速不切、NVS 覆盖、冷热重探与失败单次回退。
 * @note 单线程主机测试。
 */
void testGnssTargetBaudPolicy()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;
    const fw::Result installed = fw::traceInstall(&captureBaudTrace, nullptr, &rtos::nowMs);
    CHECK(fw::isOk(installed) || (installed == fw::Result::kInvalidState));
    fw::traceSetMask(fw::traceBit(fw::TraceCat::kGnss));

    // 1. 首次冷启动（无 NVS gnss/baud 与缓存，CM680 出厂 115200）→ 自动切 460800、验证后发 1 次 SAVECONFIG、不写 gnss/baud、hint 记 460800 与 family=4。
    eraseGnssBaudAndCache(nvs);
    bootP2TargetCase(0U, nvs, demux, pipe, 115200U, 0U, true, false);
    advance(3000U);
    auto st = s_context->data.gnssStatus.read();
    uint32_t stored = 0U;
    uint8_t storedFamily = 0U;
    CHECK(st.state == gnss::State::kRunning && st.family == gnss::Family::kOptisens &&
          st.model == gnss::Model::kCm680);
    CHECK(st.hostBaud == 460800U && s_hostBaud == 460800U && s_receiverBaud == 460800U);
    CHECK(s_baudCommands == 1U && s_saveCommands == 1U && s_saveAfterVerify);
    CHECK(s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 0U);
    CHECK(nvs_get_u32(nvs, "baud", &stored) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 460800U);
    CHECK(nvs_get_u8(nvs, "family", &storedFamily) == ESP_OK && storedFamily == 4U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 2. ESP32 单独复位（新缓存 family=4 model=6 cache_baud=460800，模块仍在 460800）→ 第一候选即命中，目标等于当前不切换、不发 SAVECONFIG。
    bootP2TargetCase(1U, nvs, demux, pipe, 460800U, 0U, true, false);
    advance(2500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.family == gnss::Family::kOptisens &&
          st.model == gnss::Model::kCm680 && st.hostBaud == 460800U);
    CHECK(st.ctrl.probesSent == 1U && s_baudCommands == 0U && s_saveCommands == 0U);
    CHECK(s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 0U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 3. 模块掉电冷启动（cache_baud 仍为 460800，模块回出厂 115200）→ 候选表 115200 命中后切回 460800，验证后发 1 次 SAVECONFIG。
    bootP2TargetCase(2U, nvs, demux, pipe, 115200U, 0U, true, false);
    advance(3000U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.hostBaud == 460800U && s_receiverBaud == 460800U);
    CHECK(st.ctrl.probesSent == 3U && s_baudCommands == 1U && s_saveCommands == 1U &&
          s_saveAfterVerify);
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 460800U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 4a. 用户 NVS gnss/baud=115200 覆盖 Kconfig（目标 115200 == 当前 115200）→ 不切换、不发 SAVECONFIG。
    eraseGnssBaudAndCache(nvs);
    bootP2TargetCase(3U, nvs, demux, pipe, 115200U, 115200U, true, false);
    advance(2500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.hostBaud == 115200U);
    CHECK(s_baudCommands == 0U && s_saveCommands == 0U);
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 115200U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 4b. 用户 NVS gnss/baud=230400 覆盖 Kconfig（模块在 115200）→ 切 230400，验证后发 1 次 SAVECONFIG，hint 记 230400。
    eraseGnssBaudAndCache(nvs);
    bootP2TargetCase(4U, nvs, demux, pipe, 115200U, 230400U, true, false);
    advance(3000U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.hostBaud == 230400U && s_receiverBaud == 230400U);
    CHECK(s_baudCommands == 1U && s_saveCommands == 1U && s_saveAfterVerify);
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 230400U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 5. 切速后探测超时：回退 115200 重探一次，记 trace 与 baud_fail=1，不重复尝试，hint 记实际 115200。
    eraseGnssBaudAndCache(nvs);
    s_baudFailTraces = 0U;
    s_lastBaudFailTarget = 0U;
    s_lastBaudFailResult = 0U;
    bootP2TargetCase(5U, nvs, demux, pipe, 115200U, 0U, false, false);
    advance(4500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.hostBaud == 115200U);
    CHECK(s_baudCommands == 1U && s_saveCommands == 0U);
    CHECK(s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 1U);
    CHECK(s_baudFailTraces == 1U && s_lastBaudFailTarget == 460800U &&
          s_lastBaudFailResult == static_cast<uint32_t>(gnss::MaintenanceResult::kTimeout));
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 115200U);
    advance(3000U);
    CHECK(s_baudCommands == 1U &&
          s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 1U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 6. 接收机显式拒绝（NACK）：保持 115200 不卡死，记 trace 与 baud_fail=1，hint 记 115200。
    eraseGnssBaudAndCache(nvs);
    s_baudFailTraces = 0U;
    s_lastBaudFailTarget = 0U;
    s_lastBaudFailResult = 0U;
    bootP2TargetCase(6U, nvs, demux, pipe, 115200U, 0U, false, true);
    advance(3500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.hostBaud == 115200U);
    CHECK(s_baudCommands == 1U && s_saveCommands == 0U);
    CHECK(s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 1U);
    CHECK(s_baudFailTraces == 1U && s_lastBaudFailTarget == 460800U &&
          s_lastBaudFailResult == static_cast<uint32_t>(gnss::MaintenanceResult::kNack));
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 115200U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 7. 旧缓存迁移（现网已存 family=1 model=6 cache_baud=460800）：正确识别为 CM680/optisens，并把 NVS 缓存更新为 family=4。
    eraseGnssBaudAndCache(nvs);
    CHECK(nvs_set_u8(nvs, "family", static_cast<uint8_t>(gnss::Family::kUnicore)) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "model", static_cast<uint8_t>(gnss::Model::kCm680)) == ESP_OK);
    CHECK(nvs_set_u32(nvs, "cache_baud", 460800U) == ESP_OK);
    CHECK(nvs_commit(nvs) == ESP_OK);
    bootP2TargetCase(7U, nvs, demux, pipe, 460800U, 0U, true, false);
    advance(2500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.family == gnss::Family::kOptisens &&
          st.model == gnss::Model::kCm680 && st.hostBaud == 460800U);
    CHECK(nvs_get_u8(nvs, "family", &storedFamily) == ESP_OK && storedFamily == 4U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 8. 新缓存（family=4 model=6 cache_baud=460800）重启首候选即命中，0 次 SAVECONFIG。
    bootP2TargetCase(8U, nvs, demux, pipe, 460800U, 0U, true, false);
    advance(2500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.family == gnss::Family::kOptisens &&
          st.model == gnss::Model::kCm680 && st.ctrl.probesSent == 1U && s_saveCommands == 0U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 9. G-baud-save：冷启动 115200 切 460800 成功但 SAVECONFIG 返回 NACK → baud_fail 不变、保持 460800、状态 running、不写 gnss/baud。
    eraseGnssBaudAndCache(nvs);
    s_rejectSave = true;
    bootP2TargetCase(11U, nvs, demux, pipe, 115200U, 0U, true, false);
    advance(3500U);
    st = s_context->data.gnssStatus.read();
    CHECK(st.state == gnss::State::kRunning && st.hostBaud == 460800U && s_receiverBaud == 460800U);
    CHECK(s_baudCommands == 1U && s_saveCommands == 1U && s_saveAfterVerify);
    CHECK(s_context->data.gnssBaudFailCount.load(std::memory_order_relaxed) == 0U);
    CHECK(nvs_get_u32(nvs, "baud", &stored) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(nvs_get_u32(nvs, "cache_baud", &stored) == ESP_OK && stored == 460800U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    s_rejectSave = false;

    s_rejectBaud = false;
    s_bootBaudMode = false;
    fw::traceSetMask(0U);
    nvs_close(nvs);
}

/**
 * @brief 验证 Q1 GGA 质量门控的模块级联动：立即生效、去抖落盘、阻断丢弃/RMC 放行、3 连续达标恢复与 NVS 重启回读。
 * @note 单线程主机测试。
 */
void testGgaGateNvsAndModuleFlow()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    std::array<uint8_t, app::data::kGnssLatestTotalBytes> latestBuf{};
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;

    eraseGnssBaudAndCache(nvs);
    for (const char *key : {"cfg_v1", "base_v1"}) {
        const esp_err_t err = nvs_erase_key(nvs, key);
        CHECK((err == ESP_OK) || (err == ESP_ERR_NVS_NOT_FOUND));
    }
    CHECK(nvs_commit(nvs) == ESP_OK);

    // 1. 冷启动默认关闭、min_sats=8。
    bootP2TargetCase(9U, nvs, demux, pipe, 115200U, 0U, true, false);
    s_context->data.gnssLatest.bindLock({});
    CHECK(fw::isOk(s_context->data.gnssLatest.init(latestBuf)));
    advance(3000U);
    auto gateSt = s_context->data.ggaGateStatus.read();
    CHECK(!gateSt.enabled && !gateSt.blocked && (gateSt.minSats == 8U));
    CHECK(s_context->gnss.ggaAllowed());

    {
        auto &data = s_context->data;
        std::array<uint8_t, 128> tx{};
        constexpr auto kId = static_cast<uint8_t>(gnss::OutputMsg::kGga);
        const auto cache = [&](std::string_view frame) {
            CHECK(data.gnssLatest.update(
                kId, {std::bit_cast<const uint8_t *>(frame.data()), frame.size()}));
        };
        cache("$GNGGA,1,2,N,3,E,4,12");
        data.gnssFix.write({});
        CHECK(app::ntripGga(data, tx, 100U).empty());
        auto pos = data.gnssFix.read();
        pos.fix = {.valid = true, .quality = gnss::FixQuality::kRtkFixed, .updateMs = 100U};
        data.gnssFix.write(pos);
        CHECK(!app::ntripGga(data, tx, 95U).empty());
        CHECK(!app::ntripGga(data, tx, 5100U).empty());
        CHECK(app::ntripGga(data, tx, 5101U).empty());
        cache("$GNGGA,1,2,N,3,E,0,00");
        CHECK(app::ntripGga(data, tx, 101U).empty());
        cache("$GNGGA,1,2,N,3,E,4,12");
        data.gnssFix.write({});
        CHECK(app::ntripGga(data, tx, 102U).empty());
        CHECK(fw::isOk(data.gnssLatest.init(latestBuf)));
    }

    // 2. 下发 kSetGgaGate(on, min_sats=12)：一次提交，成功后生效。
    const fw::Command gateCmd = app::detail::packGnssGate(true, true, true, 12U);
    fw::CommandResult gateRes{};
    const auto writes = nvs_shim_blob_writes();
    s_context->gnss.onCommand(gateCmd, gateRes);
    CHECK(fw::isOk(gateRes.status) && nvs_shim_blob_writes() == writes + 1U);
    gateSt = s_context->data.ggaGateStatus.read();
    CHECK(gateSt.enabled && !gateSt.blocked && (gateSt.minSats == 12U));
    CHECK(getUserConfig(nvs)->ggaGate == 1U && getUserConfig(nvs)->ggaMinSats == 12U);

    // 3. 喂入低卫星 GGA（10 < 12）与有效 RMC：GGA 被阻断且不写入最新缓存，RMC 照常写入。
    constexpr std::string_view kBadGga =
        "$GNGGA,080000.00,3112.34567,N,12123.45678,E,4,10,0.8,15.2,M,-5.0,M,1.0,0001*7F\r\n";
    constexpr std::string_view kGoodGga =
        "$GNGGA,080001.00,3112.34567,N,12123.45678,E,4,12,0.8,15.2,M,-5.0,M,1.0,0001*7C\r\n";
    constexpr std::string_view kRmc =
        "$GNRMC,080000.00,A,3112.34567,N,12123.45678,E,0.0,0.0,191126,,,A*4D\r\n";
    s_rx += kBadGga;
    s_rx += kRmc;
    advance(60U);
    gateSt = s_context->data.ggaGateStatus.read();
    CHECK(gateSt.blocked && !s_context->gnss.ggaAllowed());
    CHECK((gateSt.ggaBlocked == 1U) && (gateSt.gateTrans == 1U));
    std::array<uint8_t, proto::kMaxPayload> qbuf{};
    const auto ggaQ1 =
        s_context->data.gnssLatest.query(static_cast<uint8_t>(gnss::OutputMsg::kGga), qbuf);
    CHECK(!ggaQ1.ok);
    const auto rmcQ =
        s_context->data.gnssLatest.query(static_cast<uint8_t>(gnss::OutputMsg::kRmc), qbuf);
    CHECK(rmcQ.ok && (rmcQ.len == kRmc.size()));

    // 4. 喂入连续 3 条达标 GGA：前 2 条仍阻断，第 3 条放行并更新最新缓存。
    s_rx += kGoodGga;
    s_rx += kGoodGga;
    advance(60U);
    gateSt = s_context->data.ggaGateStatus.read();
    CHECK(gateSt.blocked && (gateSt.ggaBlocked == 3U) && (gateSt.gateTrans == 1U));
    s_rx += kGoodGga;
    advance(60U);
    gateSt = s_context->data.ggaGateStatus.read();
    CHECK(!gateSt.blocked && s_context->gnss.ggaAllowed());
    CHECK((gateSt.ggaBlocked == 3U) && (gateSt.gateTrans == 2U));
    const auto ggaQ2 =
        s_context->data.gnssLatest.query(static_cast<uint8_t>(gnss::OutputMsg::kGga), qbuf);
    CHECK(ggaQ2.ok && (ggaQ2.len == kGoodGga.size()));
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 5. 重启新模块实例：从 NVS 回读 gga_gate=1, gga_min_sats=12 并自动生效。
    bootP2TargetCase(10U, nvs, demux, pipe, 460800U, 0U, true, false);
    gateSt = s_context->data.ggaGateStatus.read();
    CHECK(gateSt.enabled && !gateSt.blocked && (gateSt.minSats == 12U));
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    nvs_close(nvs);
}

/**
 * @brief 验证 GNSS 关键设置的异步结单、整组落盘和失败回滚。
 * @note 单线程主机测试，覆盖交叉评审 P1 #3、P1 #4、P2 #6。
 */
void testGnssSettingsBusAndGgaPersist()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;

    eraseGnssBaudAndCache(nvs);
    for (const char *key : {"cfg_v1", "base_v1"}) {
        const esp_err_t err = nvs_erase_key(nvs, key);
        CHECK((err == ESP_OK) || (err == ESP_ERR_NVS_NOT_FOUND));
    }
    CHECK(nvs_commit(nvs) == ESP_OK);

    bootP2TargetCase(12U, nvs, demux, pipe, 115200U, 0U, true, false);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);

    rtos::Executor executor{};
    app::ExecutorControlStorage<4U> control{};
    std::array<StackType_t, 256U> stack{};
    const auto execId = app::id(app::ExecKind::kIo);
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::ModuleOps ops{};
    ops.onCommand = [](void *self, const fw::Command &cmd, fw::CommandResult &out) noexcept {
        static_cast<app::GnssModule *>(self)->onCommand(cmd, out);
    };
    const std::array modules{fw::Module{
        .name = "gnss", .id = target, .executor = execId, .self = &s_context->gnss, .ops = &ops}};
    CHECK(fw::isOk(executor.init({.name = "io", .id = execId, .priority = 9U}, modules,
                                 app::viewOf(control, stack))));
    s_context->ioExecutor = &executor;
    rtos::ExecutorTestAccess::bind(executor, &control.tcb);

    auto makeRateCmd = [target](app::GnssSubVerb verb, uint8_t hz) {
        fw::Command cmd{.target = target, .verb = static_cast<uint8_t>(verb), .argLen = 1U};
        cmd.args[0] = hz;
        return cmd;
    };
    auto post = [&](const fw::Command &cmd) {
        rtos::Ticket ticket{};
        CHECK(fw::isOk(executor.post(cmd, rtos::Caller::kWeb, ticket)));
        return ticket;
    };
    fw::CommandResult result{};
    auto expectDone = [&](const rtos::Ticket &ticket, fw::Result status) {
        CHECK(executor.poll(ticket, result) == rtos::PollState::kDone);
        CHECK(result.seq == ticket.seq && result.status == status);
    };

    // 控制台的在途变更不能被另一个凭据误认成自己的结果。
    auto console = makeRateCmd(app::GnssSubVerb::kApplyRate, 5U);
    console.verb = static_cast<uint8_t>(app::GnssVerb::kSetRate);
    s_context->gnss.onCommand(console, result);
    CHECK(fw::isOk(result.status));
    const auto busy = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 10U));
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(busy, fw::Result::kBusy);
    advance(500U);

    // 网页等候实际写入 NVS，并在完成后看到更新过的能力。
    const auto cfgBefore = s_context->storage.cfgRev();
    const auto rate = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 10U));
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(rate, result) == rtos::PollState::kPending);
    CHECK(s_context->storage.cfgRev() == cfgBefore);
    advance(500U);
    expectDone(rate, fw::Result::kOk);
    CHECK(s_context->storage.cfgRev() == cfgBefore + 1U);
    CHECK(s_context->data.gnssCaps.read().navRateHz == 10U);
    CHECK(getUserConfig(nvs)->rate == 10U);

    const auto cancelled = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 2U));
    executor.cancel(cancelled);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(cancelled, result) == rtos::PollState::kInvalid);
    CHECK(s_context->data.gnssRateHz.load(std::memory_order_acquire) == 10U);

    const auto badRate = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 20U));
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(badRate, fw::Result::kInvalidArg);

    // 网页单键落盘在同一轮完成。门控开关与阈值相互独立。
    fw::Command gateCmd = app::detail::packGnssGate(true, true, false, 0U);
    gateCmd.verb = static_cast<uint8_t>(app::GnssSubVerb::kApplyGgaGate);
    const auto gate = post(gateCmd);
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(gate, fw::Result::kOk);
    CHECK(s_context->storage.cfgRev() == cfgBefore + 1U);
    CHECK(getUserConfig(nvs)->ggaGate == 1U && getUserConfig(nvs)->ggaMinSats == 8U);

    const auto badGga =
        "$GNGGA,080000.00,3112.34567,N,12123.45678,E,4,10,0.8,15.2,M,-5.0,M,1.0,0001*7F\r\n";
    // 先把阈值设为 11，确认门控处于阻断，再验证失败的关闭操作无副作用。
    auto threshold = app::detail::packGnssGate(false, false, true, 11U);
    threshold.verb = gateCmd.verb;
    const auto minSats = post(threshold);
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(minSats, fw::Result::kOk);
    CHECK(s_context->storage.cfgRev() == cfgBefore + 2U);
    s_rx += badGga;
    advance(60U);
    const auto beforeGate = s_context->data.ggaGateStatus.read();
    CHECK(beforeGate.enabled && beforeGate.blocked && !s_context->gnss.ggaAllowed());
    const uint32_t rev = s_context->data.configRev.load(std::memory_order_acquire);

    nvs_shim_set_write_fail(ESP_FAIL);
    gateCmd.args[1] = 0U;
    const auto failed = post(gateCmd);
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(failed, fw::Result::kIoError);
    nvs_shim_set_write_fail(ESP_OK);
    advance(1600U);
    const auto afterGate = s_context->data.ggaGateStatus.read();
    CHECK(afterGate.enabled && afterGate.blocked && !s_context->gnss.ggaAllowed());
    CHECK(afterGate.minSats == beforeGate.minSats && afterGate.gateTrans == beforeGate.gateTrans);
    CHECK(s_context->data.configRev.load(std::memory_order_acquire) == rev);
    CHECK(getUserConfig(nvs)->ggaGate == 1U);

    s_context->bootConfig.safeDefaults = true;
    const auto readonly = post(gateCmd);
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(readonly, fw::Result::kInvalidState);
    s_context->bootConfig.safeDefaults = false;

    // 控制台命令同样立即返回写入结果；关机 kIo 队尾栅栏不触发额外写盘。
    const auto consoleGate = app::detail::packGnssGate(true, false, true, 9U);
    const auto writes = nvs_shim_blob_writes();
    s_context->gnss.onCommand(consoleGate, result);
    CHECK(fw::isOk(result.status) && nvs_shim_blob_writes() == writes + 1U);
    CHECK(getUserConfig(nvs)->ggaMinSats == 9U);
    const auto fence = post({.target = target, .verb = app::kGnssSaveFenceVerb});
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(fence, fw::Result::kOk);
    const auto badFence = post({.target = target, .verb = app::kGnssSaveFenceVerb, .argLen = 1U});
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(badFence, fw::Result::kInvalidArg);
    CHECK(nvs_shim_blob_writes() == writes + 1U);

    // 未完成的频率设置被重探立即终止，重探后的输出计划使用旧配置。
    const auto interruptedRate = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 2U));
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(interruptedRate, result) == rtos::PollState::kPending);
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kProbe)).status));
    expectDone(interruptedRate, fw::Result::kInvalidState);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_context->data.gnssCaps.read().navRateHz == 10U);
    CHECK(getUserConfig(nvs)->rate == 10U);

    // 保存期间第二条维护命令回忙，复位立即终止第一条。
    const fw::Command save{.target = target,
                           .verb = static_cast<uint8_t>(app::GnssSubVerb::kSaveReceiver)};
    const auto interruptedSave = post(save);
    const auto overlappingSave = post(save);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(interruptedSave, result) == rtos::PollState::kPending);
    expectDone(overlappingSave, fw::Result::kBusy);
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kReset)).status));
    expectDone(interruptedSave, fw::Result::kInvalidState);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    const auto savedAfterReset = post(save);
    rtos::ExecutorTestAccess::drain(executor);
    advance(500U);
    expectDone(savedAfterReset, fw::Result::kOk);

    // P2-1/P2-2 窗口 1：kMaintenance（kSave 在途）期间 kApplyRate / kPatchOutput 走延迟两阶段提交而非 kBusy。
    const auto maintSave1 = post(save);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(maintSave1, result) == rtos::PollState::kPending);
    const uint32_t applySeqBeforeMaintRate = s_context->data.gnssStatus.read().applySeq;
    const auto maintRate = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 2U));
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(maintRate, result) == rtos::PollState::kPending);
    advance(500U);
    expectDone(maintSave1, fw::Result::kOk);
    expectDone(maintRate, fw::Result::kOk);
    CHECK(s_context->data.gnssStatus.read().applySeq != applySeqBeforeMaintRate);
    CHECK(s_context->data.gnssCaps.read().navRateHz == 2U);
    CHECK(getUserConfig(nvs)->rate == 2U);

    const auto maintSave2 = post(save);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(maintSave2, result) == rtos::PollState::kPending);
    fw::Command patchGga{.target = target,
                         .verb = static_cast<uint8_t>(app::GnssSubVerb::kPatchOutput),
                         .argLen = app::kOutputPatchBytes};
    patchGga.args[0] = static_cast<uint8_t>(gnss::outputMsgId(gnss::OutputMsg::kGga));
    patchGga.args[2] = 0xF4U;
    patchGga.args[3] = 0x01U; // 500 ms。
    const auto maintOut = post(patchGga);
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(maintOut, result) == rtos::PollState::kPending);
    advance(500U);
    expectDone(maintSave2, fw::Result::kOk);
    expectDone(maintOut, fw::Result::kOk);
    CHECK(s_context->data.gnssOutCfg.read().period(gnss::outputMsgId(gnss::OutputMsg::kGga)) ==
          500U);

    // T1：kReadback 与 kConfiguring 瞬态下 kApplyRate / kSetRate 必须返回 kBusy 且不改 NVS。
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssSubVerb::kReadback)).status));
    advance(20U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kReadback);
    const auto rbRateTicket = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 5U));
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(rbRateTicket, fw::Result::kBusy);
    const std::array<uint8_t, 1U> legacyRate5{5U};
    CHECK(command(static_cast<uint8_t>(app::GnssVerb::kSetRate), legacyRate5).status ==
          fw::Result::kBusy);
    CHECK(getUserConfig(nvs)->rate == 2U);
    advance(2500U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);

    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kProbe)).status));
    for (int step = 0;
         step < 150 && s_context->data.gnssStatus.read().state != gnss::State::kConfiguring;
         ++step) {
        advance(20U);
    }
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kConfiguring);
    const auto cfgRateTicket = post(makeRateCmd(app::GnssSubVerb::kApplyRate, 5U));
    rtos::ExecutorTestAccess::drain(executor);
    expectDone(cfgRateTicket, fw::Result::kBusy);
    CHECK(getUserConfig(nvs)->rate == 2U);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);

    app::bindSettings(*s_context);
    settings::Value gsa{};
    CHECK(s_context->settings.get("gnss.out.gsa", gsa) && gsa.textView() == "1");
    settings::Ticket gsaTicket{};
    CHECK(s_context->settings.set("gnss.out.gsa", gsa.textView(), settings::Caller::kConsole,
                                  gsaTicket) == settings::Error::kOk);
    rtos::ExecutorTestAccess::drain(executor);
    advance(1000U);
    CHECK(s_context->settings.poll(gsaTicket, result) == settings::PollState::kDone &&
          fw::isOk(result.status));

    rtos::ExecutorTestAccess::bind(executor, nullptr);
    s_context->ioExecutor = nullptr;
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // P2-1/P2-2 窗口 2：探测未完成（model == kUnknown，state != kRunning）时，
    // kApplyRate / kPatchOutput 立即落盘、推进 applySeq 并返回 kOk（与旧版一致）。
    bootP2TargetCase(14U, nvs, demux, pipe, 115200U, 0U, true, false);
    CHECK(s_context->data.gnssStatus.read().state != gnss::State::kRunning);
    CHECK(!s_context->data.gnssCaps.read().valid);
    {
        rtos::Executor preExec{};
        app::ExecutorControlStorage<4U> preControl{};
        std::array<StackType_t, 256U> preStack{};
        const std::array preMods{fw::Module{.name = "gnss",
                                            .id = target,
                                            .executor = execId,
                                            .self = &s_context->gnss,
                                            .ops = &ops}};
        CHECK(fw::isOk(preExec.init({.name = "io", .id = execId, .priority = 9U}, preMods,
                                    app::viewOf(preControl, preStack))));
        s_context->ioExecutor = &preExec;
        rtos::ExecutorTestAccess::bind(preExec, &preControl.tcb);

        const uint32_t seqBeforeRate = s_context->data.gnssStatus.read().applySeq;
        rtos::Ticket preRateTicket{};
        CHECK(fw::isOk(preExec.post(makeRateCmd(app::GnssSubVerb::kApplyRate, 5U),
                                    rtos::Caller::kConsole, preRateTicket)));
        rtos::ExecutorTestAccess::drain(preExec);
        CHECK(preExec.poll(preRateTicket, result) == rtos::PollState::kDone);
        CHECK(result.status == fw::Result::kOk);
        CHECK(s_context->data.gnssStatus.read().applySeq != seqBeforeRate);
        CHECK(getUserConfig(nvs)->rate == 5U);

        fw::Command prePatch{.target = target,
                             .verb = static_cast<uint8_t>(app::GnssSubVerb::kPatchOutput),
                             .argLen = app::kOutputPatchBytes};
        prePatch.args[0] = static_cast<uint8_t>(gnss::outputMsgId(gnss::OutputMsg::kGga));
        rtos::Ticket preOutTicket{};
        CHECK(fw::isOk(preExec.post(prePatch, rtos::Caller::kConsole, preOutTicket)));
        rtos::ExecutorTestAccess::drain(preExec);
        CHECK(preExec.poll(preOutTicket, result) == rtos::PollState::kDone);
        CHECK(result.status == fw::Result::kNotSupported);

        rtos::ExecutorTestAccess::bind(preExec, nullptr);
        s_context->ioExecutor = nullptr;
    }
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    // 测试阶段的旧散键和 v1 输出记录均应忽略。
    CHECK(nvs_erase_key(nvs, "cfg_v1") == ESP_OK);
    const std::array<uint8_t, 8U> legacy{1U, 0x3FU, 254U, 251U, 1U, 1U, 5U, 253U};
    CHECK(nvs_set_blob(nvs, "out", legacy.data(), legacy.size()) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "rate", 5U) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "gsv", 0U) == ESP_OK);
    const auto good = userConfigFixture({}, 10U);
    const auto raw = std::bit_cast<std::array<uint8_t, sizeof(good)>>(good);
    CHECK(nvs_set_blob(nvs, "cfg_v1", raw.data(), raw.size() - 1U) == ESP_OK);
    CHECK(s_context->storage.loadKeys({&app::gnss_store::kConfigRecordKey, 1U}).failed == 1U);
    auto bad = good;
    bad.ggaMinSats = 41U;
    putUserConfig(nvs, bad);
    CHECK(s_context->storage.loadKeys({&app::gnss_store::kConfigRecordKey, 1U}).failed == 1U);
    bad = good;
    bad.out[2] ^= 1U;
    putUserConfig(nvs, bad);
    CHECK(!getUserConfig(nvs).has_value());
    CHECK(s_context->storage.loadKeys({&app::gnss_store::kConfigRecordKey, 1U}).failed == 1U);
    CHECK(nvs_erase_key(nvs, "cfg_v1") == ESP_OK);

    bootP2TargetCase(13U, nvs, demux, pipe, 460800U, 0U, true, false);
    advance(3000U);
    CHECK(s_context->data.gnssCaps.read().navRateHz == 1U);
    CHECK(s_context->data.gnssOutCfg.read() == app::data::GnssOutConfig::defaults());
    CHECK(s_context->data.ggaGateStatus.read().minSats == 8U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // T5：预存 20 Hz + 自定义输出表，但探测型号（CM680）最高支持 10 Hz → 回退 10 Hz 且保留输出表。
    auto customOut = app::data::GnssOutConfig::defaults();
    CHECK(fw::isOk(customOut.set(gnss::outputMsgId(gnss::OutputMsg::kGga), 2000U)));
    putUserConfig(nvs, userConfigFixture(customOut, 20U));
    CHECK(nvs_commit(nvs) == ESP_OK);
    bootP2TargetCase(15U, nvs, demux, pipe, 460800U, 0U, true, false);
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_context->data.gnssCaps.read().navRateHz == 10U);
    CHECK(s_context->data.gnssRateHz.load(std::memory_order_acquire) == 10U);
    CHECK(getUserConfig(nvs)->rate == 10U);
    CHECK(s_context->data.gnssOutCfg.read() == customOut);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    nvs_close(nvs);
}

/** @brief 在 P2 板上以模拟 F9P 接收机启动 GnssModule 并推进至 kRunning。 */
static void bootF9pModule(size_t slot, nvs_handle_t nvs, std::span<uint8_t> demux,
                          std::span<uint8_t> pipe, std::string_view fw,
                          std::optional<core::SatTrackConfig> presetSat = std::nullopt,
                          uint8_t presetRate = 1U, bool nakHighPrec = false)
{
    s_f9pMode = true;
    s_f9pFw = fw;
    s_f9pDropSatAck = false;
    s_f9pRecordTx = false;
    s_f9pFailNextWrite = false;
    s_f9pNakGgaMsgout = false;
    s_f9pDropOtherMsgoutAcks = false;
    s_f9pNakHighPrecPort = nakHighPrec;
    s_f9pLastRateMeasMs = 0U;
    s_f9pRateMeasWrites = 0U;
    s_f9pLastGgaEpochs = 0xFFU;
    s_f9pGgaWrites = 0U;
    s_f9pLastGsvEpochs = 0xFFU;
    s_f9pGsvWrites = 0U;
    s_f9pLastNavSatEpochs = 0xFFU;
    s_f9pHighPrecNaks = 0U;
    s_f9pSatValsets = 0U;
    s_f9pTxLog.clear();
    s_lastF9pSatValsetLen = 0U;
    s_rx.clear();
    s_readyAt = 0U;
    s_receiverBaud = 115200U;
    s_p2 = true;
    s_context = &s_f9pContexts[slot];
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    CHECK(nvs_set_u32(nvs, "baud", 115200U) == ESP_OK);
    CHECK(nvs_set_u32(nvs, "cache_baud", 115200U) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "family", static_cast<uint8_t>(gnss::Family::kUblox)) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "model", static_cast<uint8_t>(gnss::Model::kZedF9p)) == ESP_OK);
    putUserRate(nvs, presetRate);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kUserConfigKeys).failed == 0U);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kCacheKeys).failed == 0U);
    s_context->bootConfig.gnssBaud = 115200U;
    s_context->bootConfig.userNvsReady = true;
    s_context->boardProfile = app::board::byId(app::board::BoardId::kP2V141);
    CHECK(s_context->boardProfile != nullptr);
    if (presetSat.has_value()) {
        s_context->data.gnssSatTrack.write(*presetSat);
    }
    CHECK(fw::isOk(s_context->gnss.init()));
    CHECK(fw::isOk(s_context->gnss.start()));
    advance(3000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
}

/** @brief 验证 F9P 600 ms 稳定期、快速连发 kBusy 与 NVS 写入失败自动回滚（RU1-02/04/06/08）。 */
static void verifyF9pSettleBusyAndRollback(rtos::Executor &executor)
{
    const auto target = app::id(app::ModuleKind::kGnss);
    auto postCmd = [&](const fw::Command &cmd) {
        rtos::Ticket t{};
        CHECK(fw::isOk(executor.post(cmd, rtos::Caller::kWeb, t)));
        rtos::ExecutorTestAccess::drain(executor);
        return t;
    };
    fw::CommandResult res{};

    // RU1-02：F9P 拒绝 gnss.const.gps 与 gps=0，且不写串口
    const unsigned valsetsBefore = s_f9pSatValsets;
    fw::Command gpsPatch{.target = target,
                         .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                         .argLen = 2U};
    gpsPatch.args[0] = settings::const_bit::kGps;
    gpsPatch.args[1] = 0U;
    CHECK(executor.poll(postCmd(gpsPatch), res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kNotSupported);
    CHECK(s_f9pSatValsets == valsetsBefore);

    // RU1-04/08：1 字节 gnss.cutoff=20 下发后 ACK 立即到达，但须在 600 ms 稳定期内保持 kPending 且拒连发
    fw::Command cutoffCmd{.target = target,
                          .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                          .argLen = 1U};
    cutoffCmd.args[0] = 20U;
    const auto t1 = postCmd(cutoffCmd);
    advance(60U);
    CHECK(executor.poll(t1, res) == rtos::PollState::kPending);
    // 稳定期内快速连发新请求必须立即回 kBusy
    cutoffCmd.args[0] = 25U;
    CHECK(executor.poll(postCmd(cutoffCmd), res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kBusy);
    advance(620U);
    CHECK(executor.poll(t1, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    CHECK(s_context->data.gnssSatTrack.read()->cutoffDeg == 20U);

    // RU1-06：NVS 写盘失败时尽最大努力回写旧快照（cutoff=20）并向调用方报 kIoError
    nvs_shim_set_write_fail(ESP_FAIL);
    const unsigned beforeFail = s_f9pSatValsets;
    cutoffCmd.args[0] = 35U;
    const auto tFail = postCmd(cutoffCmd);
    advance(1500U);
    nvs_shim_set_write_fail(ESP_OK);
    CHECK(executor.poll(tFail, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kIoError);
    // 发生 2 次写（新值 35 + 回滚旧值 20），且末帧 MINELEV 为 20、快照仍为 20
    CHECK(s_f9pSatValsets == beforeFail + 2U);
    CHECK((s_lastF9pSatValsetLen > 14U) && (s_lastF9pSatValset[14U] == 20U));
    CHECK(s_context->data.gnssSatTrack.read()->cutoffDeg == 20U);
}

/** @brief 验证 F9P 跨 512 B 块 RTCM3 帧边界插入 UBX 与超时/重同步期零溢出排空（RU1-07）。 */
static void verifyF9pRtcmFramingAndDrain(rtos::Executor &executor)
{
    const auto target = app::id(app::ModuleKind::kGnss);
    // 600 B 的 RTCM3 帧跨过 512 B 块边界：先排空首块 512 B（帧未结束），再发起 F9P 卫星命令
    const std::string rtcm600 = makeRtcm3Frame(594U);
    CHECK(rtcm600.size() == 600U);
    s_f9pTxLog.clear();
    s_f9pRecordTx = true;
    CHECK(s_context->rtcmPipe.push(std::span<const uint8_t>{
        reinterpret_cast<const uint8_t *>(rtcm600.data()), rtcm600.size()}));
    // 单次 poll 只写 1 块 512 B，此时处于 RTCM3 帧中部
    static_cast<void>(s_context->gnss.poll(s_now));
    CHECK(s_f9pTxLog.size() == 512U);
    // 发起 F9P 截止角修改，下一次 poll 必须先发完剩余 88 B RTCM3 再在偏移 600 插入 UBX VALSET
    fw::Command cutoffCmd{.target = target,
                          .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                          .argLen = 1U};
    cutoffCmd.args[0] = 30U;
    rtos::Ticket tBoundary{};
    CHECK(fw::isOk(executor.post(cutoffCmd, rtos::Caller::kWeb, tBoundary)));
    rtos::ExecutorTestAccess::drain(executor);
    advance(700U);
    fw::CommandResult res{};
    CHECK(executor.poll(tBoundary, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    CHECK(s_f9pTxLog.size() > 602U);
    CHECK(std::memcmp(s_f9pTxLog.data(), rtcm600.data(), 600U) == 0);
    CHECK((static_cast<uint8_t>(s_f9pTxLog[600U]) == 0xB5U) &&
          (static_cast<uint8_t>(s_f9pTxLog[601U]) == 0x62U));
    s_f9pRecordTx = false;

    // 满载管道在 1000 ms 超时 + 300 ms 重同步期间持续排空，总写入 > 4096 B 仍零溢出
    s_f9pDropSatAck = true;
    const uint32_t droppedBefore = s_context->rtcmPipe.stats().droppedBytes;
    const uint32_t writtenBefore = s_context->rtcmPipe.stats().writtenBytes;
    cutoffCmd.args[0] = 15U;
    rtos::Ticket tTimeout{};
    CHECK(fw::isOk(executor.post(cutoffCmd, rtos::Caller::kWeb, tTimeout)));
    rtos::ExecutorTestAccess::drain(executor);
    const std::string rtcm400 = makeRtcm3Frame(394U);
    for (unsigned step = 0U; step < 75U; ++step) {
        if (step < 14U) {
            CHECK(s_context->rtcmPipe.push(std::span<const uint8_t>{
                reinterpret_cast<const uint8_t *>(rtcm400.data()), rtcm400.size()}));
        }
        advance(20U);
    }
    s_f9pDropSatAck = false;
    CHECK(executor.poll(tTimeout, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kTimeout);
    CHECK(s_context->rtcmPipe.stats().droppedBytes == droppedBefore);
    CHECK((s_context->rtcmPipe.stats().writtenBytes - writtenBefore) >= 5600U);
}

/** @brief 验证遗留 gps=0 NVS blob 在重放失败后，6 字节 gps=0 仍拒但 1/2 字节补丁归一化 GPS=1 恢复（NRU1-02）。 */
static void verifyF9pLegacyGps0FailedReplay(nvs_handle_t nvs, std::span<uint8_t> demux,
                                            std::span<uint8_t> pipe)
{
    const core::SatTrackConfig legacyBlob{
        .cutoffDeg = 12U, .gps = 0U, .glo = 1U, .bds = 1U, .gal = 1U, .sbas = 0U};
    const auto encodedLegacy = core::encodeSatTrackConfig(legacyBlob);
    CHECK(app::store::writeBlob(app::store::kPhoneSatCfgKey, encodedLegacy) == ESP_OK);
    // 启动期间丢弃卫星 VALSET ACK，使冷启重放超时失败，gnssSatTrack 保持 gps=0。
    s_f9pMode = true;
    s_f9pFw = "HPG 1.32";
    s_f9pDropSatAck = true;
    s_f9pRecordTx = false;
    s_f9pFailNextWrite = false;
    s_f9pSatValsets = 0U;
    s_f9pTxLog.clear();
    s_lastF9pSatValsetLen = 0U;
    s_rx.clear();
    s_readyAt = 0U;
    s_receiverBaud = 115200U;
    s_p2 = true;
    s_context = &s_f9pContexts[2U];
    s_context->bindContexts();
    CHECK(fw::isOk(s_context->gnss.bindStorage(demux)));
    CHECK(fw::isOk(s_context->rtcmPipe.bindStorage(pipe)));
    CHECK(nvs_set_u32(nvs, "baud", 115200U) == ESP_OK);
    CHECK(nvs_set_u32(nvs, "cache_baud", 115200U) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "family", static_cast<uint8_t>(gnss::Family::kUblox)) == ESP_OK);
    CHECK(nvs_set_u8(nvs, "model", static_cast<uint8_t>(gnss::Model::kZedF9p)) == ESP_OK);
    putUserRate(nvs, 1U);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kUserConfigKeys).failed == 0U);
    CHECK(s_context->storage.loadKeys(app::gnss_store::kCacheKeys).failed == 0U);
    s_context->bootConfig.gnssBaud = 115200U;
    s_context->bootConfig.userNvsReady = true;
    s_context->boardProfile = app::board::byId(app::board::BoardId::kP2V141);
    s_context->data.gnssSatTrack.write(legacyBlob);
    CHECK(fw::isOk(s_context->gnss.init()));
    CHECK(fw::isOk(s_context->gnss.start()));
    advance(4500U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_f9pSatValsets >= 1U);
    // 重放失败后 RAM 快照仍为 gps=0。
    CHECK(s_context->data.gnssSatTrack.read()->gps == 0U);
    s_f9pDropSatAck = false;

    rtos::Executor executor{};
    app::ExecutorControlStorage<4U> control{};
    std::array<StackType_t, 256U> stack{};
    const auto execId = app::id(app::ExecKind::kIo);
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::ModuleOps ops{};
    ops.onCommand = [](void *self, const fw::Command &cmd, fw::CommandResult &out) noexcept {
        static_cast<app::GnssModule *>(self)->onCommand(cmd, out);
    };
    const std::array modules{fw::Module{
        .name = "gnss", .id = target, .executor = execId, .self = &s_context->gnss, .ops = &ops}};
    CHECK(fw::isOk(executor.init({.name = "io", .id = execId, .priority = 9U}, modules,
                                 app::viewOf(control, stack))));
    s_context->ioExecutor = &executor;
    rtos::ExecutorTestAccess::bind(executor, &control.tcb);
    auto postCmd = [&](const fw::Command &cmd) {
        rtos::Ticket t{};
        CHECK(fw::isOk(executor.post(cmd, rtos::Caller::kWeb, t)));
        rtos::ExecutorTestAccess::drain(executor);
        return t;
    };
    fw::CommandResult res{};

    // 1. 6 字节全量请求含 gps=0 仍必须被拒（kInvalidArg）。
    fw::Command fullGps0{.target = target,
                         .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                         .argLen = static_cast<uint8_t>(encodedLegacy.size())};
    std::memcpy(fullGps0.args.data(), encodedLegacy.data(), encodedLegacy.size());
    CHECK(executor.poll(postCmd(fullGps0), res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kInvalidArg);

    // 2. 1 字节 cutoff 补丁在 gps=0 遗留态下归一化 gps=1 并成功落盘，不得锁死网页配置。
    fw::Command cutoffCmd{.target = target,
                          .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                          .argLen = 1U};
    cutoffCmd.args[0] = 22U;
    const auto tCutoff = postCmd(cutoffCmd);
    advance(700U);
    CHECK(executor.poll(tCutoff, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    const auto afterCutoff = s_context->data.gnssSatTrack.read();
    CHECK(afterCutoff.has_value() && (afterCutoff->cutoffDeg == 22U) && (afterCutoff->gps == 1U));

    // 3. 2 字节非 GPS 星座补丁在 gps=0 遗留态下同样归一化 gps=1 并成功落盘。
    s_context->data.gnssSatTrack.write(legacyBlob);
    fw::Command bdsPatch{.target = target,
                         .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                         .argLen = 2U};
    bdsPatch.args[0] = settings::const_bit::kBds;
    bdsPatch.args[1] = 0U;
    const auto tBds = postCmd(bdsPatch);
    advance(700U);
    CHECK(executor.poll(tBds, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    const auto afterBds = s_context->data.gnssSatTrack.read();
    CHECK(afterBds.has_value() && (afterBds->bds == 0U) && (afterBds->gps == 1U));

    rtos::ExecutorTestAccess::bind(executor, nullptr);
    s_context->ioExecutor = nullptr;
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
}

/** @brief 验证拆包 RTCM3 帧未到帧尾时控制器写操作必须延后至帧尾或 200 ms stall（NRU1-03）。 */
static void verifyF9pControllerWriteRtcmSplitFrame(rtos::Executor &executor)
{
    const auto target = app::id(app::ModuleKind::kGnss);
    const std::string rtcm200 = makeRtcm3Frame(194U);
    CHECK(rtcm200.size() == 200U);
    s_f9pTxLog.clear();
    s_f9pRecordTx = true;

    // 先仅推送前 80 B（RTCM3 帧拆包，后 120 B 尚未到达）。
    CHECK(s_context->rtcmPipe.push(
        std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(rtcm200.data()), 80U}));
    static_cast<void>(s_context->gnss.poll(s_now));
    CHECK(s_f9pTxLog.size() == 80U);

    // 发起会触发控制器写（kConfiguring VALSET）的速率切换，帧尾未到前禁止插写 UBX。
    fw::Command rateCmd{
        .target = target, .verb = static_cast<uint8_t>(app::GnssVerb::kSetRate), .argLen = 1U};
    rateCmd.args[0] = 5U;
    rtos::Ticket tRate{};
    CHECK(fw::isOk(executor.post(rateCmd, rtos::Caller::kWeb, tRate)));
    rtos::ExecutorTestAccess::drain(executor);
    advance(60U);
    CHECK(s_f9pTxLog.size() == 80U);

    // 推送剩余 120 B 完成该 RTCM3 帧：控制器 UBX 写必须在精确偏移 200 处开始。
    CHECK(s_context->rtcmPipe.push(
        std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(rtcm200.data()) + 80U, 120U}));
    advance(600U);
    fw::CommandResult res{};
    CHECK(executor.poll(tRate, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    CHECK(s_f9pTxLog.size() > 202U);
    CHECK(std::memcmp(s_f9pTxLog.data(), rtcm200.data(), 200U) == 0);
    CHECK((static_cast<uint8_t>(s_f9pTxLog[200U]) == 0xB5U) &&
          (static_cast<uint8_t>(s_f9pTxLog[201U]) == 0x62U));
    // 等待重配后触发的 sat_replay_ 稳定期结束，避免下一条 kSetRate 命中 kBusy。
    advance(700U);

    // 验证 200 ms stall 兜底：半帧后永不补齐后半段，200 ms 内不插写，超过 200 ms 自动推进不死锁。
    s_f9pTxLog.clear();
    CHECK(s_context->rtcmPipe.push(
        std::span<const uint8_t>{reinterpret_cast<const uint8_t *>(rtcm200.data()), 40U}));
    static_cast<void>(s_context->gnss.poll(s_now));
    CHECK(s_f9pTxLog.size() == 40U);
    rateCmd.args[0] = 1U;
    rtos::Ticket tStall{};
    CHECK(fw::isOk(executor.post(rateCmd, rtos::Caller::kWeb, tStall)));
    rtos::ExecutorTestAccess::drain(executor);
    advance(100U);
    CHECK(s_f9pTxLog.size() == 40U);
    advance(800U);
    CHECK(executor.poll(tStall, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    CHECK((s_f9pTxLog.size() > 42U) && (static_cast<uint8_t>(s_f9pTxLog[40U]) == 0xB5U) &&
          (static_cast<uint8_t>(s_f9pTxLog[41U]) == 0x62U));
    s_f9pRecordTx = false;
    advance(700U);
}

/** @brief 验证 writeSeqTx 串口写失败时立即清理 ValsetTracker，不触发 1 s 假超时与 300 ms resync 阻塞（NRU1-04）。 */
static void verifyF9pSeqWriteFailClearsTracker(rtos::Executor &executor)
{
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::Command cutoffCmd{.target = target,
                          .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack),
                          .argLen = 1U};
    cutoffCmd.args[0] = 18U;
    s_f9pFailNextWrite = true;
    rtos::Ticket tFail{};
    CHECK(fw::isOk(executor.post(cutoffCmd, rtos::Caller::kWeb, tFail)));
    rtos::ExecutorTestAccess::drain(executor);
    advance(40U);
    fw::CommandResult res{};
    CHECK(executor.poll(tFail, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kIoError);

    // 越过 1000 ms 进入若残留 in_flight_ 会触发的 300 ms resync 窗口，新请求仍必须立刻被受理。
    advance(1050U);
    cutoffCmd.args[0] = 19U;
    rtos::Ticket tNext{};
    CHECK(fw::isOk(executor.post(cutoffCmd, rtos::Caller::kWeb, tNext)));
    rtos::ExecutorTestAccess::drain(executor);
    CHECK(executor.poll(tNext, res) == rtos::PollState::kPending);
    advance(700U);
    CHECK(executor.poll(tNext, res) == rtos::PollState::kDone);
    CHECK(res.status == fw::Result::kOk);
    CHECK(s_context->data.gnssSatTrack.read()->cutoffDeg == 19U);
}

/** @brief 读取 cfg_v1 中的原始输出表。 @param nvs: 句柄。 @param[out] blob: 输出。 @retval 实际长度。 */
static size_t readOutBlob(nvs_handle_t nvs,
                          std::array<uint8_t, app::data::GnssOutConfig::kBlobBytes> &blob)
{
    const auto record = getUserConfig(nvs);
    CHECK(record.has_value());
    blob = record->out;
    return record->outLen;
}

/** @brief 输出超时时 GGA 已关闭，等待首轮结束后补发已确认计划。 */
static void verifyF9pOutputTimeoutRollback(rtos::Executor &executor, nvs_handle_t nvs)
{
    constexpr auto kGga = gnss::outputMsgId(gnss::OutputMsg::kGga);
    auto &data = s_context->data;
    auto &service = s_context->settings;
    std::array<uint8_t, app::data::GnssOutConfig::kBlobBytes> beforeNvs{};
    const size_t len = readOutBlob(nvs, beforeNvs);
    const uint32_t outputSeq = data.gnssStatus.read().outputSeq;
    const auto old = data.gnssOutCfg.read();
    CHECK(old.period(kGga) == 500U && s_f9pLastGgaEpochs == 5U);

    s_f9pDropOtherMsgoutAcks = true;
    settings::Ticket ticket{};
    CHECK(service.set("gnss.out.gga", "0", settings::Caller::kWeb, ticket) == settings::Error::kOk);
    rtos::ExecutorTestAccess::drain(executor);
    advance(5100U);

    fw::CommandResult result{};
    CHECK(service.poll(ticket, result) == settings::PollState::kDone);
    CHECK(result.status == fw::Result::kIoError);
    CHECK(data.gnssStatus.read().state == gnss::State::kOutput);
    CHECK(data.gnssStatus.read().outputSeq == outputSeq && s_f9pLastGgaEpochs == 0U);
    CHECK(data.gnssOutCfg.read() == old);

    s_f9pDropOtherMsgoutAcks = false;
    // 回滚约 0.4 s 内完成；仿真无 NMEA 时约 2.5 s 后静默看门狗会重探测并再跑一轮输出，故只等 1 s。
    advance(1000U);
    const auto restored = data.gnssStatus.read();
    CHECK(restored.state == gnss::State::kRunning && restored.outputSeq == outputSeq + 2U);
    CHECK(restored.lastApply == app::GnssApply::kRestored && restored.failedMask == 0U);
    CHECK(s_f9pLastGgaEpochs == 5U && restored.catalogPeriodMs[gnss::catalogSlot(kGga)] == 1000U);
    std::array<uint8_t, app::data::GnssOutConfig::kBlobBytes> afterNvs{};
    CHECK(readOutBlob(nvs, afterNvs) == len && beforeNvs == afterNvs);
    CHECK(data.gnssOutCfg.read() == old);
}

/** @brief U2 端到端回归：F9P caps、gnss.out.gsv=0、1->5 Hz 500 ms 周期对齐应用并保留原始覆盖、频率回滚恢复 CFG-RATE-MEAS、改频不重放星座与 HPG 1.12 高精度 NAK 降级。 */
static void verifyF9pRateOutputAndRollback(nvs_handle_t nvs, std::span<uint8_t> demux,
                                           std::span<uint8_t> pipe)
{
    // 预置默认输出表与 1 Hz，启动 F9P（slot 3）。
    const auto initOut = app::data::GnssOutConfig::defaults();
    std::array<uint8_t, app::data::GnssOutConfig::kBlobBytes> blob{};
    putUserConfig(nvs, userConfigFixture(initOut, 1U));
    CHECK(nvs_commit(nvs) == ESP_OK);

    bootF9pModule(3U, nvs, demux, pipe, "HPG 1.32", std::nullopt, 1U, false);
    const auto caps1 = s_context->data.gnssCaps.read();
    CHECK(caps1.valid && caps1.navRateHz == 1U && caps1.navRateCount == 3U);
    CHECK(caps1.navRatesHz[0] == 1U && caps1.navRatesHz[1] == 2U && caps1.navRatesHz[2] == 5U);
    CHECK(s_f9pLastGsvEpochs == 4U);

    rtos::Executor executor{};
    app::ExecutorControlStorage<4U> control{};
    std::array<StackType_t, 256U> stack{};
    const auto execId = app::id(app::ExecKind::kIo);
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::ModuleOps ops{};
    ops.onCommand = [](void *self, const fw::Command &cmd, fw::CommandResult &out) noexcept {
        static_cast<app::GnssModule *>(self)->onCommand(cmd, out);
    };
    const std::array modules{fw::Module{
        .name = "gnss", .id = target, .executor = execId, .self = &s_context->gnss, .ops = &ops}};
    CHECK(fw::isOk(executor.init({.name = "io", .id = execId, .priority = 9U}, modules,
                                 app::viewOf(control, stack))));
    s_context->ioExecutor = &executor;
    rtos::ExecutorTestAccess::bind(executor, &control.tcb);
    app::bindSettings(*s_context);

    // r4 R8：net.* 读回走真实 SettingsBackend：enable/apn/user 取自 NVS 已提交快照，密码只回掩码。
    {
        app::NetConfigView view{};
        view.available = true;
        view.enable = true;
        view.passSet = true;
        constexpr std::string_view kApn = "cmnet";
        constexpr std::string_view kUser = "u1";
        std::copy(kApn.begin(), kApn.end(), view.apn.begin());
        std::copy(kUser.begin(), kUser.end(), view.user.begin());
        s_context->data.netConfig.write(view);
        settings::Value netVal{};
        CHECK(s_context->settings.get("net.enable", netVal) && netVal.boolVal);
        CHECK(s_context->settings.get("net.apn", netVal) && netVal.textView() == "cmnet");
        CHECK(s_context->settings.get("net.user", netVal) && netVal.textView() == "u1");
        CHECK(s_context->settings.get("net.pass", netVal) && netVal.textView().empty() &&
              netVal.secretSet);
        view.passSet = false;
        s_context->data.netConfig.write(view);
        CHECK(s_context->settings.get("net.pass", netVal) && netVal.textView().empty() &&
              !netVal.secretSet);
    }

    auto runSetting = [&](std::string_view key, std::string_view val, settings::Caller caller,
                          uint32_t waitMs) -> fw::Result {
        settings::Ticket t{};
        const auto err = s_context->settings.set(key, val, caller, t);
        CHECK(err == settings::Error::kOk);
        rtos::ExecutorTestAccess::drain(executor);
        advance(waitMs);
        fw::CommandResult r{};
        CHECK(s_context->settings.poll(t, r) == settings::PollState::kDone);
        return r.status;
    };

    constexpr auto kGga = gnss::outputMsgId(gnss::OutputMsg::kGga);
    constexpr auto kGsv = gnss::outputMsgId(gnss::OutputMsg::kGsv);
    settings::Value got{};
    settings::Domain domain{};
    CHECK(s_context->settings.domain("gnss.out.gsv", domain) && domain.enumCount == 4U);
    CHECK(s_context->settings.get("gnss.out.gsv", got) && got.textView() == "4");
    CHECK(fw::isOk(runSetting("gnss.out.gsv", "0", settings::Caller::kConsole, 600U)));
    CHECK(s_f9pLastGsvEpochs == 0U);
    CHECK(s_context->settings.get("gnss.out.gsv", got) && got.textView() == "0");
    CHECK(fw::isOk(runSetting("gnss.out.gsv", "default", settings::Caller::kConsole, 600U)));
    CHECK(s_f9pLastGsvEpochs == 4U && !s_context->data.gnssOutCfg.read().period(kGsv));

    const unsigned satBefore = s_f9pSatValsets;
    CHECK(fw::isOk(runSetting("gnss.rate", "2", settings::Caller::kConsole, 800U)));
    CHECK(s_f9pLastRateMeasMs == 500U && s_f9pLastGsvEpochs == 4U);
    CHECK(fw::isOk(runSetting("gnss.out.gga", "0.5", settings::Caller::kWeb, 600U)));
    CHECK(s_f9pLastGgaEpochs == 1U);
    CHECK(fw::isOk(runSetting("gnss.rate", "5", settings::Caller::kConsole, 800U)));
    CHECK(s_f9pLastRateMeasMs == 200U && s_f9pLastGgaEpochs == 5U && s_f9pLastGsvEpochs == 4U);
    CHECK(s_f9pSatValsets == satBefore);
    // G6-2：同一组写一次提交定位频率与 GGA 门控阈值，只推进一次 cfg_rev。
    const uint8_t savedRate = getUserConfig(nvs)->rate;
    const uint8_t savedMinSats = getUserConfig(nvs)->ggaMinSats;
    const uint32_t groupRevBefore = s_context->storage.cfgRev();
    settings::Ticket groupTicket{};
    const std::array groupFields{settings::FieldWrite{settings::KeyId::kGnssRate, "2"},
                                 settings::FieldWrite{settings::KeyId::kGnssGgaGateMinSats, "12"}};
    CHECK(s_context->settings.setNetGroup(groupFields, settings::Caller::kMqtt, groupTicket) ==
          settings::Error::kOk);
    rtos::ExecutorTestAccess::drain(executor);
    advance(800U);
    fw::CommandResult groupResult{};
    CHECK(s_context->settings.poll(groupTicket, groupResult) == settings::PollState::kDone);
    CHECK(fw::isOk(groupResult.status));
    CHECK(s_context->storage.cfgRev() == groupRevBefore + 1U);
    CHECK(s_f9pLastRateMeasMs == 500U);
    CHECK(getUserConfig(nvs)->rate == 2U && getUserConfig(nvs)->ggaMinSats == 12U);
    CHECK(s_context->data.ggaGateStatus.read().minSats == 12U);
    settings::Ticket restoreTicket{};
    const auto savedRateText = std::to_string(static_cast<unsigned>(savedRate));
    const auto savedMinSatsText = std::to_string(static_cast<unsigned>(savedMinSats));
    const std::array restoreFields{
        settings::FieldWrite{settings::KeyId::kGnssRate, savedRateText},
        settings::FieldWrite{settings::KeyId::kGnssGgaGateMinSats, savedMinSatsText}};
    CHECK(s_context->settings.setNetGroup(restoreFields, settings::Caller::kConsole,
                                          restoreTicket) == settings::Error::kOk);
    rtos::ExecutorTestAccess::drain(executor);
    advance(800U);
    fw::CommandResult restoreResult{};
    CHECK(s_context->settings.poll(restoreTicket, restoreResult) == settings::PollState::kDone);
    CHECK(fw::isOk(restoreResult.status));
    CHECK(getUserConfig(nvs)->rate == savedRate && getUserConfig(nvs)->ggaMinSats == savedMinSats);
    // G6 复审回归：GNSS 异步提交在 kIo 落地前复检 if_rev，在途并发修改须回滚并返回 VERSION_CONFLICT。
    const auto makeCfgGroupCmd = [](uint8_t mask, uint8_t rate, uint8_t minSats, uint32_t ifRev) {
        fw::Command cmd{.target = app::id(app::ModuleKind::kGnss),
                        .verb = static_cast<uint8_t>(app::GnssSubVerb::kApplyCfgGroup),
                        .argLen = app::kApplyCfgGroupIfRevArgBytes};
        cmd.args[0] = mask;
        cmd.args[1] = rate;
        cmd.args[2] = minSats;
        std::memcpy(&cmd.args[app::kApplyCfgGroupArgBytes], &ifRev, sizeof(ifRev));
        return cmd;
    };
    const uint32_t asyncRevBefore = s_context->storage.cfgRev();
    rtos::Ticket asyncTicket{};
    CHECK(fw::isOk(executor.post(makeCfgGroupCmd(3U, 2U, 12U, asyncRevBefore),
                                 rtos::Caller::kConsole, asyncTicket)));
    rtos::ExecutorTestAccess::drain(executor);
    advance(50U);
    // 接收机改速在途时，其他入口并发提交推进 cfg_rev。
    s_context->storage.cfgChanged(settings::CfgGroup::kNetLost, settings::Caller::kWeb);
    CHECK(s_context->storage.cfgRev() == asyncRevBefore + 1U);
    advance(800U);
    fw::CommandResult asyncRes{};
    CHECK(executor.poll(asyncTicket, asyncRes) == rtos::PollState::kDone);
    CHECK(asyncRes.status == fw::Result::kInvalidState);
    CHECK(asyncRes.detail == app::kCfgConflictDetail);
    advance(1200U);
    CHECK(s_f9pLastRateMeasMs == 200U);
    CHECK(getUserConfig(nvs)->rate == savedRate && getUserConfig(nvs)->ggaMinSats == savedMinSats);
    CHECK(s_context->data.ggaGateStatus.read().minSats == savedMinSats);
    CHECK(s_context->storage.cfgRev() == asyncRevBefore + 1U);
    // 同步路径（仅门控阈值，无接收机重配）：命令在 kIo 排队期间并发推进 cfg_rev 也须拦截。
    const uint32_t syncRevBefore = s_context->storage.cfgRev();
    rtos::Ticket syncTicket{};
    CHECK(fw::isOk(executor.post(makeCfgGroupCmd(2U, 0U, 12U, syncRevBefore),
                                 rtos::Caller::kConsole, syncTicket)));
    s_context->storage.cfgChanged(settings::CfgGroup::kNetLost, settings::Caller::kWeb);
    rtos::ExecutorTestAccess::drain(executor);
    fw::CommandResult syncRes{};
    CHECK(executor.poll(syncTicket, syncRes) == rtos::PollState::kDone);
    CHECK(syncRes.status == fw::Result::kInvalidState);
    CHECK(syncRes.detail == app::kCfgConflictDetail);
    CHECK(getUserConfig(nvs)->ggaMinSats == savedMinSats);
    CHECK(s_context->data.ggaGateStatus.read().minSats == savedMinSats);
    CHECK(s_context->storage.cfgRev() == syncRevBefore + 1U);
    CHECK(s_context->settings.domain("gnss.out.gga", domain) && domain.enumCount == 3U);
    CHECK(s_context->settings.get("gnss.out.gga", got) && got.textView() == "0.5");
    app::data::GnssOutConfig persistedOut{};
    const size_t nvsLen = readOutBlob(nvs, blob);
    CHECK(fw::isOk(app::data::GnssOutConfig::decode(std::span{blob}.first(nvsLen), persistedOut)));
    CHECK(persistedOut.period(kGga) == 500U);
    settings::Ticket badTicket{};
    CHECK(s_context->settings.set("gnss.out.gga", "0.5", settings::Caller::kWeb, badTicket) ==
          settings::Error::kBadValue);

    // 5. 频率变更失败回滚：5 Hz -> 1 Hz 时 CFG-RATE-MEAS=1000 已 ACK，但 GGA MSGOUT NAK 触发回滚，
    //    必须重发 CFG-RATE-MEAS=200 恢复旧频率且不触发星座重放。
    s_f9pNakGgaMsgout = true;
    const auto beforeRollback = s_context->storage.cfgRev();
    settings::Ticket rollbackTicket{};
    CHECK(s_context->settings.set("gnss.rate", "1", settings::Caller::kConsole, rollbackTicket) ==
          settings::Error::kOk);
    rtos::ExecutorTestAccess::drain(executor);
    advance(400U);
    CHECK(s_f9pLastRateMeasMs == 1000U); // 新频率已写入接收机
    // 等待 GGA NAK 重试耗尽进入回滚；放开 GGA NAK 让回滚重配顺利完成。
    advance(2500U);
    fw::CommandResult rbRes{};
    CHECK(s_context->settings.poll(rollbackTicket, rbRes) == settings::PollState::kDone);
    CHECK(!fw::isOk(rbRes.status));
    CHECK(rbRes.detail == app::kGnssApplyFailDetail);
    CHECK(s_context->storage.cfgRev() == beforeRollback);
    s_f9pNakGgaMsgout = false;
    advance(1200U);
    CHECK(s_f9pLastRateMeasMs == 200U); // 回滚已恢复旧 CFG-RATE-MEAS=200
    CHECK(getUserConfig(nvs)->rate == 5U);
    CHECK(s_f9pSatValsets == satBefore);

    // 写盘失败回滚新覆盖与模块周期，且旧 NVS 内容可冷启动。
    const auto oldOutRam = s_context->data.gnssOutCfg.read();
    nvs_shim_add_key_fail("cfg_v1", ESP_FAIL, 0U);
    CHECK(!fw::isOk(runSetting("gnss.out.gsv", "0", settings::Caller::kWeb, 1000U)));
    nvs_shim_clear_key_fail();
    advance(1200U);
    CHECK(s_context->data.gnssStatus.read().lastApply == app::GnssApply::kRestored);
    CHECK(s_f9pLastGsvEpochs == 4U && s_context->data.gnssOutCfg.read() == oldOutRam);
    CHECK(!oldOutRam.period(kGsv));

    verifyF9pOutputTimeoutRollback(executor, nvs);

    CHECK(fw::isOk(runSetting("gnss.out.nav-sat", "3", settings::Caller::kWeb, 1000U)));
    CHECK(s_f9pLastNavSatEpochs == 15U); // 5 Hz 时每 15 历元输出一帧。
    CHECK(fw::isOk(runSetting("gnss.out.nav-sat", "0", settings::Caller::kWeb, 1000U)));
    CHECK(s_f9pLastNavSatEpochs == 0U);

    rtos::ExecutorTestAccess::bind(executor, nullptr);
    s_context->ioExecutor = nullptr;
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    bootF9pModule(4U, nvs, demux, pipe, "HPG 1.32", std::nullopt, 5U, false);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_f9pLastGgaEpochs == 5U && s_f9pLastGsvEpochs == 4U);
    CHECK(s_context->data.gnssOutCfg.read().period(kGga) == 500U);
    CHECK(s_context->data.gnssOutCfg.read().period(gnss::kNavSatId) == 0U);
    CHECK(s_f9pLastNavSatEpochs == 0U); // 冷启动也发送关闭值。
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 7. HPG 1.12 NMEA 高精度 VALSET NAK 降级：非致命回退至 3 键基础配置，正常进入 kRunning。
    bootF9pModule(5U, nvs, demux, pipe, "HPG 1.12", std::nullopt, 1U, true);
    CHECK(s_f9pHighPrecNaks >= 1U);
    CHECK(s_f9pLastRateMeasMs == 1000U);
    CHECK(s_context->data.gnssStatus.read().state == gnss::State::kRunning);
    CHECK(s_context->data.gnssCaps.read().valid);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
}

/**
 * @brief MT1 RU2-02：非运行态（kReset 后 kPowerUp，型号已被 start() 清空）直接落盘路径：rate 单键保存，
 *        out 不被改写；rate 写失败时 RAM 与 NVS 都回到旧值。
 * @param nvs: 测试用 NVS 句柄。
 * @param demux: 分流器缓冲。
 * @param pipe: 管道缓冲。
 */
static void verifyNonRunningRateSave(nvs_handle_t nvs, std::span<uint8_t> demux,
                                     std::span<uint8_t> pipe)
{
    auto initOut = app::data::GnssOutConfig::defaults();
    CHECK(fw::isOk(initOut.set(gnss::outputMsgId(gnss::OutputMsg::kRmc), 500U))); // 500 ms
    std::array<uint8_t, app::data::GnssOutConfig::kBlobBytes> oldBlob{};
    size_t blobLen = 0U;
    CHECK(fw::isOk(initOut.encode(oldBlob, blobLen)));
    putUserConfig(nvs, userConfigFixture(initOut, 1U));
    CHECK(nvs_commit(nvs) == ESP_OK);
    bootF9pModule(7U, nvs, demux, pipe, "HPG 1.32", std::nullopt, 1U, false);

    CHECK(readOutBlob(nvs, oldBlob) == blobLen);
    // kReset 后控制器重新上电：state 为 kPowerUp（非运行、非瞬态），型号已清空。
    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kReset)).status));
    const auto st = s_context->data.gnssStatus.read().state;
    CHECK(st != gnss::State::kRunning && st != gnss::State::kMaintenance);
    const std::array<uint8_t, 1U> rate5{5U};
    std::array<uint8_t, app::data::GnssOutConfig::kBlobBytes> nowBlob{};

    nvs_shim_add_key_fail("cfg_v1", ESP_FAIL, 0U);
    CHECK(!fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kSetRate), rate5).status));
    nvs_shim_clear_key_fail();
    CHECK(getUserConfig(nvs)->rate == 1U);
    CHECK(readOutBlob(nvs, nowBlob) == blobLen);
    CHECK(nowBlob == oldBlob);
    CHECK(s_context->data.gnssRateHz.load(std::memory_order_acquire) == 1U);

    CHECK(fw::isOk(command(static_cast<uint8_t>(app::GnssVerb::kSetRate), rate5).status));
    CHECK(getUserConfig(nvs)->rate == 5U);
    CHECK(readOutBlob(nvs, nowBlob) == blobLen);
    CHECK(nowBlob == oldBlob); // 型号未知时不对齐 out，NVS out 保持不变
}

/** @brief F9P 端到端主机回归：覆盖 RU1-02/03/04/06/07/08（能力、强制 GPS 重放、稳定期、回滚、RTCM 帧边界与零溢出）。 */
void testGnssF9pEndToEnd()
{
    std::array<uint8_t, app::GnssModule::kDemuxBufBytes> demux{};
    std::array<uint8_t, app::RtcmPipe::kStorageBytes> pipe{};
    nvs_handle_t nvs = 0U;
    CHECK(nvs_open("gnss", NVS_READWRITE, &nvs) == ESP_OK);
    s_nvs = nvs;

    // 场景 1：HPG 1.12 预存旧 gps=0 blob -> 能力隐藏 GPS 与 SBAS，重放强制 GPS=1 且不发 SBAS 键
    const core::SatTrackConfig legacyBlob{
        .cutoffDeg = 12U, .gps = 0U, .glo = 1U, .bds = 1U, .gal = 1U, .sbas = 1U};
    const auto encodedLegacy = core::encodeSatTrackConfig(legacyBlob);
    CHECK(app::store::writeBlob(app::store::kPhoneSatCfgKey, encodedLegacy) == ESP_OK);
    bootF9pModule(0U, nvs, demux, pipe, "HPG 1.12", legacyBlob);
    const auto caps112 = s_context->data.gnssCaps.read();
    CHECK(caps112.valid && ((caps112.constMask & settings::const_bit::kGps) == 0U));
    CHECK((caps112.constMask & settings::const_bit::kSbas) == 0U);
    CHECK((caps112.constMask & (1U << 7U)) != 0U);
    CHECK(s_f9pSatValsets >= 1U);
    std::array<uint32_t, gnss::ublox::kMaxExtractedValsetKeys> replayKeys{};
    CHECK(gnss::ublox::extractValsetKeys(std::span{s_lastF9pSatValset}.first(s_lastF9pSatValsetLen),
                                         replayKeys) == 8U);
    CHECK(s_context->data.gnssSatTrack.read()->gps == 1U);
    CHECK(fw::isOk(s_context->gnss.stopBoot()));

    // 场景 2：HPG 1.32 暴露 SBAS，验证稳定期/连发/回滚/RTCM 帧边界/超时满载排空
    bootF9pModule(1U, nvs, demux, pipe, "HPG 1.32");
    CHECK(s_f9pLastNavSatEpochs == 1U);
    CHECK(s_context->data.gnssStatus.read().catalogPeriodMs[gnss::catalogSlot(gnss::kNavSatId)] ==
          1000U);
    // 最大合法帧：16 + 12 × 254 = 3064 B，适合 3072 B 环内的 3069 B 载荷。
    std::array<uint8_t, 3064U> navSat{0xB5U, 0x62U, 0x01U, 0x35U, 0xF0U, 0x0BU};
    navSat[10] = 1U;
    navSat[11] = 254U;
    uint8_t ckA = 0U;
    uint8_t ckB = 0U;
    for (const uint8_t byte : std::span{navSat}.subspan(2U, navSat.size() - 4U)) {
        gnss::ublox::stepFletcher(byte, ckA, ckB);
    }
    navSat[navSat.size() - 2U] = ckA;
    navSat.back() = ckB;
    verifyN5RawFrame(gnss::OutputMsg::kNavSat, navSat);
    verifyOversizeNavSat();
    const auto caps132 = s_context->data.gnssCaps.read();
    CHECK((caps132.constMask & settings::const_bit::kSbas) != 0U);
    rtos::Executor executor{};
    app::ExecutorControlStorage<4U> control{};
    std::array<StackType_t, 256U> stack{};
    const auto execId = app::id(app::ExecKind::kIo);
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::ModuleOps ops{};
    ops.onCommand = [](void *self, const fw::Command &cmd, fw::CommandResult &out) noexcept {
        static_cast<app::GnssModule *>(self)->onCommand(cmd, out);
    };
    const std::array modules{fw::Module{
        .name = "gnss", .id = target, .executor = execId, .self = &s_context->gnss, .ops = &ops}};
    CHECK(fw::isOk(executor.init({.name = "io", .id = execId, .priority = 9U}, modules,
                                 app::viewOf(control, stack))));
    s_context->ioExecutor = &executor;
    rtos::ExecutorTestAccess::bind(executor, &control.tcb);
    verifyF9pSettleBusyAndRollback(executor);
    verifyF9pRtcmFramingAndDrain(executor);
    verifyF9pControllerWriteRtcmSplitFrame(executor);
    verifyF9pSeqWriteFailClearsTracker(executor);
    rtos::ExecutorTestAccess::bind(executor, nullptr);
    s_context->ioExecutor = nullptr;
    CHECK(fw::isOk(s_context->gnss.stopBoot()));
    verifyF9pLegacyGps0FailedReplay(nvs, demux, pipe);
    verifyF9pRateOutputAndRollback(nvs, demux, pipe);
    verifyNonRunningRateSave(nvs, demux, pipe);
    s_f9pMode = false;
    nvs_close(nvs);
}

extern "C" void spp_server_pull_wake(void) {}
