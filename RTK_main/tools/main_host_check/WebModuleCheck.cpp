// 主机回归：编译真实 WebServer.cpp + WebModule.cpp，按 IDF v6.1 行为模拟 httpd/SoftAP，
// 覆盖 Revision A 全部项：WS post-handshake 握手、/favicon.ico 204、global_user_ctx 空释放、
// httpd_stop 失败保句柄、fd 复用代号隔离、ctrl 槽位预留、分片/超长关闭码、初始 config 先于请求 ack、
// TX 背压与队列重调、GNSS 超时取消背压、退出 GGA 门控持久化确认、空闲重启重连取消。
#include <algorithm>
#include <array>
#include <cassert>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <limits>
#include <openssl/evp.h>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "esp_err.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/private/pkcs5.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/freertos_debug.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#include "AppContext.hpp"
#include "CaFixtures.hpp"
#include "NvsStore.h"
#include "app/SettingsBackend.hpp"
#include "app/PowerRequests.hpp"
#include "board/BoardProfile.hpp"
#include "board/BoardStartup.hpp"
#include "board/Charger.hpp"
#include "driver/gpio.h"
#include "def/StorageDef.hpp"
#include "modules/ca/CaStore.hpp"
#include "modules/web/WebDiagnostics.hpp"
#include "modules/web/WebModule.hpp"
#include "modules/fence/FenceWire.hpp"
#include "modules/storage/StoreWriteGate.hpp"
#include "def/GnssSubDef.hpp"
#include "settings/Registry.hpp"
#include "rtos/EspStatus.hpp"
#include "web_proto/Writer.hpp"
#include "web_proto/JsonParser.hpp"
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
#include "esp_image_format.h"
#include "modules/ota/OtaRuntime.hpp"
#include "modules/web/WebOtaTransfer.hpp"
#endif

// 嵌入页面符号替身（与 CMake EMBED_FILES 一致）。
asm(".section .rodata\n"
    ".global _binary_index_html_gz_start\n"
    ".global _binary_index_html_gz_end\n"
    "_binary_index_html_gz_start:\n"
    ".ascii \"<gz-ui>\"\n"
    "_binary_index_html_gz_end:\n");

asm(".section .rodata\n"
    ".global _binary_login_html_gz_start\n"
    ".global _binary_login_html_gz_end\n"
    "_binary_login_html_gz_start:\n"
    ".ascii \"<gz-login>\"\n"
    "_binary_login_html_gz_end:\n");

void esp_fill_random(void *buffer, size_t size)
{
    static uint32_t ordinal = 0U;
    auto *out = static_cast<unsigned char *>(buffer);
    ++ordinal;
    for (size_t i = 0; i < size; ++i) {
        // 主机替身固定可复现；低 8 位用作测试随机数据。
        out[i] = static_cast<unsigned char>((ordinal + i) & 0xffU);
    }
}

void mbedtls_platform_zeroize(void *buffer, size_t size)
{
    OPENSSL_cleanse(buffer, size);
}

int mbedtls_pkcs5_pbkdf2_hmac_ext(mbedtls_md_type_t md, const unsigned char *password, size_t plen,
                                  const unsigned char *salt, size_t slen, unsigned iterations,
                                  uint32_t outlen, unsigned char *output)
{
    const auto limit = static_cast<unsigned>(std::numeric_limits<int>::max());
    assert(md == MBEDTLS_MD_SHA256 && plen <= limit && slen <= limit && iterations <= limit &&
           outlen <= limit);
    // 已校验各尺寸和迭代计数适合 OpenSSL 接口的 int。
    return PKCS5_PBKDF2_HMAC(reinterpret_cast<const char *>(password), static_cast<int>(plen), salt,
                             static_cast<int>(slen), static_cast<int>(iterations), EVP_sha256(),
                             static_cast<int>(outlen), output) == 1
               ? 0
               : -1;
}

namespace {

struct SentFrame {
    int fd = 0;
    httpd_ws_type_t type = HTTPD_WS_TYPE_TEXT;
    std::string payload{};
    bool async = false;
};

struct MockHttpdState {
    httpd_config_t config{};
    std::vector<httpd_uri_t> uris{};
    httpd_err_handler_func_t err404Handler = nullptr;
    httpd_err_handler_func_t err408Handler = nullptr;
    bool running = false;
    bool failStop = false;
    bool failQueueWorkOnce = false;
    int globalCtxFreeCalls = 0;
    int closeCalls = 0;
    int lruTouches = 0;
    int wifiStopCalls = 0;
    wifi_mode_t wifiMode = WIFI_MODE_NULL;
    uint8_t apChannel = 0U;
    size_t scanNext = 0U;
    int netifDestroyCalls = 0;
    int queueWorkCalls = 0;
    httpd_work_fn_t pendingWork = nullptr;
    void *pendingWorkArg = nullptr;

    // DHCP 选项 114 与有序调用序列捕获（F1 / F10）。
    bool dhcpsRunning = false;
    int dhcpsOptionCalls = 0;
    bool dhcpsOptionSetWhileStopped = false;
    const void *captivePortalUriPtr = nullptr;
    std::string captivePortalUri{};
    std::vector<std::string> callOrder{};

    // DNS 套接字替身状态与故障注入（F2 / F3 / F5）。
    int dnsSocketCalls = 0;
    int dnsCloseCalls = 0;
    bool dnsOpen = false;
    bool dnsNonBlock = false;
    uint16_t dnsBoundPort = 0U;
    bool failDnsSocket = false;
    bool failDnsFcntl = false;
    bool failDnsBind = false;
    bool failDnsCloseOnce = false;
    int failDnsRecvErrno = 0;
    std::vector<std::vector<uint8_t>> dnsRxQueue{};
    std::vector<std::vector<uint8_t>> dnsTxSent{};

    esp_event_handler_t wifiHandler = nullptr;
    void *wifiHandlerArg = nullptr;

    // 当前待读取的入站 WS 帧（供 handleWs 中的 httpd_ws_recv_frame 使用）。
    httpd_ws_frame_t nextRxMeta{};
    std::string nextRxPayload{};

    // HTTP 响应捕获。
    std::string lastRespStatus{};
    std::string lastRespType{};
    std::string lastRespLocation{};
    std::string lastRespCacheControl{};
    std::string lastRespEncoding{};
    std::string lastRespCookie{};
    std::vector<int> requestedClose{};
    std::string lastRespBody{};
    int lastRespErrCode = -1;

    // 发送帧记录（同步与异步）。
    std::vector<SentFrame> sent{};
    std::vector<int> liveWsFds{};
};

MockHttpdState s_httpd{};
// 扫描注入独立于 s_httpd：resetHarness() 会先重置后者再启动热点。
std::vector<wifi_ap_record_t> s_scanRecords{};
bool s_failScan = false;
constexpr auto kApHost = "192.168.10.12";
constexpr auto kDefaultLogin = R"({"user":"admin","pass":"12345678"})";
std::string s_fixtureCookie{};
std::string_view s_authBody{};
uint32_t s_nowMs = 1000U;
uint32_t s_apIpv4 = 0U;
constexpr uint32_t kPeerA = 0x020AA8C0U; // 192.168.10.2，网络序。
constexpr uint32_t kPeerB = 0x030AA8C0U; // 192.168.10.3，网络序。
uint32_t s_peerIpv4 = kPeerA;            // 0 表示 lwip_getpeername 失败。
bool s_powerKeyDriven = false;
std::string s_mockSn = "B5F2";
bool s_mockPairNext = false;
fw::Result s_mockStorageResult = fw::Result::kOk;
int s_storageCmdCalls = 0;

bool s_catchReboot = false;
std::jmp_buf s_rebootJmp{};
int s_rebootCalls = 0;
app::RadioMode s_lastRadioMode = app::RadioMode::kWifiConfig;
app::RadioReason s_lastRadioReason = app::RadioReason::kConsole;
bool s_lastWasRestart = false;

app::AppContext s_ctx{};
rtos::Executor s_ioExec{};
app::WebModule::Runtime s_webRuntime{};
std::array<app::web_cfg::WebFrame, app::WebModule::kTotalFrames> s_webFrames{};
std::string_view s_ca_body{};
/** @brief CA 上传的传输层故障注入：慢速、停顿、断线。 */
enum class CaWire { kNormal, kTrickle, kStall, kLost };
CaWire s_ca_wire = CaWire::kNormal;
size_t s_ca_total = 0; ///< 当前请求的正文总长，故障在首片之后注入。
constexpr int kCaSocket = 1002;
constexpr long kCaDefaultReceiveWaitMs = 5000L;
long s_ca_receive_wait_ms = kCaDefaultReceiveWaitMs;
uint32_t s_ca_trickle_step_ms = 4000U;
const char *s_ca_sha = nullptr;

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
struct MockOtaState {
    std::span<const char> body{};
    void (*onReceive)() = nullptr;
    int received = 0;
    size_t receiveChunkBytes = SIZE_MAX;
    uint32_t receiveStepMs = 0U;
    std::vector<app::ota::Progress> snapshots{};
    int aborted = 0;
    size_t written = 0U;
    const esp_partition_t *bootPartition = nullptr;
    bool otherReadable = true;
    esp_err_t setBootErr = ESP_OK;
    esp_ota_img_states_t otherState = ESP_OTA_IMG_VALID;
    esp_err_t otherStateErr = ESP_OK;
    bool backpressure = false;
    long receiveWaitS = 5L;
    std::string wireReply{};
};

MockOtaState s_ota{};
constexpr esp_partition_t kRunningSlot{.address = 0x10000U, .size = 0x1E0000U, .label = "app0"};
constexpr esp_partition_t kOtherSlot{.address = 0x1F0000U, .size = 0x1E0000U, .label = "app1"};
alignas(esp_app_desc_t) std::array<std::byte, app::web_ota::kBufferBytes + 1U> s_otaBuffer{};
#endif

/** @brief 为测试服务绑定正常启动提供的工作区。 */
void bindWebStorage()
{
    std::destroy_at(&s_webRuntime);
    std::construct_at(&s_webRuntime);
    s_ctx.web.bindRuntime(s_webRuntime);
    assert(fw::isOk(s_ctx.web.bindStorage(s_webFrames)));
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    const auto scratch = std::span{s_otaBuffer};
    assert(s_ctx.web.bindOtaStorage(scratch.last(app::web_ota::kBufferBytes)) ==
           fw::Status::kInvalidArg);
    assert(fw::isOk(s_ctx.web.bindOtaStorage(scratch.first(app::web_ota::kBufferBytes))));
#endif
}

const httpd_uri_t *findUri(std::string_view path)
{
    for (const auto &u : s_httpd.uris) {
        if (std::string_view{u.uri} == path) {
            return &u;
        }
    }
    return nullptr;
}

/** @brief 分派至注册处理器并捕获一次 HTTP 请求。 @param url: 路径和查询。
 * @param body: 正文。 @param cookie: 会话 Cookie。 @param host: 请求 Host。
 * @retval HTTPD 回调结果。 */
esp_err_t authHttp(const char *url, std::string_view body = {}, const char *cookie = nullptr,
                   const char *host = kApHost)
{
    const auto *route = findUri(std::string_view{url}.substr(0, std::string_view{url}.find('?')));
    assert(route != nullptr);
    httpd_req_t req{};
    req.method = route->method;
    req.handle = &s_httpd;
    req.user_ctx = route->user_ctx;
    req.uri = url;
    req.host = host;
    req.cookie = cookie;
    req.content_len = body.size();
    s_httpd.lastRespCookie.clear();
    s_httpd.lastRespLocation.clear();
    s_httpd.lastRespEncoding.clear();
    s_authBody = body;
    return route->handler(&req);
}

/** @brief 用实际登录路由取得 Cookie 请求头。 @param body: 登录正文。 @retval 新 Cookie。 */
std::string loginCookie(std::string_view body = kDefaultLogin)
{
    assert(authHttp("/auth/login", body) == ESP_OK);
    assert(s_httpd.lastRespStatus == "200 OK");
    const auto &header = s_httpd.lastRespCookie;
    assert(header.ends_with("; Path=/; HttpOnly; SameSite=Strict"));
    return header.substr(0, header.find(';'));
}

/** @brief 为已有测试提供认证请求上下文。 @param req: 请求。 @param route: 已注册路由。 */
void authenticateFixtureReq(httpd_req_t &req, const httpd_uri_t &route)
{
    req.handle = &s_httpd;
    req.user_ctx = route.user_ctx;
    req.host = kApHost;
    req.cookie = s_fixtureCookie.c_str();
}

void setWsFdLive(int fd, bool live)
{
    for (auto it = s_httpd.liveWsFds.begin(); it != s_httpd.liveWsFds.end(); ++it) {
        if (*it == fd) {
            if (!live) {
                s_httpd.liveWsFds.erase(it);
            }
            return;
        }
    }
    if (live) {
        s_httpd.liveWsFds.push_back(fd);
    }
}

void runPendingWork()
{
    while (s_httpd.pendingWork != nullptr) {
        httpd_work_fn_t fn = s_httpd.pendingWork;
        void *arg = s_httpd.pendingWorkArg;
        s_httpd.pendingWork = nullptr;
        s_httpd.pendingWorkArg = nullptr;
        fn(arg);
    }
}

// 严格按 ESP-IDF v6.1 httpd_uri.c:339-366 行为模拟 WS 握手：只调 ws_post_handshake_cb，不调 handler。
esp_err_t simulateIdfV61WsHandshake(int fd, const char *cookie = s_fixtureCookie.c_str())
{
    const auto *ws = findUri("/ws");
    assert(ws != nullptr && ws->is_websocket);
    httpd_req_t req{};
    req.handle = &s_httpd;
    req.host = kApHost;
    req.cookie = cookie;
    req.method = HTTP_GET;
    req.uri = "/ws";
    req.user_ctx = ws->user_ctx;
    req.sockfd = fd;
    setWsFdLive(fd, true);
    assert(ws->ws_post_handshake_cb != nullptr);
    const esp_err_t err = ws->ws_post_handshake_cb(&req);
    if (err != ESP_OK) {
        setWsFdLive(fd, false);
    }
    return err;
}

esp_err_t simulateWsFrame(int fd, httpd_ws_type_t type, bool finalFlag, std::string_view payload,
                          size_t declaredLen = SIZE_MAX)
{
    const auto *ws = findUri("/ws");
    assert(ws != nullptr);
    s_httpd.nextRxMeta = httpd_ws_frame_t{
        .final = finalFlag,
        .fragmented = !finalFlag,
        .type = type,
        .payload = nullptr,
        .len = (declaredLen == SIZE_MAX) ? payload.size() : declaredLen,
    };
    s_httpd.nextRxPayload.assign(payload.data(), payload.size());
    httpd_req_t req{};
    req.handle = &s_httpd;
    req.method = HTTP_GET;
    req.uri = "/ws";
    req.user_ctx = ws->user_ctx;
    req.sockfd = fd;
    return ws->handler(&req);
}

void simulateWsClose(int fd)
{
    setWsFdLive(fd, false);
    assert(s_httpd.config.close_fn != nullptr);
    s_httpd.config.close_fn(&s_httpd, fd);
}

void simulateWifiEvent(int32_t eventId)
{
    assert(s_httpd.wifiHandler != nullptr);
    s_httpd.wifiHandler(s_httpd.wifiHandlerArg, WIFI_EVENT, eventId, nullptr);
}

/** @brief 启动 Web 测试服务，可单独选择安全默认及认证状态。 @param safeDefaults: 安全默认。
 * @param nvsReady: 用户分区可用。 @param login: 是否为既有测试登录。 */
void resetHarness(bool safeDefaults = false, bool nvsReady = true, bool login = true,
                  bool newerLayout = false)
{
    app::power::s_power_requests.releaseAction();
    s_httpd = MockHttpdState{};
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    s_ota = {};
    app::ota::clearOtherSlotDirty();
    s_ctx.bootPhase.store(app::BootPhase::kRunning, std::memory_order_relaxed);
#endif
    s_nowMs = 1000U;
    s_apIpv4 = 0U;
    s_peerIpv4 = kPeerA;
    s_mockSn = "B5F2";
    s_mockPairNext = false;
    s_mockStorageResult = fw::Result::kOk;
    s_storageCmdCalls = 0;
    s_rebootCalls = 0;
    s_lastWasRestart = false;
    s_catchReboot = false;

    s_ctx.radioMode = app::RadioMode::kWifiConfig;
    s_ctx.bootConfig.safeDefaults = safeDefaults;
    s_ctx.bootConfig.userNvsReady = nvsReady;
    s_ctx.bootConfig.newerLayout = newerLayout;
    app::store::reopenWrites();
    s_ctx.boardProfile = app::board::byId(app::board::BoardId::kP2V141);
    s_ctx.data.init();
    s_ctx.data.netConfig.write({});
    s_ctx.data.netStatus.write({});
    s_ctx.data.ntripConfig.write({});
    app::SystemStatus sys{};
    std::snprintf(sys.sn.data(), sys.sn.size(), "%s", "B5F2");
    std::snprintf(sys.deviceName.data(), sys.deviceName.size(), "%s", "P2-B5F2");
    sys.freeHeap = 80000U;
    sys.minFreeHeap = 75000U;
    s_ctx.data.systemStatus.write(sys);
    s_ctx.data.gnssRateHz.store(1U, std::memory_order_release);
    s_ctx.ioExecutor = &s_ioExec;
    app::bindSettings(s_ctx);
    s_ctx.web.bindContext(s_ctx);
    bindWebStorage();
    assert(fw::isOk(s_ctx.web.init()));
    assert(s_ctx.data.wifiReady.load(std::memory_order_acquire));
    const auto ap = s_ctx.data.wifiAp.read();
    assert(ap.ssid == sys.deviceName);
    const auto [first, second, third, fourth] = ap.ipv4;
    esp_ip4_addr_t expected{};
    esp_netif_set_ip4_addr(&expected, first, second, third, fourth);
    assert(expected.addr != 0U && expected.addr == s_apIpv4);
    s_fixtureCookie = login ? loginCookie() : "";
    s_httpd.lastRespStatus.clear();
    s_httpd.lastRespType.clear();
    s_httpd.lastRespCacheControl.clear();
    s_httpd.lastRespCookie.clear();
    s_httpd.lastRespBody.clear();
}

} // namespace

namespace {
StaticTask_t s_diagTask{};
StaticTask_t s_fenceTask{};
bool s_runFence = false;
std::array<StackType_t, 4096U> s_diagStack{};
bool s_diagSchedulerSuspended = false;
constexpr size_t kMaxDiagNumber = 2147483647U;
bool s_diagMaxHeapValues = false;
} // namespace

/** @brief 模拟内部空闲堆。 @param caps: 请求的能力掩码。 @retval 固定测试值。 */
size_t heap_caps_get_free_size(uint32_t caps)
{
    assert(caps == MALLOC_CAP_INTERNAL);
    return 79000U;
}

/** @brief 模拟内部空闲堆最低值。 @param caps: 请求的能力掩码。 @retval 固定测试值。 */
size_t heap_caps_get_minimum_free_size(uint32_t caps)
{
    assert(caps == MALLOC_CAP_INTERNAL);
    return 50000U;
}

/** @brief 模拟 8 位堆最大空闲块。 @param caps: 请求的能力掩码。 @retval 固定测试值。 */
size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    assert(caps == MALLOC_CAP_8BIT);
    return 32768U;
}

/** @brief 模拟两种能力堆的快照。 @param info: 统计输出。 @param caps: 请求的能力掩码。 */
void heap_caps_get_info(multi_heap_info_t *info, uint32_t caps)
{
    assert(caps == MALLOC_CAP_8BIT || caps == MALLOC_CAP_INTERNAL);
    if (s_diagMaxHeapValues) {
        *info = {kMaxDiagNumber, kMaxDiagNumber, kMaxDiagNumber, kMaxDiagNumber,
                 kMaxDiagNumber, kMaxDiagNumber, kMaxDiagNumber};
        return;
    }
    *info = {.total_free_bytes = caps == MALLOC_CAP_8BIT ? 80000U : 79000U,
             .total_allocated_bytes = 130000U,
             .largest_free_block = 32768U,
             .minimum_free_bytes = 50000U,
             .allocated_blocks = 10U,
             .free_blocks = 2U,
             .total_blocks = 12U};
}

/** @brief 模拟任务统计。 @retval 两个任务，仅 link 在诊断固定表中。 */
UBaseType_t uxTaskGetNumberOfTasks()
{
    return 2U;
}

/** @brief 查找 link 任务。 @param name: 任务名。 @retval link 句柄或空。 */
TaskHandle_t xTaskGetHandle(const char *name)
{
    return std::string_view{name} == "link" ? &s_diagTask : nullptr;
}

/** @brief 返回模拟栈低地址。 @param task: link 句柄。 @retval 栈低地址。 */
StackType_t *xTaskGetStackStart(TaskHandle_t task)
{
    assert(task == &s_diagTask && s_diagSchedulerSuspended);
    return s_diagStack.data();
}

/** @brief 标记快照期间暂停调度。 */
void vTaskSuspendAll()
{
    assert(!s_diagSchedulerSuspended);
    s_diagSchedulerSuspended = true;
}

/** @brief 恢复调度。 @retval pdFALSE 无需切换任务。 */
BaseType_t xTaskResumeAll()
{
    assert(s_diagSchedulerSuspended);
    s_diagSchedulerSuspended = false;
    return pdFALSE;
}

/** @brief 模拟任务快照。 @param task: link 句柄。 @param snapshot: 快照输出。 @retval pdTRUE 成功。 */
BaseType_t vTaskGetSnapshot(TaskHandle_t task, TaskSnapshot_t *snapshot)
{
    assert(task == &s_diagTask && s_diagSchedulerSuspended);
    snapshot->pxEndOfStack = &s_diagStack.back();
    return pdTRUE;
}

// ---- ESP-IDF C 桩实现 ----
extern "C" {

/** @brief 模拟 link 历史最小余栈。 @param task: link 句柄。 @retval 固定余栈字节数。 */
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    assert(task == &s_diagTask && s_diagSchedulerSuspended);
    return 2048U;
}

esp_event_base_t const WIFI_EVENT = "WIFI_EVENT";
static int s_dummyNetif = 0;

const char *esp_err_to_name(esp_err_t err)
{
    return (err == ESP_OK) ? "ESP_OK" : "ESP_FAIL";
}

int64_t esp_timer_get_time(void)
{
    return static_cast<int64_t>(s_nowMs) * 1000LL;
}

/** @brief 提供围栏集成测试的 kLink 所有者。 @retval 模拟任务句柄或空。 */
TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return s_runFence ? &s_fenceTask : nullptr;
}

/** @brief 以主机替身访问围栏 NVS。 @param partition: 分区。 @param name: 命名空间。 @param mode: 模式。 @param out: 句柄。 @retval NVS 状态。 */
esp_err_t nvs_open_from_partition(const char *partition, const char *name, nvs_open_mode_t mode,
                                  nvs_handle_t *out)
{
    assert(std::string_view(partition) == NVS_STORE_CFG_PARTITION);
    assert(std::string_view(name) == NVS_STORE_FENCE_NAMESPACE);
    return nvs_open(name, mode, out);
}

esp_reset_reason_t esp_reset_reason(void)
{
    return ESP_RST_POWERON;
}

void esp_restart(void)
{
    ++s_rebootCalls;
    s_lastWasRestart = true;
    if (s_catchReboot) {
        std::longjmp(s_rebootJmp, 1);
    }
    std::abort();
}

esp_err_t esp_netif_init(void)
{
    return ESP_OK;
}
esp_netif_t *esp_netif_create_default_wifi_ap(void)
{
    return reinterpret_cast<esp_netif_t *>(&s_dummyNetif);
}
void esp_netif_destroy_default_wifi(void * /*esp_netif*/)
{
    ++s_httpd.netifDestroyCalls;
}
/**
 * @brief 模拟停止 DHCP 服务并记录有序调用点
 * @param esp_netif: 网络接口句柄（未使用）
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t esp_netif_dhcps_stop(esp_netif_t * /*esp_netif*/)
{
    s_httpd.dhcpsRunning = false;
    s_httpd.callOrder.emplace_back("dhcps_stop");
    return ESP_OK;
}

/**
 * @brief 模拟设置 SoftAP 静态 IP
 * @param esp_netif: 网络接口句柄（未使用）
 * @param info: 暂存测试用配置地址。
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t esp_netif_set_ip_info(esp_netif_t * /*esp_netif*/, const esp_netif_ip_info_t *info)
{
    s_apIpv4 = info->ip.addr;
    return ESP_OK;
}

/**
 * @brief 模拟设置 DHCP 选项并记录选项 114 指针、内容与调用顺序
 * @param esp_netif: 网络接口句柄（未使用）
 * @param opt_op: 操作类型
 * @param opt_id: 选项编号
 * @param opt_val: 选项值指针
 * @param opt_len: 选项长度
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t esp_netif_dhcps_option(esp_netif_t * /*esp_netif*/, esp_netif_dhcp_option_mode_t opt_op,
                                 esp_netif_dhcp_option_id_t opt_id, void *opt_val, uint32_t opt_len)
{
    ++s_httpd.dhcpsOptionCalls;
    if ((opt_op == ESP_NETIF_OP_SET) && (opt_id == ESP_NETIF_CAPTIVEPORTAL_URI) &&
        (opt_val != nullptr)) {
        s_httpd.dhcpsOptionSetWhileStopped = !s_httpd.dhcpsRunning;
        s_httpd.captivePortalUriPtr = opt_val;
        s_httpd.captivePortalUri.assign(static_cast<const char *>(opt_val), opt_len);
        s_httpd.callOrder.emplace_back("dhcps_option_114");
    }
    return ESP_OK;
}

/**
 * @brief 模拟启动 DHCP 服务并记录有序调用点
 * @param esp_netif: 网络接口句柄（未使用）
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t esp_netif_dhcps_start(esp_netif_t * /*esp_netif*/)
{
    s_httpd.dhcpsRunning = true;
    s_httpd.callOrder.emplace_back("dhcps_start");
    return ESP_OK;
}

esp_err_t esp_event_loop_create_default(void)
{
    return ESP_OK;
}
esp_err_t esp_event_handler_instance_register(esp_event_base_t /*base*/, int32_t /*id*/,
                                              esp_event_handler_t handler, void *arg,
                                              esp_event_handler_instance_t *instance)
{
    s_httpd.wifiHandler = handler;
    s_httpd.wifiHandlerArg = arg;
    *instance = reinterpret_cast<esp_event_handler_instance_t>(0x1);
    return ESP_OK;
}
esp_err_t esp_event_handler_instance_unregister(esp_event_base_t /*base*/, int32_t /*id*/,
                                                esp_event_handler_instance_t /*instance*/)
{
    s_httpd.wifiHandler = nullptr;
    return ESP_OK;
}

esp_err_t esp_wifi_init(const wifi_init_config_t * /*config*/)
{
    return ESP_OK;
}
esp_err_t esp_wifi_deinit(void)
{
    return ESP_OK;
}
esp_err_t esp_wifi_set_storage(wifi_storage_t /*storage*/)
{
    return ESP_OK;
}
esp_err_t esp_wifi_set_mode(wifi_mode_t mode)
{
    s_httpd.wifiMode = mode;
    return ESP_OK;
}
esp_err_t esp_wifi_set_config(wifi_interface_t /*ifx*/, wifi_config_t *conf)
{
    s_httpd.apChannel = conf->ap.channel;
    return ESP_OK;
}
/**
 * @brief 模拟启动 Wi-Fi SoftAP 发射并记录启动顺序
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t esp_wifi_start(void)
{
    s_httpd.callOrder.emplace_back(s_httpd.wifiMode == WIFI_MODE_AP ? "wifi_start"
                                                                    : "scan_radio_start");
    return ESP_OK;
}
esp_err_t esp_wifi_stop(void)
{
    // 只统计热点停机；选信道扫描结束时的停机单独记录顺序。
    if (s_httpd.wifiMode == WIFI_MODE_STA) {
        s_httpd.callOrder.emplace_back("scan_radio_stop");
        return ESP_OK;
    }
    ++s_httpd.wifiStopCalls;
    return ESP_OK;
}
/**
 * @brief 模拟阻塞扫描
 * @param config: 扫描配置，须只含 1..11 信道
 * @param block: 须为 true
 * @retval ESP_OK 扫描完成
 * @retval ESP_FAIL 注入的扫描失败
 * @note 主机测试桩。
 */
esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *config, bool block)
{
    assert(block && (s_httpd.wifiMode == WIFI_MODE_STA));
    assert(config->channel_bitmap.ghz_2_channels == 0x0FFEU);
    s_httpd.scanNext = 0U;
    return s_failScan ? ESP_FAIL : ESP_OK;
}
/**
 * @brief 逐条返回注入的扫描结果
 * @param[out] record: 热点记录
 * @retval ESP_OK 已取出一条
 * @retval ESP_FAIL 没有更多记录
 * @note 主机测试桩。
 */
esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t *record)
{
    if (s_httpd.scanNext >= s_scanRecords.size()) {
        return ESP_FAIL;
    }
    *record = s_scanRecords[s_httpd.scanNext++];
    return ESP_OK;
}

/**
 * @brief 模拟启动 httpd 并记录调用顺序
 * @param[out] handle: 返回替身句柄
 * @param config: httpd 配置
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_start(httpd_handle_t *handle, const httpd_config_t *config)
{
    s_httpd.config = *config;
    s_httpd.running = true;
    s_httpd.callOrder.emplace_back("httpd_start");
    *handle = &s_httpd;
    return ESP_OK;
}

esp_err_t httpd_stop(httpd_handle_t /*handle*/)
{
    if (s_httpd.failStop) {
        return ESP_FAIL;
    }
    s_httpd.running = false;
    s_httpd.uris.clear();
    s_httpd.err404Handler = nullptr;
    s_httpd.err408Handler = nullptr;
    // 严格复现 IDF v6.1 httpd_main.c:612-618：global_user_ctx_free_fn 为空则断言失败（真实硬件会 free 静态对象）。
    if (s_httpd.config.global_user_ctx != nullptr) {
        assert(s_httpd.config.global_user_ctx_free_fn != nullptr);
        s_httpd.config.global_user_ctx_free_fn(s_httpd.config.global_user_ctx);
        ++s_httpd.globalCtxFreeCalls;
        s_httpd.config.global_user_ctx = nullptr;
    }
    return ESP_OK;
}

/**
 * @brief 模拟注册 URI 处理器并断言未超出 max_uri_handlers
 * @param handle: httpd 句柄（未使用）
 * @param uri_handler: 待注册的 URI 配置
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_register_uri_handler(httpd_handle_t /*handle*/, const httpd_uri_t *uri_handler)
{
    assert(s_httpd.uris.size() < s_httpd.config.max_uri_handlers);
    s_httpd.uris.push_back(*uri_handler);
    s_httpd.callOrder.emplace_back("httpd_register_uri");
    return ESP_OK;
}

/**
 * @brief 模拟注册 HTTP 错误处理器
 * @param handle: httpd 句柄（未使用）
 * @param error: HTTP 错误码
 * @param handler_fn: 处理回调
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_register_err_handler(httpd_handle_t /*handle*/, httpd_err_code_t error,
                                     httpd_err_handler_func_t handler_fn)
{
    if (error == HTTPD_404_NOT_FOUND) {
        s_httpd.err404Handler = handler_fn;
        s_httpd.callOrder.emplace_back("httpd_register_err");
    } else if (error == HTTPD_408_REQ_TIMEOUT) {
        s_httpd.err408Handler = handler_fn;
    }
    return ESP_OK;
}

/**
 * @brief 返回 httpd 全局上下文指针
 * @param handle: httpd 句柄（未使用）
 * @retval 全局上下文指针
 * @note 主机测试桩。
 */
void *httpd_get_global_user_ctx(httpd_handle_t /*handle*/)
{
    return s_httpd.config.global_user_ctx;
}

/**
 * @brief 取得请求对应的套接字描述符
 * @param r: HTTP 请求对象
 * @retval 套接字描述符
 * @note 主机测试桩。
 */
int httpd_req_to_sockfd(httpd_req_t *r)
{
    return r->sockfd;
}

/** @brief 模拟 HTTP 正文分片。 @param r: 请求。 @param buf: 输出。 @param len: 上限。
 * @retval 接收字节数或错误。 */
int httpd_req_recv(httpd_req_t *r, char *buf, size_t len)
{
    if (std::string_view{r->uri}.starts_with("/auth/")) {
        const auto part = s_authBody.substr(0U, std::min(len, size_t{17U}));
        std::ranges::copy(part, buf);
        s_authBody.remove_prefix(part.size());
        // 替身每次读取至多 17 B。
        return static_cast<int>(part.size());
    }
    if (std::string_view{r->uri}.starts_with("/ca?")) {
        if (s_ca_wire == CaWire::kStall && s_ca_body.size() < s_ca_total) {
            s_nowMs += static_cast<uint32_t>(s_ca_receive_wait_ms);
            return HTTPD_SOCK_ERR_TIMEOUT;
        }
        if (s_ca_wire == CaWire::kLost && s_ca_body.size() < s_ca_total) {
            return -1 /* HTTPD_SOCK_ERR_FAIL */;
        }
        if (s_ca_wire == CaWire::kTrickle) {
            const auto wait = static_cast<uint32_t>(s_ca_receive_wait_ms);
            if (s_ca_trickle_step_ms >= wait) {
                s_nowMs += wait;
                return HTTPD_SOCK_ERR_TIMEOUT;
            }
            s_nowMs += s_ca_trickle_step_ms;
            len = 1U;
        }
        const auto part = s_ca_body.substr(0, std::min(len, size_t{97}));
        std::ranges::copy(part, buf);
        s_ca_body.remove_prefix(part.size());
        return static_cast<int>(part.size());
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    ++s_ota.received;
    if (s_ota.body.empty() && s_ota.onReceive != nullptr) {
        const auto event = std::exchange(s_ota.onReceive, nullptr);
        event();
        s_nowMs += static_cast<uint32_t>(s_ota.receiveWaitS * 1000L);
        return HTTPD_SOCK_ERR_TIMEOUT;
    }
    s_nowMs += s_ota.receiveStepMs;
    const auto part = s_ota.body.first(std::min({len, s_ota.body.size(), s_ota.receiveChunkBytes}));
    if (!part.empty()) {
        std::ranges::copy(part, buf);
    }
    s_ota.body = s_ota.body.subspan(part.size());
    return static_cast<int>(part.size());
#else
    return HTTPD_SOCK_ERR_TIMEOUT;
#endif
}

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
/** @brief 提供测试运行镜像描述符。 @retval 静态描述符。 */
const esp_app_desc_t *esp_app_get_description()
{
    static constexpr esp_app_desc_t kDescription{
        .magic_word = ESP_APP_DESC_MAGIC_WORD,
        .unused_prefix = {},
        .version = "host-test",
        .project_name = "rtk_main",
        .unused_mid = {},
        .app_elf_sha256 = {0x12, 0x34, 0xAB, 0xCD},
        .unused_suffix = {},
    };
    return &kDescription;
}

/** @brief 返回测试运行槽。 @retval 第一槽。 */
const esp_partition_t *esp_ota_get_running_partition()
{
    return &kRunningSlot;
}

/** @brief 返回更新槽。 @retval 第二槽。 */
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *)
{
    return &kOtherSlot;
}

/** @brief 模拟运行槽与另一槽状态。 @param part: 查询分区。 @param state: 输出状态。 @retval ESP_OK 已返回，或返回注入错误。 */
esp_err_t esp_ota_get_state_partition(const esp_partition_t *part, esp_ota_img_states_t *state)
{
    if (part == &kOtherSlot) {
        if (s_ota.otherStateErr != ESP_OK) {
            return s_ota.otherStateErr;
        }
        *state = s_ota.otherState;
        return ESP_OK;
    }
    *state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}

/** @brief 模拟另一槽描述符。 @param desc: 输出描述符。 @retval ESP_OK 已读取。 @retval ESP_ERR_NOT_FOUND 模拟无镜像。 */
esp_err_t esp_ota_get_partition_description(const esp_partition_t *, esp_app_desc_t *desc)
{
    if (!s_ota.otherReadable) {
        return ESP_ERR_NOT_FOUND;
    }
    *desc = *esp_app_get_description();
    std::memcpy(desc->version, "6.0", sizeof("6.0"));
    desc->app_elf_sha256[0] = 0x56U;
    return ESP_OK;
}

/** @brief 验证 OTA 以顺序写入模式开启。 @param partition: 写入槽。 @param size: 开启模式。 @param handle: 输出测试句柄。 @retval ESP_OK 已开启。 */
esp_err_t esp_ota_begin(const esp_partition_t *partition, size_t size, esp_ota_handle_t *handle)
{
    assert(partition == &kOtherSlot && size == OTA_WITH_SEQUENTIAL_WRITES);
    *handle = 1U;
    return ESP_OK;
}

/** @brief 记录写入字节数。 @param handle: 测试句柄。 @param size: 数据量。 @retval ESP_OK 已写入。 */
esp_err_t esp_ota_write(esp_ota_handle_t handle, const void *, size_t size)
{
    assert(handle == 1U);
    s_ota.written += size;
    return ESP_OK;
}

/** @brief 模拟写入结束。 @param handle: 测试句柄。 @retval ESP_OK 校验通过。 */
esp_err_t esp_ota_end(esp_ota_handle_t handle)
{
    assert(handle == 1U);
    return ESP_OK;
}

/** @brief 记录失败清理。 @param handle: 测试句柄。 @retval ESP_OK 已释放。 @retval ESP_ERR_NOT_FOUND 尚未创建。 */
esp_err_t esp_ota_abort(esp_ota_handle_t handle)
{
    ++s_ota.aborted;
    return handle == 0U ? ESP_ERR_NOT_FOUND : ESP_OK;
}

/** @brief 记下提交的启动槽。 @param partition: 新启动槽。 @retval ESP_OK 已提交。 */
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *partition)
{
    if (s_ota.setBootErr == ESP_OK) {
        s_ota.bootPartition = partition;
    }
    return s_ota.setBootErr;
}

/** @brief 模拟实际镜像长度。 @param pos: 声明范围。 @param image: 输出镜像长度。 @retval ESP_OK 读取成功。 */
esp_err_t esp_image_get_metadata(const esp_partition_pos_t *pos, esp_image_metadata_t *image)
{
    assert(pos->size == s_ota.written);
    image->image_len = pos->size;
    return ESP_OK;
}
#endif

/** @brief 取得 HTTP 头替身中的字段。 @param r: HTTP 请求。 @param field: 字段名。 @retval 字段值，缺失时为空指针。 */
[[nodiscard]] static const char *requestHeader(const httpd_req_t &r, std::string_view field)
{
    if (field == "Host") {
        return r.host;
    }
    if (field == "Cookie") {
        return r.cookie;
    }
    if (field == "Content-Length") {
        return r.content_length;
    }
    if (field == "X-Ca-Sha256") {
        return s_ca_sha;
    }
    return field == "Content-Type" ? r.content_type : nullptr;
}

/**
 * @brief 读取请求头字段长度
 * @param r: HTTP 请求对象
 * @param field: 请求头字段名
 * @retval 字段值字节长度；未找到返回 0
 * @note 主机测试桩。
 */
size_t httpd_req_get_hdr_value_len(httpd_req_t *r, const char *field)
{
    if ((r == nullptr) || (field == nullptr)) {
        return 0U;
    }
    const char *value = requestHeader(*r, field);
    return value != nullptr ? std::strlen(value) : 0U;
}

/**
 * @brief 读取请求头字段值字符串
 * @param r: HTTP 请求对象
 * @param field: 请求头字段名
 * @param[out] val: 输出缓冲
 * @param val_size: 输出缓冲容量
 * @retval ESP_OK 读取成功
 * @retval ESP_ERR_NOT_FOUND 字段不存在
 * @retval ESP_ERR_INVALID_ARG 参数非法
 * @retval ESP_FAIL 缓冲不足发生截断
 * @note 主机测试桩。
 */
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *r, const char *field, char *val, size_t val_size)
{
    if ((r == nullptr) || (field == nullptr) || (val == nullptr) || (val_size == 0U)) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *value = requestHeader(*r, field);
    if (value == nullptr) {
        return ESP_ERR_NOT_FOUND;
    }
    const size_t len = std::strlen(value);
    const size_t copied = std::min(len, val_size - 1U);
    std::memcpy(val, value, copied);
    val[copied] = '\0';
    // 模拟 IDF 6.1 的边界行为，len == val_size 时截断但仍报成功。
    return len > val_size ? ESP_FAIL : ESP_OK;
}

/**
 * @brief 记录 HTTP 响应状态行
 * @param r: HTTP 请求对象（未使用）
 * @param status: 状态字符串
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_resp_set_status(httpd_req_t * /*r*/, const char *status)
{
    s_httpd.lastRespStatus = status;
    return ESP_OK;
}

/**
 * @brief 记录 HTTP 响应 Content-Type
 * @param r: HTTP 请求对象（未使用）
 * @param type: MIME 类型字符串
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_resp_set_type(httpd_req_t * /*r*/, const char *type)
{
    s_httpd.lastRespType = type;
    return ESP_OK;
}

/**
 * @brief 记录 HTTP 响应扩展头（Location / Cache-Control）
 * @param r: HTTP 请求对象（未使用）
 * @param field: 头字段名
 * @param value: 头字段值
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_resp_set_hdr(httpd_req_t * /*r*/, const char *field, const char *value)
{
    if ((field != nullptr) && (value != nullptr)) {
        if (std::strcmp(field, "Location") == 0) {
            s_httpd.lastRespLocation = value;
        } else if (std::strcmp(field, "Cache-Control") == 0) {
            s_httpd.lastRespCacheControl = value;
        } else if (std::strcmp(field, "Set-Cookie") == 0) {
            s_httpd.lastRespCookie = value;
        } else if (std::strcmp(field, "Content-Encoding") == 0) {
            s_httpd.lastRespEncoding = value;
        }
    }
    return ESP_OK;
}

/**
 * @brief 记录 HTTP 响应体
 * @param r: HTTP 请求对象（未使用）
 * @param buf: 响应体指针
 * @param buf_len: 响应体长度
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_resp_send(httpd_req_t * /*r*/, const char *buf, ssize_t buf_len)
{
    if ((buf != nullptr) && (buf_len > 0)) {
        s_httpd.lastRespBody.assign(buf, static_cast<size_t>(buf_len));
    } else {
        s_httpd.lastRespBody.clear();
    }
    return ESP_OK;
}

/**
 * @brief 记录 HTTP 错误响应码与消息
 * @param req: HTTP 请求对象（未使用）
 * @param error: HTTP 错误码
 * @param msg: 错误文本
 * @retval ESP_OK 始终成功
 * @note 主机测试桩。
 */
esp_err_t httpd_resp_send_err(httpd_req_t * /*req*/, httpd_err_code_t error, const char *msg)
{
    s_httpd.lastRespErrCode = static_cast<int>(error);
    s_httpd.lastRespBody = (msg != nullptr) ? msg : "";
    return ESP_OK;
}

/**
 * @brief 模拟创建 lwIP UDP 套接字（支持故障注入）
 * @param domain: 地址族（未使用）
 * @param type: 套接字类型（未使用）
 * @param protocol: 协议号（未使用）
 * @retval 42 创建成功
 * @retval -1 注入失败（errno=ENOMEM）
 * @note 主机测试桩。
 */
int lwip_socket(int /*domain*/, int /*type*/, int /*protocol*/)
{
    ++s_httpd.dnsSocketCalls;
    if (s_httpd.failDnsSocket) {
        errno = ENOMEM;
        return -1;
    }
    s_httpd.dnsOpen = true;
    return 42;
}

/** @brief 返回可配置的 HTTP 对端地址。 @param s: 套接字（未使用）。 @param name: 输出地址。
 * @param namelen: 输入容量与输出长度。 @retval 0 成功，-1 模拟失败。 @note 主机测试桩。 */
int lwip_getpeername(int /*s*/, sockaddr *name, socklen_t *namelen)
{
    if (s_peerIpv4 == 0U) {
        return -1;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = s_peerIpv4;
    assert(*namelen >= sizeof(addr));
    std::memcpy(name, &addr, sizeof(addr));
    *namelen = sizeof(addr);
    return 0;
}

/**
 * @brief 模拟设置 lwIP 套接字选项
 * @param s: 套接字描述符
 * @param level: 选项层级（未使用）
 * @param optname: 选项名（未使用）
 * @param optval: 选项值（未使用）
 * @param optlen: 选项长度（未使用）
 * @retval 0 始终成功
 * @note 主机测试桩。
 */
int lwip_setsockopt(int s, int /*level*/, int optname, const void *optval, socklen_t optlen)
{
    if (s == kCaSocket && optname == SO_RCVTIMEO) {
        assert(optlen == sizeof(timeval));
        const auto &wait = *static_cast<const timeval *>(optval);
        s_ca_receive_wait_ms = wait.tv_sec * 1000L + wait.tv_usec / 1000L;
        return 0;
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    if (optname == SO_RCVTIMEO) {
        assert(optlen == sizeof(timeval));
        s_ota.receiveWaitS = static_cast<const timeval *>(optval)->tv_sec;
    }
#endif
    return 0;
}

/** @brief 返回模拟的接收等待选项。 @param s: 套接字描述符。 @param optname: 选项名。
 * @param optval: 输出值。 @param optlen: 输出容量。 @retval 0 已读取。 */
int lwip_getsockopt(int s, int, int optname, void *optval, socklen_t *optlen)
{
    assert(optname == SO_RCVTIMEO && *optlen == sizeof(timeval));
    if (s == kCaSocket) {
        *static_cast<timeval *>(optval) = {.tv_sec = s_ca_receive_wait_ms / 1000L,
                                           .tv_usec = (s_ca_receive_wait_ms % 1000L) * 1000L};
        return 0;
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    *static_cast<timeval *>(optval) = {.tv_sec = s_ota.receiveWaitS, .tv_usec = 0};
    return 0;
#else
    return -1;
#endif
}

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
/** @brief 记录原始 HTTP 回包或模拟发送窗口已满。 @param dataptr: 数据。 @param size: 长度。 @param flags: 发送标志。 @retval 完整发送的字节数，或 -1。 */
ssize_t lwip_send(int, const void *dataptr, size_t size, int flags)
{
    assert(flags == MSG_DONTWAIT);
    if (s_ota.backpressure) {
        errno = EWOULDBLOCK;
        return -1;
    }
    s_ota.wireReply.assign(static_cast<const char *>(dataptr), size);
    return static_cast<ssize_t>(size);
}
#endif

/**
 * @brief 模拟设置 lwIP 套接字非阻塞标志（支持故障注入）
 * @param s: 套接字描述符（未使用）
 * @param cmd: fcntl 命令
 * @param val: 标志值
 * @retval 0 成功
 * @retval -1 注入失败（errno=EIO）
 * @note 主机测试桩。
 */
int lwip_fcntl(int /*s*/, int cmd, int val)
{
    if (s_httpd.failDnsFcntl) {
        errno = EIO;
        return -1;
    }
    if (cmd == F_GETFL) {
        return 0;
    }
    if ((cmd == F_SETFL) && ((val & O_NONBLOCK) != 0)) {
        s_httpd.dnsNonBlock = true;
    }
    return 0;
}

/**
 * @brief 模拟绑定 lwIP UDP 端口并记录有序调用点（支持故障注入）
 * @param s: 套接字描述符（未使用）
 * @param name: 绑定地址
 * @param namelen: 地址长度（未使用）
 * @retval 0 成功
 * @retval -1 注入失败（errno=EADDRINUSE）
 * @note 主机测试桩。
 */
int lwip_bind(int /*s*/, const struct sockaddr *name, socklen_t /*namelen*/)
{
    if (s_httpd.failDnsBind) {
        errno = EADDRINUSE;
        return -1;
    }
    const auto *in = reinterpret_cast<const struct sockaddr_in *>(name);
    s_httpd.dnsBoundPort = ntohs(in->sin_port);
    s_httpd.callOrder.emplace_back("dns_bind");
    return 0;
}

/**
 * @brief 模拟非阻塞 lwip_recvmsg（超长时按 lwIP 行为置位 MSG_TRUNC，支持接收错误注入）
 * @param s: 套接字描述符（未使用）
 * @param[inout] message: 消息头（接收对端地址、数据与 msg_flags）
 * @param flags: 接收标志（未使用）
 * @retval >=0 实际拷贝字节数
 * @retval -1 无数据（EAGAIN）或注入错误
 * @note 主机测试桩。
 */
ssize_t lwip_recvmsg(int /*s*/, struct msghdr *message, int /*flags*/)
{
    if (s_httpd.failDnsRecvErrno != 0) {
        errno = s_httpd.failDnsRecvErrno;
        s_httpd.failDnsRecvErrno = 0;
        return -1;
    }
    if (s_httpd.dnsRxQueue.empty()) {
        errno = EAGAIN;
        return -1;
    }
    auto pkt = std::move(s_httpd.dnsRxQueue.front());
    s_httpd.dnsRxQueue.erase(s_httpd.dnsRxQueue.begin());
    message->msg_flags = 0;
    const size_t cap = message->msg_iov[0].iov_len;
    const size_t n = std::min(cap, pkt.size());
    std::memcpy(message->msg_iov[0].iov_base, pkt.data(), n);
    if (pkt.size() > cap) {
        message->msg_flags |= MSG_TRUNC;
    }
    if ((message->msg_name != nullptr) && (message->msg_namelen >= sizeof(struct sockaddr_in))) {
        auto *in = reinterpret_cast<struct sockaddr_in *>(message->msg_name);
        *in = {};
        in->sin_family = AF_INET;
        in->sin_port = htons(53000U);
        in->sin_addr.s_addr = htonl(0xC0A80A02U);
        message->msg_namelen = sizeof(struct sockaddr_in);
    }
    return static_cast<ssize_t>(n);
}

/**
 * @brief 模拟发送 UDP 应答并记录发送载荷
 * @param s: 套接字描述符（未使用）
 * @param dataptr: 发送数据指针
 * @param size: 发送字节数
 * @param flags: 发送标志（未使用）
 * @param to: 目标地址（未使用）
 * @param tolen: 目标地址长度（未使用）
 * @retval 实际发送字节数
 * @note 主机测试桩。
 */
ssize_t lwip_sendto(int /*s*/, const void *dataptr, size_t size, int /*flags*/,
                    const struct sockaddr * /*to*/, socklen_t /*tolen*/)
{
    const auto *bytes = static_cast<const uint8_t *>(dataptr);
    s_httpd.dnsTxSent.emplace_back(bytes, bytes + size);
    return static_cast<ssize_t>(size);
}

/**
 * @brief 模拟关闭 lwIP 套接字（支持单次失败注入）
 * @param s: 套接字描述符（未使用）
 * @retval 0 关闭成功
 * @retval -1 注入失败（errno=EIO）
 * @note 主机测试桩。
 */
int lwip_close(int /*s*/)
{
    ++s_httpd.dnsCloseCalls;
    if (s_httpd.failDnsCloseOnce) {
        s_httpd.failDnsCloseOnce = false;
        errno = EIO;
        return -1;
    }
    s_httpd.dnsOpen = false;
    return 0;
}

esp_err_t httpd_ws_recv_frame(httpd_req_t * /*req*/, httpd_ws_frame_t *pkt, size_t max_len)
{
    if (max_len == 0U) {
        *pkt = s_httpd.nextRxMeta;
        return ESP_OK;
    }
    const size_t n = std::min(max_len, s_httpd.nextRxPayload.size());
    if ((n > 0U) && (pkt->payload != nullptr)) {
        std::memcpy(pkt->payload, s_httpd.nextRxPayload.data(), n);
    }
    pkt->len = n;
    return ESP_OK;
}

esp_err_t httpd_ws_send_frame(httpd_req_t *req, httpd_ws_frame_t *pkt)
{
    SentFrame f{};
    f.fd = req->sockfd;
    f.type = pkt->type;
    f.async = false;
    if ((pkt->payload != nullptr) && (pkt->len > 0U)) {
        f.payload.assign(reinterpret_cast<const char *>(pkt->payload), pkt->len);
    }
    s_httpd.sent.push_back(std::move(f));
    return ESP_OK;
}

esp_err_t httpd_ws_send_frame_async(httpd_handle_t /*hd*/, int fd, httpd_ws_frame_t *frame)
{
    SentFrame f{};
    f.fd = fd;
    f.type = frame->type;
    f.async = true;
    if ((frame->payload != nullptr) && (frame->len > 0U)) {
        f.payload.assign(reinterpret_cast<const char *>(frame->payload), frame->len);
    }
    s_httpd.sent.push_back(std::move(f));
    return ESP_OK;
}

httpd_ws_client_info_t httpd_ws_get_fd_info(httpd_handle_t /*hd*/, int sockfd)
{
    for (int fd : s_httpd.liveWsFds) {
        if (fd == sockfd) {
            return HTTPD_WS_CLIENT_WEBSOCKET;
        }
    }
    return HTTPD_WS_CLIENT_INVALID;
}

esp_err_t httpd_sess_trigger_close(httpd_handle_t /*handle*/, int sockfd)
{
    s_httpd.requestedClose.push_back(sockfd);
    ++s_httpd.closeCalls;
    return ESP_OK;
}

esp_err_t httpd_sess_update_lru_counter(httpd_handle_t /*handle*/, int /*sockfd*/)
{
    ++s_httpd.lruTouches;
    return ESP_OK;
}

esp_err_t httpd_queue_work(httpd_handle_t /*handle*/, httpd_work_fn_t work, void *arg)
{
    ++s_httpd.queueWorkCalls;
    if (s_httpd.failQueueWorkOnce) {
        s_httpd.failQueueWorkOnce = false;
        return ESP_FAIL;
    }
    s_httpd.pendingWork = work;
    s_httpd.pendingWorkArg = arg;
    return ESP_OK;
}

} // extern "C"

// ---- 最小 C++ 依赖桩 ----
/** @brief 提供 U3 高、物理按键松开的输入。 @param gpio: 输入引脚。 @retval 数字输入。 */
int gpio_get_level(gpio_num_t gpio)
{
    return gpio == 2 ? 0 : 1;
}

/** @brief 保存 GPIO4 目标。 @param gpio: 输出引脚。 @param level: 数字输出。 @retval SDK 结果。 */
esp_err_t gpio_set_level(gpio_num_t gpio, uint32_t level)
{
    assert(gpio == 4);
    s_powerKeyDriven = level != 0U;
    return ESP_OK;
}

/** @brief 模拟 GPIO 输入配置。 @retval SDK 结果。 */
esp_err_t gpio_config(const gpio_config_t *)
{
    return ESP_OK;
}

/** @brief 围栏/Web 同在 kLink，禁止在线程内等待自身。 */
extern "C" void vTaskDelay(TickType_t /*ticks*/)
{
    assert(!s_runFence);
}

namespace rtos {
uint32_t nowMs() noexcept
{
    return s_nowMs;
}
fw::Status fromEspErr(esp_err_t err) noexcept
{
    if (err == ESP_OK) {
        return fw::Status::kOk;
    }
    if (err == ESP_ERR_NO_MEM) {
        return fw::Status::kNoSpace;
    }
    return fw::Status::kIoError;
}

/** 以测试线程模拟 kIo，手动推进真实执行器队列。 */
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

namespace app {

AppContext &appContext() noexcept
{
    return s_ctx;
}

/** @brief 确保围栏通过 Wi-Fi 模式发布报警状态。 */
void BtLinkModule::setFenceState(uint8_t) noexcept
{
    assert(false);
}

namespace indicator {
/** @brief 模拟默认围栏指示器。 @retval 成功。 */
fw::Status play(Source, PatternId, Mask) noexcept
{
    return fw::Status::kOk;
}

/** @brief 模拟自定义围栏指示器。 @retval 成功。 */
fw::Status play(Source, const PatternSpec &) noexcept
{
    return fw::Status::kOk;
}

/** @brief 模拟停止围栏指示。 */
void stop(Source) noexcept {}
} // namespace indicator

/** @brief 模拟蓝牙静默只允许发生在 BT 模式。 @param paused: 暂停请求。 */
void BtLinkModule::setPowerPaused(bool paused) noexcept
{
    static_cast<void>(paused);
    assert(false);
}

/** @brief 提供未启用蓝牙的设置状态。 @param localOnly: 是否仅查询本执行器。 @retval false 蓝牙未运行。 */
bool BtLinkModule::hasPendingTicket(bool localOnly) const noexcept
{
    static_cast<void>(localOnly);
    return false;
}

/** @brief 提供未启用蓝牙的静默结果。 @retval false 蓝牙未运行。 */
bool BtLinkModule::powerPauseDone() const noexcept
{
    return false;
}

/** @brief 提供无延迟写的存储状态。 @retval false 本用例无存储待写。 */
bool StorageModule::hasPendingWrites() const noexcept
{
    return false;
}

/** @brief 本用例没有需要加急的存储写。 */
void StorageModule::expeditePendingWrites() noexcept {}

/** @brief 填写空的待写摘要。 @param[out] out: 摘要缓冲。 */
void StorageModule::formatPendingSummary(std::span<char> out) const noexcept
{
    assert(!out.empty());
    out.front() = '\0';
}

namespace board {

/** @brief 模拟外设进入安全电平。 @retval kOk 成功。 */
fw::Status setSafeOutputLevels(const Profile &) noexcept
{
    return fw::Status::kOk;
}

/** @brief 此用例不使用电池 ADC。 @retval kNotFound 无模拟传感器。 */
fw::Status initBatteryAdc(int /*gpio*/) noexcept
{
    return fw::Status::kNotFound;
}

/** @brief 阻止在未初始化时读取 ADC。 @retval kInvalidState 无模拟传感器。 */
fw::Status readBatteryAdcMv(uint32_t & /*mv*/) noexcept
{
    return fw::Status::kInvalidState;
}

namespace charger {

/** @brief 模拟在线的充电芯片。 @retval true 始终在线。 */
bool isReady() noexcept
{
    return true;
}

/** @brief 提供 USB 在位的有效样本。 @param[out] status: 样本缓存。 @retval kOk 成功。 */
fw::Status refreshInputStatus(ChargerInputStatus &status) noexcept
{
    status = decodeSgmReg08(kSgmReg08PgBit);
    return fw::Status::kOk;
}

} // namespace charger
} // namespace board

std::string_view StorageModule::sn() const noexcept
{
    return s_mockSn;
}

void StorageModule::onCommand(const fw::Command & /*cmd*/, fw::CommandResult &result) noexcept
{
    ++s_storageCmdCalls;
    result.status = s_mockStorageResult;
}

void requestRadioMode(RadioMode mode, RadioReason reason) noexcept
{
    ++s_rebootCalls;
    s_lastWasRestart = false;
    s_lastRadioMode = mode;
    s_lastRadioReason = reason;
    if (s_catchReboot) {
        std::longjmp(s_rebootJmp, 1);
    }
    std::abort();
}

} // namespace app

namespace {

/** @brief 1. 验证 IDF v6.1 WS 握手回调、/favicon.ico 204 与 global_user_ctx 空释放回调。 */
void testHandshakeFaviconAndStopLifecycle()
{
    resetHarness();

    // 验证 /favicon.ico 返回 204 No Content，/ 返回嵌入 gzip 页。
    const auto *fav = findUri("/favicon.ico");
    assert(fav != nullptr);
    httpd_req_t favReq{};
    assert(fav->handler(&favReq) == ESP_OK);
    assert(s_httpd.lastRespStatus == "204 No Content" && s_httpd.lastRespBody.empty());

    const auto *root = findUri("/");
    assert(root != nullptr);
    httpd_req_t rootReq{};
    authenticateFixtureReq(rootReq, *root);
    assert(root->handler(&rootReq) == ESP_OK);
    assert(s_httpd.lastRespBody == "<gz-ui>");

    // 未经 ws_post_handshake_cb 直接调 handler（模拟误把握手放进 handler）：必须拒绝，绝不发 hello。
    assert(simulateWsFrame(1001, HTTPD_WS_TYPE_TEXT, true, R"({"t":"cmd","id":1,"name":"save"})") ==
           ESP_FAIL);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.empty());

    // 按 IDF v6.1 行为调用 ws_post_handshake_cb（不调 handler）：必须注册并依次发 hello/config/status。
    assert(simulateIdfV61WsHandshake(1001) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == 3U);
    assert(s_httpd.sent[0].payload.find(R"("t":"hello")") != std::string::npos);
    assert(s_httpd.sent[1].payload.find(R"("t":"config")") != std::string::npos);
    assert(s_httpd.sent[2].payload.find(R"("t":"status")") != std::string::npos);
    // 异步下行成功即刷新 LRU，避免只收不发的 WS 被新 HTTP 连接挤掉（HIL 2026-12-01）。
    assert(s_httpd.lruTouches == 3);

    // 验证 httpd_stop 失败时保留句柄和底层资源、且禁止 unbindStorage（P1 #1）。
    s_httpd.failStop = true;
    s_ctx.web.stopBoot();
    assert(s_httpd.wifiStopCalls == 0 && s_httpd.netifDestroyCalls == 0);
    s_ctx.web.unbindStorage(); // httpd 仍存活，不得解绑。

    // httpd_stop 成功后调用具名空释放回调而非 free()，随后才释放网络资源。
    s_httpd.failStop = false;
    s_ctx.web.stopBoot();
    assert(s_httpd.globalCtxFreeCalls == 1 && s_httpd.wifiStopCalls == 1 &&
           s_httpd.netifDestroyCalls == 1);
    s_ctx.web.unbindStorage();
}

/** @brief 2. 验证分片/二进制/超长帧关闭码（1003/1009）与初始 config 先于请求 ack（P2 #9）。 */
void testFramingAndConfigBeforeAck()
{
    resetHarness();
    assert(simulateIdfV61WsHandshake(1002) == ESP_OK);

    // 握手后 kLink 尚未轮询就立即发来 unlock 请求：必须先排入 hello + config，再处理请求发 ack。
    assert(simulateWsFrame(1002, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":9,"token":"123456"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == 4U);
    assert(s_httpd.sent[0].payload.find(R"("t":"hello")") != std::string::npos);
    assert(s_httpd.sent[1].payload.find(R"("t":"config")") != std::string::npos);
    assert(s_httpd.sent[2].payload.find(R"("t":"status")") != std::string::npos);
    assert(s_httpd.sent[3].payload == R"({"t":"ack","id":9,"ok":true})");

    // 分片 TEXT（final=false）→ 关闭码 1003（0x03 0xEB）。
    s_httpd.sent.clear();
    assert(simulateWsFrame(1002, HTTPD_WS_TYPE_TEXT, false, R"({"t":"cmd")") == ESP_FAIL);
    assert(s_httpd.sent.size() == 1U && s_httpd.sent[0].type == HTTPD_WS_TYPE_CLOSE &&
           s_httpd.sent[0].payload.size() == 2U &&
           static_cast<uint8_t>(s_httpd.sent[0].payload[0]) == 0x03U &&
           static_cast<uint8_t>(s_httpd.sent[0].payload[1]) == 0xEBU);

    // 续帧 CONTINUE → 关闭码 1003。
    s_httpd.sent.clear();
    assert(simulateWsFrame(1002, HTTPD_WS_TYPE_CONTINUE, true, "}") == ESP_FAIL);
    assert(s_httpd.sent.size() == 1U && s_httpd.sent[0].type == HTTPD_WS_TYPE_CLOSE &&
           static_cast<uint8_t>(s_httpd.sent[0].payload[1]) == 0xEBU);

    // 二进制帧 → 关闭码 1003。
    s_httpd.sent.clear();
    assert(simulateWsFrame(1002, HTTPD_WS_TYPE_BINARY, true, "bin") == ESP_FAIL);
    assert(s_httpd.sent.size() == 1U && s_httpd.sent[0].type == HTTPD_WS_TYPE_CLOSE &&
           static_cast<uint8_t>(s_httpd.sent[0].payload[1]) == 0xEBU);

    // 超长帧（1025 B）→ 关闭码 1009（0x03 0xF1）。
    s_httpd.sent.clear();
    assert(simulateWsFrame(1002, HTTPD_WS_TYPE_TEXT, true, "", web::kMaxFrameBytes + 1U) ==
           ESP_FAIL);
    assert(s_httpd.sent.size() == 1U && s_httpd.sent[0].type == HTTPD_WS_TYPE_CLOSE &&
           static_cast<uint8_t>(s_httpd.sent[0].payload[0]) == 0x03U &&
           static_cast<uint8_t>(s_httpd.sent[0].payload[1]) == 0xF1U);

    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 3. 验证会话代号防 fd 复用串会话、控制队列预留不断链、TX 重调与背压不丢 ACK（P1 #2, P2 #5）。 */
void testSessionGenAndBackpressure()
{
    resetHarness();

    // 准备一个假的 running ioExecutor 状态：通过向 ioExecutor 注入空测试队列启动或直接走 storage 测试。
    // 先验证 fd=1003 复用：gen=1 解锁并发起 factory.sn，关闭前再复用 fd=1003（gen=2）不得继承解锁，
    // 且 gen=1 残留在 TX 邮箱的帧在 onTxDrainWork 中必须被代号过滤丢弃。
    assert(simulateIdfV61WsHandshake(1003) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_httpd.sent.clear();

    // gen=1 解锁，但不跑 pendingWork，让其 ack 停留在 TX 邮箱中。
    assert(simulateWsFrame(1003, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":1,"token":"123456"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    // gen=1 关闭，紧接着 gen=2 复用同一个 fd=1003！
    simulateWsClose(1003);
    assert(simulateIdfV61WsHandshake(1003) == ESP_OK);
    // 此时排空 TX 邮箱：gen=1 的 unlock ack 必须被 onTxDrainWork 按代号丢弃，不得发给 gen=2！
    runPendingWork();
    assert(s_httpd.sent.empty());

    // kLink 轮询处理 gen=2：发 hello/config/status，且 gen=2 尝试写 factory.sn 必须返回 locked。
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_httpd.sent.clear();
    assert(simulateWsFrame(1003, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"set","id":2,"key":"factory.sn","value":"ABCD"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == 1U &&
           s_httpd.sent[0].payload == R"({"t":"ack","id":2,"ok":false,"err":"locked"})");

    // 模拟 httpd_queue_work 首次失败：下一轮 poll 必须自动重调并成功送出 ACK（P2 #5）。
    s_httpd.sent.clear();
    s_httpd.failQueueWorkOnce = true;
    assert(simulateWsFrame(1003, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":3,"token":"123456"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    assert(s_httpd.pendingWork == nullptr); // 首次 queue_work 失败。
    static_cast<void>(s_ctx.web.poll(s_nowMs + 10U));
    runPendingWork();
    assert(s_httpd.sent.size() == 1U &&
           s_httpd.sent[0].payload == R"({"t":"ack","id":3,"ok":true})");

    // 控制队列槽位预留不变量：连续开关连接填满 ctrlMailbox_（不让 kLink 消费），
    // 在剩余槽位不足以覆盖活跃连接断开时拒绝新升级，且既有连接关闭事件绝不丢失。
    simulateWsClose(1003);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    int rejected = 0;
    for (int i = 0; i < 10; ++i) {
        if (simulateIdfV61WsHandshake(2000 + i) == ESP_OK) {
            simulateWsClose(2000 + i);
        } else {
            ++rejected;
        }
    }
    assert(rejected > 0); // 16 槽最多容 7 对 connect+disconnect + 预留，后续升级必被拒。

    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证 10 帧池的 RX 满载、TX 控制帧预留和三客户端轮换，并校验按需诊断。 */
void testHeapDiagnosticsAndFrameReserve()
{
    resetHarness();
    constexpr std::array kFds{1011, 1012, 1013};
    static_assert(app::WebModule::kTotalFrames == 14U);
    for (const int fd : kFds) {
        assert(simulateIdfV61WsHandshake(fd) == ESP_OK);
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        runPendingWork();
        const auto &frame = s_httpd.sent.back();
        assert(frame.fd == fd &&
               frame.payload.find(
                   R"("heap_largest":32768,"heap_int_free":79000,"heap_int_min":50000)") !=
                   std::string::npos);
    }
    s_httpd.sent.clear();
    s_nowMs += app::WebModule::kStatusPeriodMs;
    static_cast<void>(s_ctx.web.poll(s_nowMs)); // 三个客户端的 status 同轮入队。
    assert(simulateWsFrame(kFds[0], HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":1,"token":"123456"})") == ESP_OK);
    assert(simulateWsFrame(kFds[1], HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":2,"token":"123456"})") == ESP_OK);
    assert(simulateWsFrame(kFds[2], HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"cmd","id":3,"name":"diag"})") == ESP_OK);
    assert(s_httpd.sent.size() == 1U &&
           s_httpd.sent[0].payload == R"({"t":"ack","id":3,"ok":false,"err":"busy"})");
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    // 8 槽 TX 邮箱扣除 2 个控制预留后可容纳三个客户端的 status，同轮全部送出。
    assert(s_httpd.sent.size() == 6U);
    assert(s_httpd.sent[1].fd == kFds[0] && s_httpd.sent[2].fd == kFds[1] &&
           s_httpd.sent[3].fd == kFds[2]);
    assert(s_httpd.sent[4].payload == R"({"t":"ack","id":1,"ok":true})");
    assert(s_httpd.sent[5].payload == R"({"t":"ack","id":2,"ok":true})");

    s_httpd.sent.clear();
    s_nowMs += app::WebModule::kStatusPeriodMs;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == 3U && s_httpd.sent[0].fd == kFds[0] &&
           s_httpd.sent[2].fd == kFds[2]);

    s_httpd.sent.clear();
    assert(simulateWsFrame(kFds[2], HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"cmd","id":3,"name":"diag"})") == ESP_OK);
    assert(simulateWsFrame(kFds[2], HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"cmd","id":4,"name":"diag.tasks"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == 2U && s_httpd.sent[0].fd == kFds[2] &&
           s_httpd.sent[1].fd == kFds[2]);
    assert(s_httpd.sent[0].payload.starts_with(R"({"t":"diag","id":3,"heap_8bit":{"free":80000,)"));
    assert(s_httpd.sent[0].payload.find(R"("heap_internal":{"free":79000,)") != std::string::npos);
    assert(s_httpd.sent[0].payload.ends_with(R"("arena":{"req":0,"actual":0}})"));
    assert(
        s_httpd.sent[1].payload ==
        R"({"t":"diag.tasks","id":4,"task_count":2,"tasks":{"link":{"stack":4096,"hwm":2048}}})");
    assert(!s_diagSchedulerSuspended);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 通过真实 WS 请求验证遥测订阅、1 Hz 节拍、会话隔离与 TX 预留槽。 */
void testTelemetrySubscriptions()
{
    resetHarness();
    constexpr int kFirstFd = 1021;
    constexpr int kSecondFd = 1022;
    constexpr uint32_t kPeriod = app::WebModule::kStatusPeriodMs;
    uint32_t pollMs = s_nowMs;
    s_ctx.data.gnssSats.write({.sats = {{::gnss::SatInfo{::gnss::Constellation::kGps, 7U}}},
                               .count = 1U,
                               .updateMs = 900U});
    s_ctx.data.gnssFix.write({.fix = {.valid = true,
                                      .quality = ::gnss::FixQuality::kRtkFixed,
                                      .latE9 = -1,
                                      .updateMs = 900U}});

    const auto runPoll = [&] { static_cast<void>(s_ctx.web.poll(pollMs)); };
    const auto connect = [&](int fd) {
        assert(simulateIdfV61WsHandshake(fd) == ESP_OK);
        runPoll();
        runPendingWork();
        assert(s_httpd.sent.size() == 3U && s_httpd.sent.front().fd == fd);
        assert(s_httpd.sent.front().payload.find(R"("tele":["sats","pos"])") != std::string::npos);
        s_httpd.sent.clear();
    };
    const auto command = [&](int fd, int id, std::string_view name) {
        const std::string req = R"({"t":"cmd","id":)" + std::to_string(id) + R"(,"name":")" +
                                std::string{name} + R"("})";
        assert(simulateWsFrame(fd, HTTPD_WS_TYPE_TEXT, true, req) == ESP_OK);
        runPoll();
    };
    const auto expectAck = [&](int fd, int id) {
        const auto &frame = s_httpd.sent.back();
        assert(frame.fd == fd &&
               frame.payload == R"({"t":"ack","id":)" + std::to_string(id) + R"(,"ok":true})");
    };
    const auto countTelemetry = [&] {
        return std::ranges::count_if(s_httpd.sent, [](const SentFrame &frame) {
            return frame.payload.starts_with(R"({"t":"sats",)") ||
                   frame.payload.starts_with(R"({"t":"pos",)");
        });
    };
    // 状态节拍后再推进半周期，触发错开发送的遥测节拍。
    const auto telemetryTick = [&] {
        pollMs += app::WebModule::kTelemetryOffsetMs;
        runPoll();
    };
    const auto advance = [&] {
        pollMs += kPeriod;
        runPoll();
        runPendingWork();
        telemetryTick();
        runPendingWork();
    };

    connect(kFirstFd);
    connect(kSecondFd);
    advance();
    assert(countTelemetry() == 0);
    command(kFirstFd, 1, "tele.on");
    runPendingWork();
    expectAck(kFirstFd, 1);
    command(kFirstFd, 2, "tele.on");
    runPendingWork();
    expectAck(kFirstFd, 2);
    assert(countTelemetry() == 0);

    // 保持状态采样不变，让两个遥测帧占用本轮仅有的两个非控制槽。
    s_httpd.sent.clear();
    pollMs += kPeriod;
    runPoll();
    assert(countTelemetry() == 0); // 状态节拍本身不发遥测。
    telemetryTick();
    assert(s_webRuntime.txMailbox.freeSlots() == app::WebModule::kTxMailboxCap - 2U);
    command(kSecondFd, 3, "tele.off");
    command(kSecondFd, 4, "tele.off");
    runPendingWork();
    expectAck(kSecondFd, 4);
    assert(s_httpd.sent.size() == 4U && countTelemetry() == 2);
    assert(s_httpd.sent[0].fd == kFirstFd &&
           s_httpd.sent[0].payload == R"({"t":"sats","age_ms":100,"n":1,"d":"000700000000"})");
    assert(s_httpd.sent[1].fd == kFirstFd &&
           s_httpd.sent[1].payload.starts_with(
               R"({"t":"pos","fix":"fixed","age_ms":100,"lat":"-0.000000001")"));

    s_httpd.sent.clear();
    // 用未排空的 ACK 占满非控制槽，只剩预留槽：本节拍跳过遥测（与邮箱容量无关）。
    constexpr int kFillAcks =
        static_cast<int>(app::WebModule::kTxMailboxCap - app::WebModule::kTxReservedCtrlSlots);
    for (int i = 0; i < kFillAcks; ++i) {
        command(kSecondFd, 100 + i, "tele.off");
    }
    pollMs += kPeriod;
    runPoll();
    telemetryTick(); // 只剩控制预留槽，本节拍跳过遥测。
    runPendingWork();
    expectAck(kSecondFd, 100 + kFillAcks - 1);
    pollMs += 100U;
    runPoll(); // 排空后同一周期不补发。
    runPendingWork();
    assert(countTelemetry() == 0);

    s_httpd.sent.clear();
    command(kFirstFd, 7, "tele.off");
    runPendingWork();
    expectAck(kFirstFd, 7);
    advance();
    assert(countTelemetry() == 0);

    command(kFirstFd, 8, "tele.on");
    runPendingWork();
    expectAck(kFirstFd, 8);
    simulateWsClose(kFirstFd);
    s_httpd.sent.clear();
    connect(kFirstFd);
    advance();
    assert(countTelemetry() == 0);
    command(kFirstFd, 9, "tele.on");
    runPendingWork();
    expectAck(kFirstFd, 9);
    advance();
    assert(countTelemetry() == 2);

    // 只有一个非控制槽时，两个帧类型轮流获得发送机会。
    // 状态帧排空后，在遥测节拍前用未排空的 ACK 占住一个非控制槽。
    const auto singleSlotTick = [&](int id) {
        s_httpd.sent.clear();
        pollMs += kPeriod;
        runPoll();
        runPendingWork();
        // 用 ACK 占满到仅剩一个非控制槽，验证 sats/pos 轮换。
        constexpr size_t kOccupy =
            app::WebModule::kTxMailboxCap - app::WebModule::kTxReservedCtrlSlots - 1U;
        for (size_t k = 0; k < kOccupy; ++k) {
            command(kSecondFd, (id * 10) + static_cast<int>(k), "tele.off");
        }
        telemetryTick();
        runPendingWork();
    };
    singleSlotTick(10);
    assert(countTelemetry() == 1 && s_httpd.sent.back().payload.starts_with(R"({"t":"sats",)"));
    singleSlotTick(11);
    assert(countTelemetry() == 1 && s_httpd.sent.back().payload.starts_with(R"({"t":"pos",)"));

    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证 Wi-Fi 典型 13 至 15 个台账条目完整输出，即使堆字段达最大位宽。 */
void testCompleteDiagArena()
{
    constexpr std::array kEntries{
        rtos::BootAllocEntry{.tag = "task.link", .bytes = 4096U, .actualBytes = 4100U},
        rtos::BootAllocEntry{.tag = "task.io", .bytes = 4096U, .actualBytes = 4100U},
        rtos::BootAllocEntry{.tag = "task.trace_out", .bytes = 3072U, .actualBytes = 3076U},
        rtos::BootAllocEntry{.tag = "trace.ring", .bytes = 4096U, .actualBytes = 4100U},
        rtos::BootAllocEntry{.tag = "log.ring", .bytes = 4096U, .actualBytes = 4100U},
        rtos::BootAllocEntry{.tag = "gnss.demux", .bytes = 4096U, .actualBytes = 4100U},
        rtos::BootAllocEntry{.tag = "rtcm.pipe", .bytes = 4096U, .actualBytes = 4100U},
        rtos::BootAllocEntry{.tag = "gnss.app_ring", .bytes = 3072U, .actualBytes = 3076U},
        rtos::BootAllocEntry{.tag = "gnss.latest", .bytes = 1792U, .actualBytes = 1796U},
        rtos::BootAllocEntry{.tag = "web.frames", .bytes = 14504U, .actualBytes = 14508U},
        rtos::BootAllocEntry{.tag = "web.ota", .bytes = 2048U, .actualBytes = 2052U},
        rtos::BootAllocEntry{.tag = "task.oled", .bytes = 3072U, .actualBytes = 3076U},
        rtos::BootAllocEntry{.tag = "oled.fb", .bytes = 1024U, .actualBytes = 1028U},
        rtos::BootAllocEntry{.tag = "extra.buffer", .bytes = 1024U, .actualBytes = 1028U},
        rtos::BootAllocEntry{.tag = "extra.task", .bytes = 2048U, .actualBytes = 2052U},
    };
    std::array<char, web::kMaxJsonBytes> out{};
    s_diagMaxHeapValues = true;
    for (const size_t count : {13U, 14U, 15U}) {
        const auto entries = std::span{kEntries}.first(count);
        size_t total = 0U;
        size_t actual = 0U;
        std::string members;
        for (const auto &entry : entries) {
            total += entry.bytes;
            actual += entry.actualBytes;
            members += std::string{",\""} + entry.tag + R"(":{"req":)" +
                       std::to_string(entry.bytes) + R"(,"actual":)" +
                       std::to_string(entry.actualBytes) + "}";
        }
        const size_t len =
            app::web_cfg::buildDiagFrame(65535U, "diag", {entries, total, actual}, out);
        assert(len > 0U && len <= out.size());
        const std::string_view frame{out.data(), len};
        assert(frame.starts_with(R"({"t":"diag","id":65535,"heap_8bit":{"free":2147483647,)"));
        assert(frame.find(R"("heap_internal":{"free":2147483647,)") != std::string::npos);
        assert(frame.ends_with(R"("arena":{"req":)" + std::to_string(total) + R"(,"actual":)" +
                               std::to_string(actual) + members + "}}"));
    }
    s_diagMaxHeapValues = false;
}

/** @brief 验证满 32 条台账及最大数字位宽时，单帧保留总量、最长完整前缀和截断标记。 */
void testTruncatedDiagArena()
{
    constexpr size_t kCount = rtos::BootArena::kMaxEntries;
    std::array<std::string, kCount> tags{};
    std::array<rtos::BootAllocEntry, kCount> entries{};
    for (size_t i = 0U; i < kCount; ++i) {
        tags[i] = "boot.partition." + std::to_string(i);
        if (i == 0U) {
            tags[i] += "\x01\"\\";
        }
        entries[i] = {
            .tag = tags[i].c_str(), .bytes = kMaxDiagNumber, .actualBytes = kMaxDiagNumber};
    }
    std::array<char, web::kMaxJsonBytes + 1U> out{};
    const size_t total = kMaxDiagNumber * kCount;
    s_diagMaxHeapValues = true;
    const size_t len = app::web_cfg::buildDiagFrame(65535U, "diag", {entries, total, total}, out);
    s_diagMaxHeapValues = false;
    assert(len > 0U && len <= web::kMaxJsonBytes && out.back() == '\0');

    constexpr std::string_view kHeap =
        R"({"free":2147483647,"allocated":2147483647,"min":2147483647,"largest":2147483647,)"
        R"("free_blocks":2147483647,"allocated_blocks":2147483647,"total_blocks":2147483647})";
    constexpr std::string_view kEntryValues = R"(":{"req":2147483647,"actual":2147483647})";
    constexpr std::string_view kEnd = R"(},"truncated":true})";
    std::string expected = R"({"t":"diag","id":65535,"heap_8bit":)";
    expected.append(kHeap)
        .append(R"(,"heap_internal":)")
        .append(kHeap)
        .append(R"(,"arena":{"req":2147483647,"actual":2147483647)");
    size_t included = 0U;
    for (const auto &tag : tags) {
        const std::string_view escapedTag =
            included == 0U ? R"(boot.partition.0\u0001\"\\)" : std::string_view{tag};
        std::string member = ",\"";
        member.append(escapedTag).append(kEntryValues);
        if (expected.size() + member.size() + kEnd.size() > web::kMaxJsonBytes) {
            break;
        }
        expected.append(member);
        ++included;
    }
    assert(included > 0U && included < kCount);
    expected.append(kEnd);
    assert((std::string_view{out.data(), len} == expected));
}

/** @brief 验证恢复热点超过空闲期限后仍可连接。 @note 单线程主机测试。 */
void testRecoveryKeepsSoftAp()
{
    resetHarness();
    s_ctx.recoveryMode = true;
    constexpr uint32_t kIdleMs = CONFIG_RTK_WIFI_IDLE_EXIT_S * 1000U;
    s_nowMs += kIdleMs;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_nowMs += 1000U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    assert(s_rebootCalls == 0 && simulateIdfV61WsHandshake(1004) == ESP_OK);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
    s_ctx.recoveryMode = false;
}

/** @brief 4. 验证空闲回落排定后终端重连取消重启（P2 #8）与退出前 GGA 持久化门控（P1 #4）。 */
void testIdleAbortAndExitGgaGate()
{
    resetHarness();
    assert(simulateIdfV61WsHandshake(1004) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_httpd.sent.clear();

    // 1. 触发空闲超时（300 s 无站点连接）→ 排定 idle 重启并推 bye{reason:"idle"}（前序可能伴随 1 Hz status）。
    s_nowMs += 300000U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(!s_httpd.sent.empty() &&
           (s_httpd.sent.back().payload == R"({"t":"bye","reason":"idle"})"));

    // 在重启宽限期内有站点连入 SoftAP → 必须中止 idle 重启，超过最大等待也不得重启！
    simulateWifiEvent(WIFI_EVENT_AP_STACONNECTED);
    s_nowMs += 1000U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_rebootCalls == 0);

    // 2. 填满 TX 邮箱后再发请求；排空后下一轮必须补发暂存的 ACK（P2 #5）。
    s_httpd.sent.clear();
    for (size_t i = 0; i < app::WebModule::kTxMailboxCap; ++i) {
        std::string req =
            R"({"t":"unlock","id":)" + std::to_string(30 + i) + R"(,"token":"123456"})";
        assert(simulateWsFrame(1004, HTTPD_WS_TYPE_TEXT, true, req) == ESP_OK);
        static_cast<void>(s_ctx.web.poll(s_nowMs));
    }
    assert(simulateWsFrame(1004, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":38,"token":"123456"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == app::WebModule::kTxMailboxCap);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert((s_httpd.sent.size() == app::WebModule::kTxMailboxCap + 1U) &&
           (s_httpd.sent.back().payload == R"({"t":"ack","id":38,"ok":true})"));

    // 3. cmd exit 回 ack ok + bye{reason:"exit"}，并在 httpd 完成发送 + 100 ms 宽限后切回 kBluetooth。
    s_httpd.sent.clear();
    assert(simulateWsFrame(1004, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"cmd","id":21,"name":"exit"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    // httpd 尚未执行 onTxDrainWork，推进 150 ms（< 500 ms 上限）仍不得提前重启！
    s_nowMs += 150U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    assert(s_rebootCalls == 0);
    // 排空 TX 后再推进 100 ms 宽限 → 触发 requestRadioMode(kBluetooth, kWebExit)！
    runPendingWork();
    assert(s_httpd.sent.size() == 2U);
    assert(s_httpd.sent[0].payload == R"({"t":"ack","id":21,"ok":true})");
    assert(s_httpd.sent[1].payload == R"({"t":"bye","reason":"exit"})");

    s_catchReboot = true;
    if (setjmp(s_rebootJmp) == 0) {
        s_nowMs += 50U;
        static_cast<void>(s_ctx.web.poll(s_nowMs)); // 记下 rebootDrainDoneMs_。
        s_nowMs += 100U;
        static_cast<void>(s_ctx.web.poll(s_nowMs)); // 宽限到，触发切回蓝牙。
        assert(false && "expected requestRadioMode reboot");
    }
    s_catchReboot = false;
    assert((s_rebootCalls == 1) && !s_lastWasRestart &&
           (s_lastRadioMode == app::RadioMode::kBluetooth) &&
           (s_lastRadioReason == app::RadioReason::kWebExit));

    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief OLED 退出共用 Web bye 排空和 BT 重启，并保留持久化前置检查。 */
void testOledExit()
{
    resetHarness();
    assert(simulateIdfV61WsHandshake(1004) == ESP_OK);
    simulateWifiEvent(WIFI_EVENT_AP_STACONNECTED);
    assert(s_ctx.web.wifiStationCount() == 1U);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_httpd.sent.clear();
    assert(s_ctx.web.requestOledExit(s_nowMs));
    assert(!s_ctx.web.requestOledExit(s_nowMs));
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.back().payload == R"({"t":"bye","reason":"exit"})");
    assert(s_rebootCalls == 0);
    s_catchReboot = true;
    if (setjmp(s_rebootJmp) == 0) {
        s_nowMs += 1000U;
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        assert(false && "expected OLED exit to switch to Bluetooth");
    }
    s_catchReboot = false;
    assert(s_rebootCalls == 1 && s_lastRadioMode == app::RadioMode::kBluetooth);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 关机屏蔽 Web exit，HTTP 任务静默 SoftAP 并在关机回退后恢复。 */
void testShutdownArbitrationAndSoftApResume()
{
    using namespace app;
    resetHarness();
    assert(simulateIdfV61WsHandshake(1005) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    auto &requests = power::s_power_requests;
    s_httpd.sent.clear();

    assert(simulateWsFrame(1005, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"cmd","id":30,"name":"exit"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.empty());
    s_ctx.ioExecutor = nullptr; // 本场景没有启动 GNSS 执行器。
    s_ctx.power.bindContext(s_ctx);
    assert(fw::isOk(s_ctx.power.init()));
    assert(power::requestShutdown(board::ShutdownReason::kKey));
    s_nowMs += 10U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_rebootCalls == 0 && !s_httpd.sent.empty());
    assert(s_httpd.sent.front().payload == R"({"t":"ack","id":30,"ok":false,"err":"busy"})");

    assert(simulateWsFrame(1005, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"cmd","id":31,"name":"exit"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.back().payload == R"({"t":"ack","id":31,"ok":false,"err":"busy"})");

    s_httpd.failQueueWorkOnce = true;
    for (unsigned i = 0U; i < 3U; ++i) {
        s_nowMs += 10U;
        static_cast<void>(s_ctx.power.poll(s_nowMs));
    }
    assert(s_ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kQuiesce);
    assert(!s_ctx.web.powerPauseDone());
    assert(s_httpd.wifiMode == WIFI_MODE_AP);
    s_nowMs += 100U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    assert(!s_ctx.web.powerPauseDone());
    runPendingWork();
    assert(s_ctx.web.powerPauseDone());
    assert(s_httpd.wifiMode == WIFI_MODE_NULL && s_httpd.running && s_httpd.wifiStopCalls == 0);

    static_cast<void>(s_ctx.power.poll(s_nowMs));
    assert(s_ctx.data.powerStatus.read().shutdownStage == board::ShutdownStage::kCutPower);
    assert(s_powerKeyDriven);
    s_nowMs += board::kShutdownCutTimeoutMs;
    static_cast<void>(s_ctx.power.poll(s_nowMs));
    assert(!s_powerKeyDriven && requests.canScheduleRestart());
    runPendingWork();
    assert(!s_ctx.web.powerPauseDone());
    assert(s_httpd.wifiMode == WIFI_MODE_AP && s_httpd.running);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_rebootCalls == 0);
    assert(std::ranges::none_of(s_httpd.sent, [](const auto &frame) {
        return frame.payload == R"({"t":"bye","reason":"exit"})";
    }));
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证初次同步后只发送变化版本的能力帧。 */
void testCapsUpdates()
{
    resetHarness();
    s_ctx.data.gnssCaps.write({});
    assert(simulateIdfV61WsHandshake(1005) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent[0].payload.find(R"("gnss.out.gsv")") == std::string::npos);

    settings::GnssCaps caps{.valid = true, .enabled = true};
    caps.navRatesHz[0] = 2U;
    caps.navRateCount = 1U;
    s_ctx.data.gnssCaps.write(caps);
    s_httpd.sent.clear();
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() == 1U);
    const auto &payload = s_httpd.sent[0].payload;
    assert(payload.starts_with(R"({"t":"caps","caps":{)"));
    assert(payload.find(R"("gnss.rate":[2])") != std::string::npos);

    s_httpd.sent.clear();
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.empty());
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证真实 SettingsBackend 下 gnss.cutoff 的 get/hello/config/set 端到端链路（NRU1-01）。 */
void testGnssCutoffRealBackend()
{
    resetHarness();
    const settings::KeySpec *const cutoffSpec = settings::findKey("gnss.cutoff");
    assert(cutoffSpec != nullptr);

    // 能力未就绪前，真实 SettingsBackend::getSetting 必须拒绝读取 gnss.cutoff。
    s_ctx.data.gnssCaps.write({});
    settings::Value val{};
    assert(!s_ctx.settings.get(cutoffSpec->id, val));

    // 挂接真实 rtos::Executor 接收 SettingsBackend 派发的 kVerbGnssSetSatTrack 1 字节截止角补丁。
    struct DummyGnss {
        fw::Command lastCmd{};
        unsigned calls = 0U;
    } dummyGnss{};
    rtos::Executor ioExec{};
    app::ExecutorControlStorage<4U> control{};
    std::array<StackType_t, 256U> stack{};
    const auto execId = app::id(app::ExecKind::kIo);
    const auto target = app::id(app::ModuleKind::kGnss);
    fw::ModuleOps ops{};
    ops.onCommand = [](void *self, const fw::Command &cmd, fw::CommandResult &out) noexcept {
        auto *state = static_cast<DummyGnss *>(self);
        state->lastCmd = cmd;
        ++state->calls;
        if ((cmd.verb == static_cast<uint8_t>(app::GnssSubVerb::kApplySatTrack)) &&
            (cmd.argLen == 1U)) {
            auto cfg = s_ctx.data.gnssSatTrack.read().value_or(core::SatTrackConfig::defaults());
            cfg.cutoffDeg = cmd.args[0];
            s_ctx.data.gnssSatTrack.write(cfg);
            s_ctx.data.configRev.fetch_add(1U, std::memory_order_release);
            out.status = fw::Result::kOk;
            return;
        }
        out.status = fw::Result::kInvalidArg;
    };
    const std::array modules{fw::Module{
        .name = "gnss", .id = target, .executor = execId, .self = &dummyGnss, .ops = &ops}};
    assert(fw::isOk(ioExec.init({.name = "io", .id = execId, .priority = 9U}, modules,
                                app::viewOf(control, stack))));
    s_ctx.ioExecutor = &ioExec;
    rtos::ExecutorTestAccess::bind(ioExec, &control.tcb);

    // 填充 F9P 能力与当前快照（cutoff=12°）。
    settings::GnssCaps caps{.valid = true, .enabled = true};
    caps.constMask = static_cast<uint8_t>(settings::const_bit::kBds | settings::const_bit::kGlo |
                                          settings::const_bit::kGal | (1U << 7U));
    s_ctx.data.gnssCaps.write(caps);
    core::SatTrackConfig initSat = core::SatTrackConfig::defaults();
    initSat.cutoffDeg = 12U;
    s_ctx.data.gnssSatTrack.write(initSat);

    // 1. 直接经真实 SettingsBackend 读取 gnss.cutoff。
    assert(s_ctx.settings.get(cutoffSpec->id, val));
    assert((val.kind == settings::ValueKind::kInt) && (val.number == 12));

    // 2. WS 握手后 hello.caps 与初始 config 帧必须同时携带 gnss.cutoff。
    assert(simulateIdfV61WsHandshake(1006) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.size() >= 2U);
    assert(s_httpd.sent[0].payload.find(R"("gnss.cutoff":{"min":0,"max":90})") !=
           std::string::npos);
    assert(s_httpd.sent[1].payload.find(R"("gnss.cutoff":12)") != std::string::npos);

    // 3. 经 WS set 修改 gnss.cutoff=25，走真实 SettingsBackend 派发、更新并回推 config。
    s_httpd.sent.clear();
    assert(simulateWsFrame(1006, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"set","id":42,"key":"gnss.cutoff","value":"25"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    rtos::ExecutorTestAccess::drain(ioExec);
    static_cast<void>(s_ctx.web.poll(s_nowMs + 10U));
    runPendingWork();
    assert((dummyGnss.calls == 1U) && (dummyGnss.lastCmd.argLen == 1U) &&
           (dummyGnss.lastCmd.args[0] == 25U));
    assert(s_ctx.settings.get(cutoffSpec->id, val) && (val.number == 25));
    bool sawAckOk = false;
    bool sawUpdatedConfig = false;
    for (const auto &frame : s_httpd.sent) {
        if (frame.payload == R"({"t":"ack","id":42,"ok":true})") {
            sawAckOk = true;
        }
        if (frame.payload.find(R"("gnss.cutoff":25)") != std::string::npos) {
            sawUpdatedConfig = true;
        }
    }
    assert(sawAckOk && sawUpdatedConfig);

    rtos::ExecutorTestAccess::bind(ioExec, nullptr);
    s_ctx.ioExecutor = &s_ioExec;
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/**
 * @brief 验证热点启动前按扫描结果选信道，扫描失败时用默认信道且热点照常启动
 * @note 主机测试；注入的扫描结果在用例结束时清空。
 */
void testAutoChannel()
{
    s_scanRecords.assign(21U, wifi_ap_record_t{.primary = 1U, .rssi = -60});
    resetHarness();
    assert((s_httpd.wifiMode == WIFI_MODE_AP) && (s_httpd.apChannel == 6U));
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();

    s_failScan = true;
    resetHarness();
    assert((s_httpd.wifiMode == WIFI_MODE_AP) && (s_httpd.apChannel == 1U));
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
    s_failScan = false;
    s_scanRecords.clear();
}

/**
 * @brief 6. 验证强制门户：启动顺序（F1）、DHCP 114（F10）、探测 302、404（F7）、Host（F6）、DNS 降级/截断/重连（F2/F3/F5）与 Kconfig 开关
 * @note 分别在 CONFIG_RTK_WIFI_CAPTIVE_PORTAL=1 与 =0 两种编译下验证对应行为。
 */
void testCaptivePortal()
{
    resetHarness();

#if defined(CONFIG_RTK_WIFI_CAPTIVE_PORTAL) && CONFIG_RTK_WIFI_CAPTIVE_PORTAL
    // 1. F1/F10：验证有序调用——dhcps_stop < option_114 < dhcps_start < httpd_start < 全部注册 < dns_bind < wifi_start。
    const auto findCallIdx = [](std::string_view tag, bool last) -> size_t {
        size_t found = SIZE_MAX;
        for (size_t i = 0U; i < s_httpd.callOrder.size(); ++i) {
            if (s_httpd.callOrder[i] == tag) {
                found = i;
                if (!last) {
                    return found;
                }
            }
        }
        return found;
    };
    const size_t idxStop = findCallIdx("dhcps_stop", false);
    const size_t idxOpt114 = findCallIdx("dhcps_option_114", false);
    const size_t idxStart = findCallIdx("dhcps_start", false);
    const size_t idxHttpd = findCallIdx("httpd_start", false);
    const size_t idxLastUri = findCallIdx("httpd_register_uri", true);
    const size_t idxErr404 = findCallIdx("httpd_register_err", false);
    const size_t idxDnsBind = findCallIdx("dns_bind", false);
    const size_t idxWifiStart = findCallIdx("wifi_start", false);
    assert((idxStop < idxOpt114) && (idxOpt114 < idxStart) && (idxStart < idxHttpd));
    assert((idxHttpd < idxLastUri) && (idxLastUri < idxErr404) && (idxErr404 < idxDnsBind));
    // 选信道扫描须在热点发射前结束，且不改变“门户就绪后才开热点”的顺序。
    const size_t idxScanStop = findCallIdx("scan_radio_stop", false);
    assert((findCallIdx("scan_radio_start", false) < idxScanStop) && (idxScanStop < idxWifiStart));
    assert((idxDnsBind < idxWifiStart) && (idxWifiStart == (s_httpd.callOrder.size() - 1U)));

    // 读回 DHCP 借用的 BootArena URI 指针，确认 init 返回后仍指向 NUL 结尾的 "http://192.168.10.12/login"。
    assert(s_httpd.dhcpsOptionCalls == 1);
    assert(s_httpd.dhcpsOptionSetWhileStopped);
    assert(s_httpd.captivePortalUri == "http://192.168.10.12/login");
    assert(s_httpd.captivePortalUriPtr == s_webRuntime.captivePortalUri.data());
    assert(std::string_view{static_cast<const char *>(s_httpd.captivePortalUriPtr)} ==
           "http://192.168.10.12/login");

    // 2. 3 基础 + 5 账号 + 3 CA + 3 OTA + 7 探测，另留 2 个余量。
    assert(s_httpd.uris.size() == 21U);
    assert(s_httpd.config.max_uri_handlers == 23U);
    assert(s_httpd.err404Handler != nullptr);

    // 3. 全部 7 个系统探测路径均回 302 Found + Location + Cache-Control: no-store + 空体。
    const std::array<const char *, 7U> probePaths = {
        "/generate_204",
        "/gen_204",
        "/hotspot-detect.html",
        "/library/test/success.html",
        "/connecttest.txt",
        "/ncsi.txt",
        "/redirect",
    };
    for (const char *path : probePaths) {
        const auto *u = findUri(path);
        assert(u != nullptr);
        s_httpd.lastRespStatus.clear();
        s_httpd.lastRespLocation.clear();
        s_httpd.lastRespCacheControl.clear();
        s_httpd.lastRespBody = "dirty";
        httpd_req_t req{};
        req.method = HTTP_GET;
        req.uri = path;
        assert(u->handler(&req) == ESP_OK);
        assert(s_httpd.lastRespStatus == "302 Found");
        assert(s_httpd.lastRespLocation == "http://192.168.10.12/login");
        assert(s_httpd.lastRespCacheControl == "no-store");
        assert(s_httpd.lastRespBody.empty());
    }

    // 4. F7：404 错误处理器：未匹配 GET 302 到根页；非 GET 发 404 并返回 ESP_FAIL 保持关闭连接语义。
    {
        s_httpd.lastRespStatus.clear();
        s_httpd.lastRespLocation.clear();
        s_httpd.lastRespCacheControl.clear();
        s_httpd.lastRespBody = "dirty";
        httpd_req_t getReq{};
        getReq.method = HTTP_GET;
        getReq.uri = "/anything";
        assert(s_httpd.err404Handler(&getReq, HTTPD_404_NOT_FOUND) == ESP_OK);
        assert(s_httpd.lastRespStatus == "302 Found");
        assert(s_httpd.lastRespLocation == "http://192.168.10.12/login");
        assert(s_httpd.lastRespCacheControl == "no-store");
        assert(s_httpd.lastRespBody.empty());

        s_httpd.lastRespErrCode = -1;
        httpd_req_t postReq{};
        postReq.method = HTTP_POST;
        postReq.uri = "/anything";
        assert(s_httpd.err404Handler(&postReq, HTTPD_404_NOT_FOUND) == ESP_FAIL);
        assert(s_httpd.lastRespErrCode == static_cast<int>(HTTPD_404_NOT_FOUND));
    }

    // 5. F6：GET / Host 校验：缺失或非规范 Host 均 302；192.168.10.12 与 192.168.10.12:80 正常返回页面。
    const auto *root = findUri("/");
    assert(root != nullptr);
    for (const char *badHost : std::array<const char *, 4U>{
             nullptr, "captive.apple.com", "192.168.10.13", "192.168.10.12:8080"}) {
        s_httpd.lastRespStatus.clear();
        s_httpd.lastRespLocation.clear();
        s_httpd.lastRespCacheControl.clear();
        s_httpd.lastRespBody = "dirty";
        httpd_req_t req{};
        req.method = HTTP_GET;
        req.uri = "/";
        authenticateFixtureReq(req, *root);
        req.host = badHost;
        assert(root->handler(&req) == ESP_OK);
        assert(s_httpd.lastRespStatus == "302 Found");
        assert(s_httpd.lastRespLocation == "http://192.168.10.12/login");
        assert(s_httpd.lastRespCacheControl == "no-store");
        assert(s_httpd.lastRespBody.empty());
    }
    for (const char *goodHost : std::array<const char *, 2U>{"192.168.10.12", "192.168.10.12:80"}) {
        s_httpd.lastRespBody.clear();
        httpd_req_t goodReq{};
        goodReq.method = HTTP_GET;
        goodReq.uri = "/";
        authenticateFixtureReq(goodReq, *root);
        goodReq.host = goodHost;
        assert(root->handler(&goodReq) == ESP_OK);
        assert(s_httpd.lastRespBody == "<gz-ui>");
    }

    // 6. F3：DNS 套接字：UDP 53 非阻塞，每轮最多 4 包；512 B 合法 EDNS0 接受，513 B（MSG_TRUNC）丢弃且计入 4 包额度。
    assert(s_httpd.dnsSocketCalls == 1 && s_httpd.dnsOpen && s_httpd.dnsNonBlock &&
           s_httpd.dnsBoundPort == 53U);
    const std::vector<uint8_t> aQ = {
        0x11U, 0x22U, 0x01U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x01U, 'a',   0x03U, 'c',   'o',   'm',   0x00U, 0x00U, 0x01U, 0x00U, 0x01U,
    };
    std::vector<uint8_t> aaaaQ = aQ;
    aaaaQ[20] = 28U; // AAAA
    // 恰好 512 B 的合法 EDNS0 查询（23 B 头+问句 + 11 B OPT 头 + 478 B OPT RDATA = 512 B），应答为 23+16+11=50 B。
    std::vector<uint8_t> pkt512 = aQ;
    pkt512[11] = 1U;
    pkt512.insert(pkt512.end(),
                  {0U, 0U, 41U, 0x02U, 0x00U, 0U, 0U, 0U, 0U, 0x01U, 0xDEU}); // RDLENGTH=478
    pkt512.insert(pkt512.end(), 478U, 0x5AU);
    assert(pkt512.size() == 512U);
    // 513 B 超长报文：lwip_recvmsg 置 MSG_TRUNC，接收层丢弃但仍消耗 1 个轮询包额度。
    std::vector<uint8_t> pkt513 = pkt512;
    pkt513.push_back(0xFFU);
    assert(pkt513.size() == 513U);

    s_httpd.dnsRxQueue = {aQ, aaaaQ, pkt513, pkt512, aQ};
    // 第 1 轮 poll 消费前 4 包（发 3 条应答：aQ、aaaaQ、pkt512；pkt513 截断丢弃），打满 4 包返回 true。
    assert(s_ctx.web.poll(s_nowMs));
    assert(s_httpd.dnsRxQueue.size() == 1U);
    assert(s_httpd.dnsTxSent.size() == 3U);
    assert(s_httpd.dnsTxSent[0].size() == (aQ.size() + 16U));
    assert(s_httpd.dnsTxSent[1].size() == aaaaQ.size());
    assert(s_httpd.dnsTxSent[2].size() == (aQ.size() + 16U + 11U));
    // 第 2 轮 poll 消费剩余第 5 包后返回 false。
    assert(!s_ctx.web.poll(s_nowMs));
    assert(s_httpd.dnsRxQueue.empty());
    assert(s_httpd.dnsTxSent.size() == 4U);

    // 7. F5：接收非 EAGAIN 错误关闭 DNS 套接字，1000 ms 内不重试，满 1000 ms 自动重开并恢复服务。
    s_httpd.failDnsRecvErrno = EIO;
    assert(!s_ctx.web.poll(s_nowMs));
    assert(!s_httpd.dnsOpen && (s_httpd.dnsCloseCalls == 1));
    const int callsAfterClose = s_httpd.dnsSocketCalls;
    s_nowMs += 999U;
    assert(!s_ctx.web.poll(s_nowMs));
    assert(!s_httpd.dnsOpen && (s_httpd.dnsSocketCalls == callsAfterClose));
    s_nowMs += 1U;
    assert(!s_ctx.web.poll(s_nowMs));
    assert(s_httpd.dnsOpen && (s_httpd.dnsSocketCalls == (callsAfterClose + 1)));

    // 8. F5：httpd_stop 失败时仍关闭 DNS 套接字；lwip_close 失败一次保留状态，再次停机关闭成功并可重新 init。
    s_httpd.failStop = true;
    s_httpd.failDnsCloseOnce = true;
    s_ctx.web.stopBoot();
    assert(s_httpd.dnsOpen); // close 失败保留句柄状态。
    s_ctx.web.stopBoot();
    assert(!s_httpd.dnsOpen); // 即使 httpd_stop 仍失败，DNS 套接字已关闭。
    s_httpd.failStop = false;
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();

    // 重新 bindStorage + init 验证关停后可再次完整启动。
    bindWebStorage();
    assert(fw::isOk(s_ctx.web.init()));
    assert(s_httpd.dnsOpen);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();

    // 9. F2：startDns 在 socket / fcntl / bind 任一环节失败时仅降级 DNS，不拆掉 Wi-Fi/httpd/302/option 114。
    for (int mode = 0; mode < 3; ++mode) {
        app::power::s_power_requests.releaseAction();
        s_httpd = MockHttpdState{};
        s_httpd.failDnsSocket = (mode == 0);
        s_httpd.failDnsFcntl = (mode == 1);
        s_httpd.failDnsBind = (mode == 2);
        bindWebStorage();
        assert(fw::isOk(s_ctx.web.init()));
        assert(!s_httpd.dnsOpen);
        assert(s_httpd.running && (s_httpd.dhcpsOptionCalls == 1) &&
               (findUri("/generate_204") != nullptr));
        s_ctx.web.stopBoot();
        s_ctx.web.unbindStorage();
    }
#else
    // Kconfig 关闭门户：不设 option 114、不开 DNS、不注册探测路径与 404 处理器（未知路径回默认 404）。
    assert(s_httpd.dhcpsOptionCalls == 0);
    assert((s_httpd.dnsSocketCalls == 0) && !s_httpd.dnsOpen);
    assert(s_httpd.uris.size() == 11U);
    assert(s_httpd.config.max_uri_handlers == 13U);
    assert(findUri("/ota") == nullptr && findUri("/ota/info") == nullptr);
    assert(s_httpd.err404Handler == nullptr);
    assert(findUri("/generate_204") == nullptr);

    // 关闭门户时 GET / 不做 Host 重定向。
    const auto *root = findUri("/");
    assert(root != nullptr);
    httpd_req_t req{};
    req.method = HTTP_GET;
    req.uri = "/";
    authenticateFixtureReq(req, *root);
    req.host = nullptr;
    assert(root->handler(&req) == ESP_OK);
    assert(s_httpd.lastRespBody == "<gz-ui>");

    s_ctx.web.stopBoot();
    assert(s_httpd.dnsCloseCalls == 0);
    s_ctx.web.unbindStorage();
#endif
}

#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
/** @brief 通过注册路由发起测试 POST。 @param contentType: 原始媒体类型头。 @retval HTTP 回调返回值。 */
[[nodiscard]] esp_err_t postOta(const char *contentType = "application/octet-stream")
{
    const auto *uri = findUri("/ota");
    assert(uri != nullptr && uri->method == HTTP_POST);
    httpd_req_t req{};
    authenticateFixtureReq(req, *uri);
    req.uri = uri->uri;
    req.sockfd = 1001;
    req.method = HTTP_POST;
    req.content_type = contentType;
    req.content_length = "289";
    req.content_len = app::web_ota::kHeaderBytes + 1U;
    return uri->handler(&req);
}

/** @brief 生成仅供主机替身读取的镜像头及一个正文数据字节。 @retval 测试字节数组。 */
[[nodiscard]] auto otaImage()
{
    std::array<char, app::web_ota::kHeaderBytes + 1U> image{};
    image.front() = static_cast<char>(app::web_ota::kImageMagic);
    const auto offset = app::web_ota::kAppDescOffset;
    const std::array magic{'\x32', '\x54', static_cast<char>(0xcd), static_cast<char>(0xab)};
    std::ranges::copy(magic, std::span{image}.subspan(offset).begin());
    std::memcpy(std::span{image}.subspan(app::web_ota::kVersionOffset).data(), "6.2", 3U);
    std::memcpy(std::span{image}.subspan(app::web_ota::kProjectOffset).data(), "rtk_main", 8U);
    return image;
}

/** @brief 验证 GET 字节协议及 POST 媒体类型边界。 */
void testOtaHttpContract()
{
    resetHarness();
    const auto *uri = findUri("/ota/info");
    assert(uri != nullptr && uri->method == HTTP_GET);
    httpd_req_t req{};
    authenticateFixtureReq(req, *uri);
    assert(uri->handler(&req) == ESP_OK);
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespType == "application/json");
    assert(
        s_httpd.lastRespBody ==
        R"({"running":"host-test","project":"rtk_main","part":"app0","state":"valid","other":"6.0","max":1966080,"busy":false,"git":"host-test","build":"1234abcd","other_build":"5634abcd"})");
    s_ota.otherReadable = false;
    assert(uri->handler(&req) == ESP_OK);
    assert(s_httpd.lastRespBody.find(R"("other":null)") != std::string::npos);
    assert(s_httpd.lastRespBody.find(R"("other_build":null)") != std::string::npos);

    assert(postOta("application/octet-streamX") == ESP_FAIL);
    const auto badImage = s_ctx.data.otaProgress.read();
    assert(badImage.phase == app::ota::OtaPhase::kFailed &&
           badImage.code == app::web_ota::UploadCode::kBadImage && badImage.receivedBytes == 0U);
    assert(s_ota.received == 0 && s_ota.wireReply.starts_with("HTTP/1.1 400 Bad Request\r\n"));
    assert(s_ota.wireReply.ends_with("\r\n\r\n"
                                     R"({"ok":false,"err":"bad_image"})"));

    // 空正文在进入接收后模拟 EOF，区分媒体类型是否已获准。
    simulateWifiEvent(WIFI_EVENT_AP_STACONNECTED);
    assert(postOta("\tAPPLICATION/Octet-Stream \t; charset=binary") == ESP_FAIL);
    assert(s_ota.received == 1);
    assert(s_ota.wireReply ==
           "HTTP/1.1 503 Service Unavailable\r\nContent-Type: application/json\r\n"
           "Content-Length: 28\r\nConnection: close\r\n\r\n"
           R"({"ok":false,"err":"aborted"})");
    assert(postOta("application/octet-stream \t") == ESP_FAIL);
    assert(s_ota.received == 2);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证 OTA 忙状态暂停空闲回落、拒绝 WS 变更，关机等待清理。 */
void testOtaQuiesceAndWebBusy()
{
    resetHarness();
    assert(simulateIdfV61WsHandshake(1004) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_httpd.sent.clear();

    const auto image = otaImage();
    s_ota.body = std::span{image}.first(app::web_ota::kHeaderBytes);
    s_ota.onReceive = [] {
        assert(app::ota::transferBusy() && s_ota.written == app::web_ota::kHeaderBytes);
        s_nowMs += 300000U; // 无站点且越过 idle 门槛。
        assert(simulateWsFrame(1004, HTTPD_WS_TYPE_TEXT, true,
                               R"({"t":"set","id":51,"key":"gnss.rate","value":"5"})") == ESP_OK);
        assert(simulateWsFrame(1004, HTTPD_WS_TYPE_TEXT, true,
                               R"({"t":"cmd","id":52,"name":"exit"})") == ESP_OK);
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        runPendingWork();
    };
    assert(postOta() == ESP_FAIL);
    for (const auto &sent : s_httpd.sent) {
        assert(sent.payload != R"({"t":"bye","reason":"idle"})");
    }
    assert(std::ranges::any_of(s_httpd.sent, [](const auto &sent) {
        return sent.payload == R"({"t":"ack","id":51,"ok":false,"err":"busy"})";
    }));
    assert(std::ranges::any_of(s_httpd.sent, [](const auto &sent) {
        return sent.payload == R"({"t":"ack","id":52,"ok":false,"err":"busy"})";
    }));
    // 消费失败回执，确认 idle 从本轮起重新计时。
    s_httpd.sent.clear();
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(std::ranges::none_of(s_httpd.sent, [](const auto &sent) {
        return sent.payload == R"({"t":"bye","reason":"idle"})";
    }));

    simulateWifiEvent(WIFI_EVENT_AP_STACONNECTED);
    s_ota = {};
    s_ota.body = std::span{image}.first(app::web_ota::kHeaderBytes);
    s_ota.onReceive = [] {
        assert(app::ota::transferBusy() && s_ota.receiveWaitS == 1);
        assert(app::power::s_power_requests.requestShutdown(app::board::BootMode::kNormal,
                                                            app::board::ShutdownReason::kKey));
        s_ctx.web.setPowerPaused(true);
        assert(!s_ctx.web.powerPauseDone() && s_httpd.wifiMode == WIFI_MODE_AP);
    };
    s_ota.backpressure = true;
    const auto before = s_nowMs;
    assert(postOta() == ESP_ERR_HTTPD_RESP_SEND);
    assert(s_nowMs - before == 1000U && s_ota.aborted == 1 && s_ota.bootPartition == nullptr &&
           s_ota.wireReply.empty() && !app::ota::transferBusy() && !s_ctx.web.powerPauseDone());
    runPendingWork();
    assert(s_ctx.web.powerPauseDone() && s_httpd.wifiMode == WIFI_MODE_NULL);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();

    resetHarness();
    simulateWifiEvent(WIFI_EVENT_AP_STACONNECTED);
    s_ota.onReceive = [] { simulateWifiEvent(WIFI_EVENT_AP_STADISCONNECTED); };
    s_ota.backpressure = true;
    assert(postOta() == ESP_FAIL && s_ota.aborted == 1 && s_ota.wireReply.empty());
    const auto interrupted = s_ctx.data.otaProgress.read();
    assert(interrupted.phase == app::ota::OtaPhase::kFailed &&
           interrupted.code == app::web_ota::UploadCode::kAborted);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();

    // 若上次的 OTA idle 标志残留，首轮 poll 会覆盖新服务的初始计时。
    resetHarness();
    assert(simulateIdfV61WsHandshake(1004) == ESP_OK);
    s_nowMs += 300000U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(std::ranges::any_of(s_httpd.sent, [](const auto &sent) {
        return sent.payload == R"({"t":"bye","reason":"idle"})";
    }));
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证 OTA 成功后 1500 ms 直接重启，以及服务重启清除待处理标志。 */
void testOtaReboot()
{
    resetHarness();
    const auto image = otaImage();
    s_ota.body = image;
    assert(postOta() == ESP_OK && s_ota.bootPartition == &kOtherSlot && s_ota.receiveWaitS == 5);
    assert(s_httpd.lastRespBody == R"({"ok":true,"ver":"6.2","reboot_ms":1500})");
    assert(app::ota::transferBusy());
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    s_nowMs += 1499U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    assert(s_rebootCalls == 0);
    s_catchReboot = true;
    if (setjmp(s_rebootJmp) == 0) {
        ++s_nowMs;
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        assert(false && "expected esp_restart");
    }
    s_catchReboot = false;
    assert(s_rebootCalls == 1 && s_lastWasRestart);
    app::ota::endOperation();
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();

    resetHarness();
    s_ota.body = image;
    assert(postOta() == ESP_OK);
    // 停止时尚未由 kLink 消费 httpd 的重启请求。
    app::ota::endOperation();
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
    resetHarness();
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    s_nowMs += 1500U;
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    assert(s_rebootCalls == 0);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 经真实 HTTP 回调核对快照顺序、一致字节数及 1%/200ms 限流。 */
void testOtaProgress()
{
    using app::ota::OtaPhase;
    resetHarness();
    s_ctx.data.uiEvents.setWakeHook(
        [](void *) noexcept { s_ota.snapshots.push_back(s_ctx.data.otaProgress.read()); }, nullptr);
    const auto image = otaImage();
    s_ota.body = image;
    s_ota.receiveChunkBytes = 1U;
    s_ota.receiveStepMs = 100U;
    assert(postOta() == ESP_OK);
    s_ctx.data.uiEvents.setWakeHook(nullptr, nullptr);

    const auto &frames = s_ota.snapshots;
    assert(frames.size() > 4U && frames.size() < image.size());
    assert(frames.front().phase == OtaPhase::kReceiving && frames.front().receivedBytes == 0U &&
           frames.front().totalBytes == image.size());
    assert(frames[1].receivedBytes == 2U && frames[1].percent() == 0U &&
           frames[1].changedMs - frames.front().changedMs == 200U);
    assert(frames[2].receivedBytes == 3U && frames[2].percent() == 1U);
    for (size_t i = 1U; i < frames.size() - 2U; ++i) {
        const auto &previous = frames[i - 1U];
        const auto &current = frames[i];
        assert(current.phase == OtaPhase::kReceiving && current.totalBytes == image.size());
        assert(current.receivedBytes > previous.receivedBytes);
        assert(current.percent() > previous.percent() ||
               current.changedMs - previous.changedMs >= 200U);
    }
    const auto &verifying = frames[frames.size() - 2U];
    assert(verifying.phase == OtaPhase::kVerifying && verifying.receivedBytes == image.size());
    assert(frames.back().phase == OtaPhase::kSuccess && frames.back().percent() == 100U);
    assert(frames.back().source == app::ota::Source::kWeb);
    app::ota::endOperation();
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 调用实际注册的手动切槽 HTTP 处理函数。 @retval HTTPD 应答结果。 */
esp_err_t postRollback()
{
    const auto *uri = findUri("/ota/rollback");
    assert(uri != nullptr && uri->method == HTTP_POST);
    httpd_req_t req{};
    authenticateFixtureReq(req, *uri);
    return uri->handler(&req);
}

/** @brief 验证手动切槽应答、忙状态、镜像验证与回执后重启。 */
void testOtaRollback()
{
    resetHarness();
    s_ota.otherReadable = false;
    assert(postRollback() == ESP_OK && s_httpd.lastRespStatus == "409 Conflict");
    assert(s_httpd.lastRespBody == R"({"ok":false,"err":"no_valid_other"})");
    assert(s_ota.bootPartition == nullptr);

    s_ota.otherReadable = true;
    app::ota::markOtherSlotDirty();
    assert(postRollback() == ESP_OK && s_httpd.lastRespStatus == "409 Conflict");
    assert(s_httpd.lastRespBody == R"({"ok":false,"err":"no_valid_other"})");
    assert(s_ota.bootPartition == nullptr);
    app::ota::clearOtherSlotDirty();

    assert(app::ota::beginOperation(app::ota::Operation::kUpload));
    assert(postRollback() == ESP_OK && s_httpd.lastRespStatus == "409 Conflict");
    assert(s_httpd.lastRespBody == R"({"ok":false,"err":"busy"})");
    app::ota::endOperation();

    s_ota.setBootErr = ESP_ERR_OTA_VALIDATE_FAILED;
    assert(postRollback() == ESP_OK && s_httpd.lastRespStatus == "409 Conflict");
    assert(s_httpd.lastRespBody == R"({"ok":false,"err":"no_valid_other"})");
    assert(s_ota.bootPartition == nullptr);
    s_ota.setBootErr = ESP_FAIL;
    assert(postRollback() == ESP_OK && s_httpd.lastRespStatus == "500 Internal Server Error");
    assert(s_httpd.lastRespBody == R"({"ok":false,"err":"flash"})");
    assert(s_ota.bootPartition == nullptr);

    s_ota.setBootErr = ESP_OK;
    s_ota.otherStateErr = ESP_ERR_NOT_FOUND;
    assert(postRollback() == ESP_OK && s_httpd.lastRespStatus == "200 OK");
    assert(s_httpd.lastRespType == "application/json");
    assert(s_httpd.lastRespBody == R"({"ok":true,"ver":"6.0","reboot_ms":1500})");
    assert(s_ota.bootPartition == &kOtherSlot && s_rebootCalls == 0);
    assert(postRollback() == ESP_OK && s_httpd.lastRespBody == R"({"ok":false,"err":"busy"})");
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    s_nowMs += app::web_ota::kRebootMs;
    s_catchReboot = true;
    if (setjmp(s_rebootJmp) == 0) {
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        assert(false && "expected esp_restart");
    }
    s_catchReboot = false;
    assert(s_rebootCalls == 1 && s_lastWasRestart);

    app::ota::endOperation();
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证 F-OTHER 另一槽版本抑制规则与 F-CONC 150 s 总时限清理。 */
void testOtaOtherSlotAndTotalTimeout()
{
    resetHarness();
    const auto *uri = findUri("/ota/info");
    assert(uri != nullptr);
    httpd_req_t req{};
    authenticateFixtureReq(req, *uri);
    esp_app_desc_t desc{};

    // 旧 bootloader 可以保有合法的 OTA 镜像而没有对应状态。
    s_ota.otherState = ESP_OTA_IMG_UNDEFINED;
    assert(app::ota::otherSlotVersion(&kOtherSlot, desc) == std::string_view{"6.0"});
    assert(uri->handler(&req) == ESP_OK);
    assert(s_httpd.lastRespBody.find(R"("other":"6.0")") != std::string::npos);

    // 4. 上传进入 esp_ota_begin 后中止：即使另一槽 otadata 仍为 VALID 且头可读，RAM 脏标志仍抑制版本。
    const auto image = otaImage();
    s_ota.body = std::span{image}.first(app::web_ota::kHeaderBytes);
    assert(postOta() == ESP_FAIL && s_ota.aborted == 1 && !app::ota::transferBusy());
    assert(!app::ota::otherSlotVersion(&kOtherSlot, desc).has_value());
    assert(uri->handler(&req) == ESP_OK);
    assert(s_httpd.lastRespBody.find(R"("other":null)") != std::string::npos);
    assert(s_httpd.lastRespBody.find(R"("other_build":null)") != std::string::npos);

    // 5. F-CONC：正文阶段总耗时达到 150 s 返回 408 timeout 并清理句柄与忙标志。
    s_ota.aborted = 0;
    s_ota.written = 0U;
    s_ota.wireReply.clear();
    s_ota.body = std::span{image}.first(app::web_ota::kHeaderBytes);
    s_ota.onReceive = [] { s_nowMs += app::web_ota::kTotalTimeoutMs; };
    assert(postOta() == ESP_FAIL && s_ota.aborted == 1 && !app::ota::transferBusy());
    assert(s_ota.wireReply.starts_with("HTTP/1.1 408 Request Timeout\r\n"));
    assert(s_ota.wireReply.ends_with("\r\n\r\n"
                                     R"({"ok":false,"err":"timeout"})"));
    assert(std::string_view{app::ota::lastUpload()} == "timeout");
    const auto timeout = s_ctx.data.otaProgress.read();
    assert(timeout.phase == app::ota::OtaPhase::kFailed &&
           timeout.code == app::web_ota::UploadCode::kTimeout &&
           timeout.receivedBytes == app::web_ota::kHeaderBytes);
    assert(!app::ota::otherSlotVersion(&kOtherSlot, desc).has_value());

    // 6. 后续上传成功提交后清除脏标志，恢复另一槽版本报告。
    s_ota.body = image;
    s_ota.written = 0U;
    assert(postOta() == ESP_OK && s_ota.bootPartition == &kOtherSlot);
    assert(app::ota::otherSlotVersion(&kOtherSlot, desc) == std::string_view{"6.0"});
    assert(uri->handler(&req) == ESP_OK);
    assert(s_httpd.lastRespBody.find(R"("other":"6.0")") != std::string::npos);

    app::ota::endOperation();
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}
#endif

/** @brief 验证网页读取实时 4G 状态并异步获取共享源表。 */
void testCellularStatusAndTable()
{
    resetHarness();
    s_ctx.data.netConfig.write({.enable = true, .available = true});
    cellular::LinkSnapshot link{.phase = cellular::Phase::kReady,
                                .sim = cellular::SimStatus::kReady,
                                .pdpUp = true,
                                .csq = 16U};
    std::memcpy(link.ip.data(), "10.0.0.2", sizeof("10.0.0.2"));
    s_ctx.data.netStatus.write(link);
    cellular::NtripConfig cfg{};
    std::memcpy(cfg.host.data(), "caster.example", sizeof("caster.example"));
    s_ctx.data.ntripConfig.write(cfg);
    // 源表由 kNet 异步完成，此替身只推进跨任务序号及结果快照。
    static constinit app::NetModule::Runtime s_runtime{};
    s_ctx.net.bindRuntime(s_runtime);
    assert(simulateIdfV61WsHandshake(1003) == ESP_OK);
    const auto round = [] {
        for (unsigned i = 0U; i < 3U; ++i) {
            static_cast<void>(s_ctx.web.poll(s_nowMs));
            runPendingWork();
        }
    };
    const auto saw = [](std::string_view fragment) {
        return std::ranges::any_of(s_httpd.sent, [&](const auto &frame) {
            return frame.payload.find(fragment) != std::string::npos;
        });
    };
    round();
    assert(saw(R"("ind.netlost.threshold_s":{"min":10,"max":3600})"));
    assert(saw(R"("spk.volume":{"min":0,"max":100})"));
    assert(saw(R"("ind.netlost.enable":)") && saw(R"("spk.mute_s":)"));
    assert(saw(R"("phase":"ready")") && saw(R"("sim":"ready")") && saw(R"("csq":16)") &&
           saw(R"("ip":"10.0.0.2")"));

    const auto fetch = [&](std::string_view msg) {
        s_httpd.sent.clear();
        assert(simulateWsFrame(1003, HTTPD_WS_TYPE_TEXT, true, msg) == ESP_OK);
        round();
    };
    fetch(R"({"t":"cmd","id":71,"name":"ntrip.table"})");
    assert(!saw(R"("id":71)") && s_runtime.tableSeq.load() == 1U);
    fetch(R"({"t":"cmd","id":72,"name":"ntrip.table"})");
    assert(saw(R"("id":72,"ok":false,"err":"busy")") && s_runtime.tableSeq.load() == 1U);

    s_runtime.ntrip.connect(true, false, s_nowMs);
    s_runtime.ntrip.opened(s_nowMs);
    const auto feed = [](std::string_view line) {
        const auto *bytes = reinterpret_cast<const uint8_t *>(line.data());
        assert(s_runtime.ntrip.receive({bytes, line.size()}, s_nowMs).empty());
    };
    feed("SOURCETABLE 200 OK\r\n");
    std::string expected = R"("id":71,"ok":true,"mounts":[)";
    for (unsigned i = 10U; i < 42U; ++i) {
        const std::string fullName = "CDEFGHIJKLMNOP" + std::to_string(i);
        feed("STR;" + fullName + ";metadata\r\n");
        expected += (i == 10U ? "\"" : ",\"") + fullName + "\"";
    }
    expected += ']';
    feed("ENDSOURCETABLE\r\n");
    assert(s_runtime.ntrip.tableDone());
    s_runtime.tableResultTicket = 1U;
    s_runtime.tableSeq.store(2U);
    round();
    assert(saw(expected));

    cellular::NtripMounts escapedNames{.count = 32U};
    for (auto &name : escapedNames.names) {
        name.fill('\\');
    }
    std::array<char, web::kMaxFrameBytes> encoded{};
    const auto packedSize = app::web_cfg::buildMountsAckFrame(72U, escapedNames, encoded);
    std::string packed = R"({"t":"ack","id":72,"ok":true,"mounts_b64":")";
    for (size_t i = 0U; i < 170U; ++i) {
        packed += "XFxc";
    }
    packed += R"(XFw="})";
    assert(std::string_view(encoded.data(), packedSize) == packed);

    link.csq = 99U;
    s_ctx.data.netStatus.write(link);
    s_nowMs += 1000U;
    round();
    assert(saw(R"("csq":99)")); // 未知 CSQ。
    fetch(R"({"t":"cmd","id":73,"name":"ntrip.table"})");
    assert(s_runtime.tableSeq.load() == 3U);
    s_nowMs += 31000U;
    round();
    assert(saw(R"("id":73,"ok":false,"err":"timeout")"));

    s_ctx.data.netStatus.write({});
    s_nowMs += 1000U;
    round();
    assert(saw(R"("phase":"off")") && saw(R"("ip":"--")"));
    fetch(R"({"t":"cmd","id":74,"name":"ntrip.table"})");
    assert(saw(R"("id":74,"ok":false,"err":"failed")"));
    assert(s_runtime.tableSeq.load() == 3U);
    // 合法的长身份与 caster 字段曾可在一帧内返回，增加告警设置后也不能使握手卡死。
    auto mqtt = s_ctx.data.mqttConfig.read();
    const auto fill = [](auto &field) {
        field.fill('a');
        field.back() = 0;
    };
    fill(mqtt.host);
    fill(mqtt.clientId);
    fill(mqtt.user);
    fill(cfg.host);
    s_ctx.data.mqttConfig.write(mqtt);
    s_ctx.data.ntripConfig.write(cfg);
    const auto len = app::web_cfg::buildConfigFrame(s_ctx.settings, encoded);
    const std::string_view config{encoded.data(), len};
    assert(len > 0U && config.find(R"("mqtt.client_id":"aaaa)") != std::string_view::npos);
    assert(config.find(R"("ntrip.host":"aaaa)") != std::string_view::npos);
    s_ctx.data.mqttConfig.write({});
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证 WebModule 的 status.mqtt 采样、5 s 计数节流与关键字段即时推送。 */
void testMqttStatusPushAndThrottle()
{
    resetHarness();
    app::NetConfigView netCfg{};
    netCfg.available = true;
    netCfg.enable = true;
    s_ctx.data.netConfig.write(netCfg);
    s_ctx.data.mqttConfig.write({.enable = true});
    s_ctx.data.mqttStatus.write({.state = app::mqtt::State::kOnline,
                                 .lastError = 0,
                                 .pubOk = 1U,
                                 .pubFail = 0U,
                                 .rxMsgs = 0U});
    s_ctx.data.mqttWarning.write({});

    const auto round = [&] {
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        runPendingWork();
    };
    const auto lastFramesContain = [&](size_t from, std::string_view needle) {
        for (size_t i = from; i < s_httpd.sent.size(); ++i) {
            if (s_httpd.sent[i].payload.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    };

    assert(simulateIdfV61WsHandshake(41) == ESP_OK);
    round();
    assert(lastFramesContain(
        0U, R"("mqtt":{"state":"online","err":0,"pub_ok":1,"pub_fail":0,"rx":0,"warn":0})"));

    // +1 s 仅计数器增长：应节流，且保留先前 mqtt 基线。
    size_t mark = s_httpd.sent.size();
    s_ctx.data.mqttStatus.write({.state = app::mqtt::State::kOnline,
                                 .lastError = 0,
                                 .pubOk = 2U,
                                 .pubFail = 0U,
                                 .rxMsgs = 1U});
    s_nowMs += 1000U;
    round();
    assert(!lastFramesContain(mark, R"("mqtt":)"));

    // 再过 4 s（总计满 5 s）：被节流的计数增量应随当拍 status 补发。
    mark = s_httpd.sent.size();
    s_nowMs += 4000U;
    round();
    assert(lastFramesContain(
        mark, R"("mqtt":{"state":"online","err":0,"pub_ok":2,"pub_fail":0,"rx":1,"warn":0})"));

    // +1 s 服务器报警 warn=1 到达：关键字段不受 5 s 节流，立即推送。
    mark = s_httpd.sent.size();
    s_ctx.data.mqttWarning.write({.receivedMs = s_nowMs, .value = 1U, .present = true});
    s_nowMs += 1000U;
    round();
    assert(lastFramesContain(mark, R"("warn":1)"));

    // 非蜂窝板不发 mqtt 分组。
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
    resetHarness();
    s_ctx.data.netConfig.write({.available = false});
    assert(simulateIdfV61WsHandshake(42) == ESP_OK);
    round();
    assert(!lastFramesContain(0U, R"("mqtt":)"));
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

constexpr int kFenceFd = 57;
constexpr std::string_view kFenceCaps =
    R"("fence":{"slots":10,"max_points":40,"types":16,"sounds":4})";

/** @brief 推进真实 kLink 网页模块与模拟 httpd。 */
void fenceWebRound()
{
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
}

/** @brief 通过真实 WS 接收、解析及发送路径执行一条命令。 @param request: 请求。 @param fd: WS 连接。 @retval 唯一命令应答。 */
std::string fenceCommand(std::string_view request, int fd = kFenceFd)
{
    const size_t before = s_httpd.sent.size();
    assert(simulateWsFrame(fd, HTTPD_WS_TYPE_TEXT, true, request) == ESP_OK);
    fenceWebRound();
    std::string response;
    for (size_t i = before; i < s_httpd.sent.size(); ++i) {
        const auto &payload = s_httpd.sent[i].payload;
        assert(payload.size() <= web::kMaxFrameBytes);
        if (s_httpd.sent[i].fd == fd && !payload.starts_with(R"({"t":"status")")) {
            assert(response.empty());
            response = payload;
        }
    }
    assert(!response.empty());
    return response;
}

/** @brief 建立测试用 40 点多边形。 @param slot: 要写入的槽。 @param name: 16 字节定长名称。 */
void seedWebFence(uint8_t slot, const std::array<char, app::fence::kNameBytes> &name)
{
    using namespace app::fence;
    std::array<uint8_t, kRecordBytes> record{};
    std::memcpy(record.data(), name.data(), name.size());
    record[16] = record[17] = record[18] = record[19] = record[20] = 1U;
    record[21] = kMaxPoints;
    for (size_t i = 0; i < kMaxPoints; ++i) {
        const double delta = double(i % 10U) * 0.01;
        constexpr double kLat = -89.0;
        constexpr double kLon = -179.0;
        const std::array lat{kLat, kLat + delta, kLat + 0.1, kLat + 0.1 - delta};
        const std::array lon{kLon + delta, kLon + 0.1, kLon + 0.1 - delta, kLon};
        auto bytes = std::span{record}.subspan(kHeadBytes + i * kPointBytes);
        writeCoordinate(bytes.first<8>(), lat[i / 10U]);
        writeCoordinate(bytes.subspan<8, 8>(), lon[i / 10U]);
    }
    FenceResult result{};
    assert(fw::isOk(s_ctx.fence.submit({Op::kPut, Src::kBt, slot, {}, record}, result)));
    assert(result.code == Code::kOk);
}

/** @brief 验证五槽分页、精确 1024 B 和历史名称导致的不可编码页。 */
void checkFenceListPages()
{
    using namespace app::fence;
    auto name = std::array<char, kNameBytes>{};
    for (uint8_t slot = 0U; slot < 5U; ++slot) {
        name.fill(static_cast<char>(slot + 1U)); // 1..5 的每字节必须展开为六字节。
        if (slot == 4U) {
            // 一个 ASCII 和四个引号共减少 21 B，使整帧精确达到 1024 B。
            name.front() = 'Z';
            std::fill_n(name.begin() + 1, 4U, '"');
        }
        seedWebFence(slot, name);
    }

    const std::string exact = fenceCommand(R"({"t":"cmd","id":65535,"name":"fence.list"})");
    assert(exact.size() == web::kMaxFrameBytes);
    std::array<web::JsonToken, 80> tokens{};
    web::JsonDoc doc{};
    assert(web::parseJson(exact, tokens, {}, doc) == web::JsonParseStatus::kOk);
    const auto items = doc.find("items");
    assert(doc.childCount(items) == 5U && doc.raw(doc.find("page")) == "0" &&
           doc.raw(doc.find("pages")) == "2" && doc.raw(doc.find("set_ver")) == "5");
    auto item = doc.firstChild(items);
    for (uint32_t i = 0U; i < 5U; ++i) {
        uint32_t slot{};
        assert(doc.readUInt32(doc.findChild(item, "slot"), slot) && slot == i);
        assert(doc.raw(doc.findChild(item, "n")) == "40");
        item = doc.nextSibling(item, items);
    }
    name.fill('\x05');
    seedWebFence(4U, name);
    assert(fenceCommand(R"({"t":"cmd","id":65535,"name":"fence.list"})") ==
           R"({"t":"ack","id":65535,"ok":false,"err":"failed"})");
    assert(
        fenceCommand(R"({"t":"cmd","id":2,"name":"fence.list","args":{"page":1}})") ==
        R"({"t":"fence.list","id":2,"set_ver":6,"page":1,"pages":2,"items":[{"slot":5,"ver":0,"n":0,"src":"boot"},{"slot":6,"ver":0,"n":0,"src":"boot"},{"slot":7,"ver":0,"n":0,"src":"boot"},{"slot":8,"ver":0,"n":0,"src":"boot"},{"slot":9,"ver":0,"n":0,"src":"boot"}]})");
    assert(fenceCommand(R"({"t":"cmd","id":2,"name":"fence.list","args":{"page":2}})") ==
           R"({"t":"ack","id":2,"ok":false,"err":"bad_value"})");
}

/** @brief 验证 40 个顶点按 16/16/8 返回，保持定点坐标值和顺序。 */
void checkFencePoints()
{
    constexpr std::array<std::string_view, 3> kPages{
        R"({"t":"cmd","id":3,"name":"fence.get","args":{"slot":0}})",
        R"({"t":"cmd","id":3,"name":"fence.get","args":{"slot":0,"page":1}})",
        R"({"t":"cmd","id":3,"name":"fence.get","args":{"slot":0,"page":2}})"};
    constexpr std::array kFirstLat{"-890000000", "-889400000", "-889200000"};
    constexpr std::array kFirstLon{"-1790000000", "-1789000000", "-1790000000"};
    for (size_t page = 0; page < kPages.size(); ++page) {
        const std::string frame = fenceCommand(kPages[page]);
        std::array<web::JsonToken, 65> tokens{};
        web::JsonDoc doc{};
        assert(web::parseJson(frame, tokens, {}, doc) == web::JsonParseStatus::kOk);
        assert(doc.equalsString(doc.find("t"), "fence.get") && doc.raw(doc.find("id")) == "3");
        assert(doc.raw(doc.find("slot")) == "0" && doc.raw(doc.find("ver")) == "1" &&
               doc.raw(doc.find("page")) == std::to_string(page) &&
               doc.raw(doc.find("pages")) == "3");
        const auto points = doc.find("pts");
        assert(doc.childCount(points) == (page < 2U ? 16U : 8U));
        const auto first = doc.firstChild(points);
        const auto lat = doc.firstChild(first);
        assert(doc.childCount(first) == 2U && doc.raw(lat) == kFirstLat[page] &&
               doc.raw(doc.nextSibling(lat, first)) == kFirstLon[page]);
    }
    assert(fenceCommand(R"({"t":"cmd","id":3,"name":"fence.get","args":{"slot":0,"page":3}})") ==
           R"({"t":"ack","id":3,"ok":false,"err":"bad_value"})");
    assert(fenceCommand(R"({"t":"cmd","id":3,"name":"fence.get","args":{"slot":5}})") ==
           R"({"t":"ack","id":3,"ok":false,"err":"not_found"})");
}

/** @brief 检查 Web 写操作产生的 MQTT 事件，确认后推进邮箱。 @param port: 围栏端口。 @param slot: 槽号。 @param ver: 槽版本。 @param setVer: 整套版本。 @param source: 当前校时来源。 */
void checkWebFenceEvent(const app::mqtt::FencePort &port, uint8_t slot, uint32_t ver,
                        uint32_t setVer,
                        app::fence::TimeSource source = app::fence::TimeSource::kHost)
{
    app::mqtt::DeviceState state{};
    app::mqtt::Event event{};
    app::fence::Stamp stamp{};
    port.snapshot(port.ctx, state, stamp, &event);
    assert(event.kind == app::mqtt::EventKind::kChanged && event.source == app::fence::Src::kWeb);
    assert(event.slot == slot && event.ver == ver && event.setVer == setVer &&
           state.setVer == setVer);
    assert(stamp.source == source);
    port.ackChanged(port.ctx, setVer);
}

/** @brief 验证围栏写入、冲突错误、写入门控以及 MQTT 槽位通知。 @param port: 围栏端口。 */
void checkFenceWrites(const app::mqtt::FencePort &port)
{
    port.connected(port.ctx);
    port.ackChanged(port.ctx, 6U); // 清除准备测试数据产生的通知。
    assert(app::store::closeWritesForErase());
    assert(fenceCommand(R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"en":0}})") ==
           R"({"t":"ack","id":4,"ok":false,"err":"busy"})");
    app::store::reopenWrites();
    nvs_shim_set_write_fail(ESP_FAIL);
    assert(fenceCommand(R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"en":0}})") ==
           R"({"t":"ack","id":4,"ok":false,"err":"failed"})");
    nvs_shim_set_write_fail(ESP_OK);
    assert(s_ctx.fence.store().setVer() == 6U);

    assert(
        fenceCommand(
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"name":"A\"南","led":0,"motor":0,"warn":2,"type":15}})") ==
        R"({"t":"ack","id":4,"ok":true,"ver":2,"set_ver":7})");
    checkWebFenceEvent(port, 0U, 2U, 7U);
    const auto listed = fenceCommand(R"({"t":"cmd","id":2,"name":"fence.list","args":{}})");
    assert(
        listed.find(
            R"({"slot":0,"ver":2,"name":"A\"南","en":1,"led":0,"beep":1,"motor":0,"warn":2,"type":15,"n":40,"src":"web"})") !=
        std::string::npos);
    assert(fenceCommand(
               R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":1,"name":"A\"\u5357"}})") ==
           R"({"t":"ack","id":4,"ok":false,"err":"dup_name"})");
    assert(fenceCommand(R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":9,"en":1}})") ==
           R"({"t":"ack","id":4,"ok":false,"err":"not_found"})");
    for (
        std::string_view bad : {
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"name":"\u0000A"}})",
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"name":" \t "}})",
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"name":" \u3000 "}})",
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"name":"12345678901234567"}})",
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"en":true}})",
            R"({"t":"cmd","id":4,"name":"fence.patch","args":{"slot":0,"future":1}})",
        }) {
        assert(fenceCommand(bad) == R"({"t":"ack","id":4,"ok":false,"err":"bad_value"})");
    }
    port.disconnect(port.ctx);
    assert(fenceCommand(R"({"t":"cmd","id":5,"name":"fence.del","args":{"slot":4}})") ==
           R"({"t":"ack","id":5,"ok":true,"ver":3,"set_ver":8})");
    port.connected(port.ctx);
    checkWebFenceEvent(port, 4U, 3U, 8U);
    assert(fenceCommand(R"({"t":"cmd","id":5,"name":"fence.del","args":{"slot":4}})") ==
           R"({"t":"ack","id":5,"ok":false,"err":"not_found"})");
    const auto tombstone =
        fenceCommand(R"({"t":"cmd","id":2,"name":"fence.list","args":{"page":0}})");
    assert(tombstone.find(R"({"slot":4,"ver":3,"n":0,"src":"web"})") != std::string::npos);
}

/** @brief 读取整个档案并验证所选类型的四个字段。 @param rev: 档案修订版。 @param type: 要验证的类型。 @param expected: 预期记录。 */
void checkFenceProfile(uint32_t rev, size_t type, std::string_view expected)
{
    const auto frame = fenceCommand(R"({"t":"cmd","id":7,"name":"alarm.profile.get"})");
    std::array<web::JsonToken, 88> tokens{};
    web::JsonDoc doc{};
    assert(web::parseJson(frame, tokens, {}, doc) == web::JsonParseStatus::kOk);
    assert(doc.equalsString(doc.find("t"), "alarm.profile") && doc.raw(doc.find("id")) == "7" &&
           doc.raw(doc.find("rev")) == std::to_string(rev));
    const auto items = doc.find("items");
    assert(doc.childCount(items) == app::fence::kTypes);
    auto row = doc.firstChild(items);
    for (size_t i = 0U; i < type; ++i) {
        row = doc.nextSibling(row, items);
    }
    assert(doc.raw(row) == expected);
}

/** @brief 验证 16 条日志容量、时间来源、写入方和最旧至最新顺序。 @param port: 围栏端口。 */
void checkFenceLogAndProfile(const app::mqtt::FencePort &port)
{
    checkFenceProfile(0U, 15U, "[1,0,-1,1]");
    assert(
        fenceCommand(
            R"({"t":"cmd","id":8,"name":"alarm.profile.set","args":{"type":15,"mode":3,"sound":0,"blink_ms":99,"motor":0}})") ==
        R"({"t":"ack","id":8,"ok":false,"err":"bad_value"})");
    for (uint32_t rev = 1U; rev <= 8U; ++rev) {
        const auto response = fenceCommand(
            R"({"t":"cmd","id":8,"name":"alarm.profile.set","args":{"type":15,"mode":3,"sound":0,"blink_ms":500,"motor":0}})");
        assert(response == R"({"t":"ack","id":8,"ok":true,"rev":)" + std::to_string(rev) + "}");
    }
    checkFenceProfile(8U, 15U, "[3,0,500,0]");
    app::mqtt::DeviceState state{};
    app::fence::Stamp stamp{};
    port.snapshot(port.ctx, state, stamp, nullptr);
    assert(state.profileRev == 8U && state.setVer == 8U);

    const auto frame = fenceCommand(R"({"t":"cmd","id":65535,"name":"fence.log"})");
    std::array<web::JsonToken, 136> tokens{};
    web::JsonDoc doc{};
    assert(web::parseJson(frame, tokens, {}, doc) == web::JsonParseStatus::kOk);
    const auto items = doc.find("items");
    assert(doc.childCount(items) == 16U);
    auto row = doc.firstChild(items);
    assert(doc.raw(row) == R"([1796282500,"browser","bt","put",0,1,0])");
    for (size_t i = 0; i < 6U; ++i) {
        row = doc.nextSibling(row, items);
    }
    assert(doc.raw(row) == R"([1796282500,"browser","web","patch",0,2,0])");
    for (size_t i = 6U; i < 15U; ++i) {
        row = doc.nextSibling(row, items);
    }
    assert(doc.raw(row) == R"([1796282500,"browser","web","profile",255,8,0])");
}

/** @brief 验证服务器和 GNSS 校时优先级，以及同一定位下档案变更立即刷新报警。 @param port: 围栏端口。 */
void checkFenceTimeAndAlarm(const app::mqtt::FencePort &port)
{
    constexpr auto kTimeSync =
        R"({"t":"cmd","id":1,"name":"time.sync","args":{"epoch_ms":1796282500000}})";
    app::mqtt::Exchange server{};
    server.reply.op = app::mqtt::Op::kCaps;
    server.timePresent = true;
    server.receivedMs = s_nowMs;
    server.epoch = 1796282504321ULL;
    assert(port.post(port.ctx, server));
    s_ctx.fence.poll(s_nowMs);
    assert(server.done.load() && server.reply.code == 0U);
    assert(fenceCommand(kTimeSync) == R"({"t":"ack","id":1,"ok":true,"ts_src":"server"})");

    app::mqtt::Exchange conflict{};
    conflict.reply.op = app::mqtt::Op::kProfileSet;
    conflict.edit = {app::fence::Op::kProfile, app::fence::Src::kMqtt, 0U, 2U};
    conflict.edit.profile.emplace();
    assert(port.post(port.ctx, conflict));
    s_ctx.fence.poll(s_nowMs);
    assert(conflict.done.load() && conflict.reply.code == 9U);
    const auto log = fenceCommand(R"({"t":"cmd","id":6,"name":"fence.log"})");
    assert(log.ends_with(R"([1796282504,"server","mqtt","reject",255,8,9]]})"));

    for (unsigned i = 0; i < 2U; ++i) {
        s_nowMs += 100U;
        app::data::GnssFix fix{};
        fix.fix = {.valid = true,
                   .utc = {.year = 2026, .month = 12, .day = 3},
                   .latE9 = -88950000000LL,
                   .lonE9 = -178950000000LL,
                   .updateMs = s_nowMs};
        s_ctx.data.gnssFix.write(fix);
        s_ctx.fence.poll(s_nowMs);
    }
    assert(s_ctx.fence.status().alarmState == 1U && s_ctx.fence.status().alarmSlot == 1U);
    assert(fenceCommand(kTimeSync) == R"({"t":"ack","id":1,"ok":true,"ts_src":"gnss"})");
    assert(
        fenceCommand(
            R"({"t":"cmd","id":8,"name":"alarm.profile.set","args":{"type":0,"mode":0,"sound":0,"blink_ms":-1,"motor":1}})") ==
        R"({"t":"ack","id":8,"ok":true,"rev":9})");
    s_ctx.fence.poll(s_nowMs);
    assert(s_ctx.fence.status().alarmState == 0U);
    s_nowMs += 1000U;
    s_httpd.sent.clear();
    fenceWebRound();
    assert(std::ranges::any_of(s_httpd.sent, [](const auto &frame) {
        return frame.payload.find(R"("fence":{"set_ver":8,"profile_rev":9,"alarm":0,"slot":-1})") !=
               std::string::npos;
    }));
    s_nowMs += 1000U;
    s_httpd.sent.clear();
    fenceWebRound();
    assert(std::ranges::none_of(s_httpd.sent, [](const auto &frame) {
        return frame.payload.find(R"("fence":)") != std::string::npos;
    }));
}

/** @brief 组装 fence.put 帧。 @param slot: 槽号。 @param page: 页号。 @param pages: 总页数。 @param pts: 顶点串。 @param metadata: 首页元数据。 @retval 请求帧。 */
std::string fencePutFrame(unsigned slot, unsigned page, unsigned pages, std::string_view pts,
                          std::string_view metadata = {})
{
    std::string frame = R"({"t":"cmd","id":90,"name":"fence.put","args":{"slot":)";
    frame += std::to_string(slot) + R"(,"page":)" + std::to_string(page) + R"(,"pages":)" +
             std::to_string(pages) + R"(,"pts":")" + std::string{pts} + '"';
    frame.append(metadata);
    frame += "}}";
    return frame;
}

/** @brief 验证 fence.put 单帧、跨页校验、NVS 版本推进和 MQTT 通知。 @param port: 围栏端口。 */
void checkFencePut(const app::mqtt::FencePort &port)
{
    using namespace app::fence;
    constexpr auto kMeta =
        R"(,"name":"Zone\u5357","en":1,"led":0,"beep":1,"motor":1,"warn":2,"type":15)";
    constexpr auto kTriangle = "312304000,-1214737000;312304500,-1214738000;312305000,-1214737000";
    constexpr auto kOk = R"({"t":"ack","id":90,"ok":true})";
    constexpr auto kBad = R"({"t":"ack","id":90,"ok":false,"err":"bad_value"})";
    const auto single = fencePutFrame(5, 0, 1, kTriangle, kMeta);
    assert(s_ctx.fence.publishedSetVersion() == 8U);
    port.disconnect(port.ctx); // 清除前一用例中的边界事件。
    port.connected(port.ctx);

    assert(app::store::closeWritesForErase());
    assert(fenceCommand(single) == R"({"t":"ack","id":90,"ok":false,"err":"busy"})");
    app::store::reopenWrites();
    nvs_shim_set_write_fail(ESP_FAIL);
    assert(fenceCommand(single) == R"({"t":"ack","id":90,"ok":false,"err":"failed"})");
    nvs_shim_set_write_fail(ESP_OK);
    assert(s_ctx.fence.store().setVer() == 8U);

    assert(fenceCommand(single) == R"({"t":"ack","id":90,"ok":true,"ver":1,"set_ver":9})");
    checkWebFenceEvent(port, 5U, 1U, 9U, TimeSource::kGnss);
    const auto listed =
        fenceCommand(R"({"t":"cmd","id":91,"name":"fence.list","args":{"page":1}})");
    assert(
        listed.find(
            R"({"slot":5,"ver":1,"name":"Zone南","en":1,"led":0,"beep":1,"motor":1,"warn":2,"type":15,"n":3,"src":"web"})") !=
        std::string::npos);
    assert(fenceCommand(fencePutFrame(6, 0, 1, kTriangle, kMeta)) ==
           R"({"t":"ack","id":90,"ok":false,"err":"dup_name"})");

    for (const auto pts : {"900000001,0;1,2;3,4", "1,-1800000001;1,2;3,4", "2147483648,0;1,2;3,4",
                           "1,2;3,4;1,2", "1,2;3,4", "1,2;3,4;5,6;", "1,2; 3,4;5,6", ""}) {
        assert(fenceCommand(fencePutFrame(5, 0, 1, pts, kMeta)) == kBad);
    }
    assert(fenceCommand(fencePutFrame(5, 0, 1, kTriangle)) == kBad);
    assert(fenceCommand(fencePutFrame(5, 0, 4, kTriangle, kMeta)) == kBad);
    assert(fenceCommand(fencePutFrame(10, 0, 1, kTriangle, kMeta)) == kBad);

    std::array<std::string, 3U> pts{};
    std::array<Point, kMaxPoints> expected{};
    for (size_t i = 0U; i < expected.size(); ++i) {
        // 每边 10 点，全部保持定点精度并覆盖负坐标。
        constexpr int32_t kSide = 1000;
        const int32_t delta = static_cast<int32_t>(i % 10U) * 100;
        const std::array lat{0, delta, kSide, kSide - delta};
        const std::array lon{delta, kSide, kSide - delta, 0};
        const Point p{-890000000 + lat[i / 10U], -1790000000 + lon[i / 10U]};
        expected[i] = p;
        auto &page = pts[i / 16U];
        if (!page.empty()) {
            page += ';';
        }
        page += std::to_string(p.lat) + ',' + std::to_string(p.lon);
    }
    const auto first = fencePutFrame(5, 0, 3, pts[0], kMeta);
    const auto second = fencePutFrame(5, 1, 3, pts[1]);
    const auto last = fencePutFrame(5, 2, 3, pts[2]);
    assert(fenceCommand(fencePutFrame(5, 0, 3, pts[0] + ";42,43", kMeta)) == kBad);
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(last) == kBad);
    assert(fenceCommand(second) == kBad); // 乱序已丢弃草稿。
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(fencePutFrame(6, 1, 3, pts[1])) == kBad);
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(fencePutFrame(5, 1, 2, pts[1])) == kBad);
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(fencePutFrame(5, 1, 3, pts[1], kMeta)) == kBad);

    constexpr int kOtherFd = kFenceFd + 1;
    assert(simulateIdfV61WsHandshake(kOtherFd) == ESP_OK);
    fenceWebRound();
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(second, kOtherFd) == kBad);
    assert(fenceCommand(second) == kBad);
    simulateWsClose(kOtherFd);

    assert(fenceCommand(first) == kOk);
    simulateWsClose(kFenceFd);
    fenceWebRound();
    assert(simulateIdfV61WsHandshake(kFenceFd) == ESP_OK);
    fenceWebRound();
    assert(fenceCommand(second) == kBad);
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(second) == kOk);
    assert(fenceCommand(fencePutFrame(5, 2, 3, pts[2] + ";42,43")) == kBad);
    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(second) == kOk);
    const auto repeated = pts[2].substr(0U, pts[2].rfind(';')) + ";-890000000,-1790000000";
    assert(fenceCommand(fencePutFrame(5, 2, 3, repeated)) == kBad);

    assert(fenceCommand(first) == kOk);
    assert(fenceCommand(second) == kOk);
    assert(fenceCommand(first) == kOk); // 新首页覆盖已收到第二页的草稿。
    assert(fenceCommand(second) == kOk);
    assert(s_ctx.fence.store().setVer() == 9U && s_ctx.fence.store().list()[5].count == 3U);
    app::mqtt::DeviceState device{};
    app::mqtt::Event event{};
    Stamp stamp{};
    port.snapshot(port.ctx, device, stamp, &event);
    assert(device.setVer == 9U && event.kind == app::mqtt::EventKind::kNone);
    assert(fenceCommand(last) == R"({"t":"ack","id":90,"ok":true,"ver":2,"set_ver":10})");
    assert(fenceCommand(last) == kBad);
    assert(s_ctx.fence.publishedSetVersion() == 10U);
    checkWebFenceEvent(port, 5U, 2U, 10U, TimeSource::kGnss);
    std::span<uint8_t> stored{};
    assert(fw::isOk(s_ctx.fence.get(5U, stored)));
    assert(stored.size() == kHeadBytes + kMaxPoints * kPointBytes);
    for (size_t i = 0U; i < expected.size(); ++i) {
        Point actual{};
        assert(readPoint(stored.subspan(kHeadBytes), i, actual) && actual == expected[i]);
    }
}

/** @brief 从 WS 握手到真实 Web、围栏、NVS、MQTT 邮箱验证围栏命令。 */
void testFenceWeb()
{
    resetHarness();
    s_ctx.data.gnssFix.write({});
    s_ctx.data.gnssCaps.write({});
    s_runFence = true;
    assert(fw::isOk(s_ctx.fence.init()) && fw::isOk(s_ctx.fence.start()));
    s_ctx.fence.poll(s_nowMs);
    assert(simulateIdfV61WsHandshake(kFenceFd) == ESP_OK);
    fenceWebRound();
    assert(s_httpd.sent.front().payload.find(kFenceCaps) != std::string::npos);
    assert(s_httpd.sent.back().payload.find(
               R"("fence":{"set_ver":0,"profile_rev":0,"alarm":2,"slot":-1})") !=
           std::string::npos);
    s_ctx.data.gnssCaps.write({.valid = true, .enabled = true});
    fenceWebRound();
    assert(s_httpd.sent.back().payload.starts_with(R"({"t":"caps")") &&
           s_httpd.sent.back().payload.find(kFenceCaps) != std::string::npos);

    for (std::string_view request : {
             R"({"t":"cmd","id":1,"name":"time.sync","args":{"epoch_ms":1704067199999}})",
             R"({"t":"cmd","id":1,"name":"time.sync","args":{"epoch_ms":3471292800000}})",
             R"({"t":"cmd","id":1,"name":"time.sync","args":{"epoch_ms":"1796282500000"}})",
         }) {
        assert(fenceCommand(request) == R"({"t":"ack","id":1,"ok":false,"err":"bad_value"})");
    }
    assert(fenceCommand(
               R"({"t":"cmd","id":1,"name":"time.sync","args":{"epoch_ms":1796282500000}})") ==
           R"({"t":"ack","id":1,"ok":true,"ts_src":"browser"})");
    auto port = s_ctx.fence.mqttPort();
    app::mqtt::DeviceState state{};
    app::fence::Stamp stamp{};
    port.snapshot(port.ctx, state, stamp, nullptr);
    assert(stamp.source == app::fence::TimeSource::kHost && stamp.ms == 1796282500000ULL);

    checkFenceListPages();
    checkFencePoints();
    checkFenceWrites(port);
    checkFenceLogAndProfile(port);
    checkFenceTimeAndAlarm(port);
    checkFencePut(port);
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
    s_runFence = false;
}

/** @brief 验证超限的完整 hello 按正常握手顺序补发 GNSS 能力。 */
void testFenceDeferredCaps()
{
    resetHarness();
    // 旧设置后端会把五组周期选项放进 caps，可以构造满载握手。
    s_ctx.settings.bindBackend({});
    settings::GnssCaps caps{.valid = true,
                            .enabled = true,
                            .pppSupported = true,
                            .navRateHz = 20U,
                            .navRatesHz = {1U, 2U, 5U, 10U, 20U},
                            .navRateCount = 5U,
                            .constMask = 0x1fU};
    for (auto &domain : caps.outPeriods) {
        for (size_t i = 0U; i < domain.values.size(); ++i) {
            domain.values[i] = static_cast<uint16_t>(65000U + i);
        }
        domain.count = static_cast<uint8_t>(domain.values.size());
        domain.supported = true;
    }
    s_ctx.data.gnssCaps.write(caps);
    auto sys = s_ctx.data.systemStatus.read();
    sys.deviceName.fill('"'); // 转义长度计入 hello 预算。
    sys.deviceName.back() = '\0';
    s_ctx.data.systemStatus.write(sys);
    assert(simulateIdfV61WsHandshake(kFenceFd) == ESP_OK);
    fenceWebRound();
    assert(s_httpd.sent.size() == 4U);
    const auto &hello = s_httpd.sent[0].payload;
    const auto &fullCaps = s_httpd.sent[1].payload;
    assert(hello.starts_with(R"({"t":"hello")") && hello.find(kFenceCaps) != std::string::npos);
    assert(hello.find(R"("gnss.rate":)") == std::string::npos);
    assert(fullCaps.starts_with(R"({"t":"caps")") &&
           fullCaps.find(kFenceCaps) != std::string::npos &&
           fullCaps.find(R"("gnss.rate":[1,2,5,10,20])") != std::string::npos);
    assert(s_httpd.sent[2].payload.starts_with(R"({"t":"config")"));
    assert(s_httpd.sent[3].payload.starts_with(R"({"t":"status")"));
    for (const auto &frame : s_httpd.sent) {
        assert(frame.payload.size() <= web::kMaxFrameBytes);
    }
    s_ctx.data.gnssCaps.write({});
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 经真实 HTTP 路由验证 CA 契约、超时后的再次成功导入和旧证书保留。 */
void testCaHttpContract()
{
    namespace ca = app::ca;
    resetHarness();
    ca::setTime(ca_fixture::kNow);
    esp_err_t lastRet = ESP_OK;
    size_t unread = 0;
    const auto call = [&](const char *url, httpd_method_t method, std::string_view body = {},
                          const char *sha = nullptr) {
        const auto *route =
            findUri(std::string_view{url}.substr(0, std::string_view{url}.find('?')));
        assert(route != nullptr && route->method == method);
        s_ca_body = body;
        s_ca_total = body.size();
        s_ca_sha = sha;
        httpd_req_t req{};
        req.method = method;
        req.uri = url;
        req.handle = &s_httpd;
        req.sockfd = kCaSocket;
        s_ca_receive_wait_ms = kCaDefaultReceiveWaitMs;
        authenticateFixtureReq(req, *route);
        req.content_len = body.size();
        lastRet = route->handler(&req);
        assert(s_httpd.lastRespType == "application/json");
        unread = s_ca_body.size();
        s_ca_body = {};
        s_ca_sha = nullptr;
    };
    const auto error = [](std::string_view status, std::string_view name, int code) {
        assert(s_httpd.lastRespStatus == status);
        assert(s_httpd.lastRespBody == "{\"ok\":false,\"err\":\"" + std::string{name} +
                                           "\",\"code\":" + std::to_string(code) + "}");
    };
    constexpr auto kInfo = "/ca/info?target=mqtt";
    constexpr auto kPost = "/ca?target=mqtt";
    constexpr auto kDelete = "/ca/delete?target=mqtt";
    constexpr auto kNone = R"({"ok":true,"target":"mqtt","state":"none"})";
    call(kInfo, HTTP_GET);
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == kNone);
    call(kDelete, HTTP_POST);
    error("404 Not Found", "not_found", 10);
    call("/ca/info?target=ftp", HTTP_GET);
    error("400 Bad Request", "target", 9);
    constexpr auto kBadTarget = "/ca?target=http&target=mqtt";
    call(kBadTarget, HTTP_POST, std::string(ca::kMaxPem, 'x'));
    error("400 Bad Request", "target", 9);
    assert(lastRet == ESP_OK && unread == 0U && s_ca_receive_wait_ms == kCaDefaultReceiveWaitMs);
    // 停传和每片耗时 600 ms 的慢传都必须在 1500 ms 内结束，随后可处理下一条请求。
    s_ca_trickle_step_ms = 600U;
    for (const auto wire : {CaWire::kStall, CaWire::kTrickle}) {
        s_ca_wire = wire;
        const auto before = s_nowMs;
        call(kBadTarget, HTTP_POST, ca_fixture::kValid);
        error("400 Bad Request", "target", 9);
        assert(lastRet == ESP_FAIL && unread > 0U && s_nowMs - before <= 1500U);
        s_ca_wire = CaWire::kNormal;
        call(kInfo, HTTP_GET);
        assert(lastRet == ESP_OK && s_httpd.lastRespStatus == "200 OK" &&
               s_httpd.lastRespBody == kNone);
    }
    s_ca_trickle_step_ms = 4000U;
    call(kPost, HTTP_POST);
    error("413 Payload Too Large", "size", 2);
    // 略超 4 KiB 且在 8 KiB 排空上限内的被拒正文先排空再回 413，避免客户端遇到 TCP RST。
    call(kPost, HTTP_POST, std::string(ca::kMaxPem + 1U, 'x'));
    error("413 Payload Too Large", "size", 2);
    assert(lastRet == ESP_OK && unread == 0U && s_ca_receive_wait_ms == kCaDefaultReceiveWaitMs);
    call(kPost, HTTP_POST, std::string(ca::kMaxPem * 2U, 'x'));
    error("413 Payload Too Large", "size", 2);
    assert(lastRet == ESP_OK && unread == 0U && s_ca_receive_wait_ms == kCaDefaultReceiveWaitMs);
    // 超过 8 KiB 排空上限的请求不再读取正文，回复 413 后关闭连接。
    call(kPost, HTTP_POST, std::string(ca::kMaxPem * 2U + 1U, 'x'));
    error("413 Payload Too Large", "size", 2);
    assert(lastRet == ESP_FAIL && unread == ca::kMaxPem * 2U + 1U);
    // busy 不能读取竞争请求的正文，也不能释放原上传的事务。
    const auto phoneBody = ca_fixture::kValid;
    assert(ca::begin(ca::Owner::kPhone, ca::Target::kNtrip, phoneBody.size(), s_nowMs) ==
           ca::Result::kOk);
    s_ca_wire = CaWire::kStall;
    const auto busyStarted = s_nowMs;
    call(kPost, HTTP_POST, ca_fixture::kValid);
    error("409 Conflict", "busy", 1);
    assert(lastRet == ESP_FAIL && unread == ca_fixture::kValid.size() && s_nowMs == busyStarted);
    s_ca_wire = CaWire::kNormal;
    const void *phoneData = phoneBody.data();
    const std::span phoneBytes{static_cast<const uint8_t *>(phoneData), phoneBody.size()};
    assert(ca::append(ca::Owner::kPhone, 0U, phoneBytes, s_nowMs) == ca::Result::kOk);
    assert(ca::seal(ca::Owner::kPhone, s_nowMs) == ca::Result::kOk);
    ca::Info phoneMeta{};
    assert(ca::finish(ca::time(), {}, nullptr, phoneMeta) == ca::Result::kOk);
    assert(phoneMeta.state == ca::State::kValid &&
           ca::erase(ca::Target::kNtrip) == ca::Result::kOk);
    call(kPost, HTTP_POST, "invalid PEM");
    error("400 Bad Request", "not_pem", 5);
    call(kPost, HTTP_POST, ca_fixture::kLeaf);
    error("400 Bad Request", "not_ca", 6);
    call(kPost, HTTP_POST, ca_fixture::kExpired);
    error("400 Bad Request", "expired", 7);
    call(kPost, HTTP_POST, ca_fixture::kValid, "wrong size");
    error("400 Bad Request", "digest", 4);
    assert(lastRet == ESP_OK && unread == 0U); // 摘要头格式错误：正文已排空。
    s_ca_wire = CaWire::kStall;
    const auto badHeaderStarted = s_nowMs;
    call(kPost, HTTP_POST, ca_fixture::kValid, "wrong size");
    error("400 Bad Request", "digest", 4);
    assert(lastRet == ESP_FAIL && unread > 0U && s_nowMs - badHeaderStarted <= 1500U);
    s_ca_wire = CaWire::kNormal;
    const std::string wrongHash(64U, '0');
    call(kPost, HTTP_POST, ca_fixture::kValid, wrongHash.c_str());
    error("400 Bad Request", "digest", 4);
    nvs_shim_set_write_fail(ESP_FAIL);
    call(kPost, HTTP_POST, ca_fixture::kValid);
    error("500 Internal Server Error", "storage", 8);
    nvs_shim_set_write_fail(ESP_OK);
    call(kPost, HTTP_POST, ca_fixture::kValid, ca_fixture::kValidSha);
    const auto expected =
        std::string{R"({"ok":true,"target":"mqtt","state":"valid","size":554,"sha256":")"} +
        ca_fixture::kValidSha + R"(","not_after":"2027-12-07","cn":"CA1 valid"})";
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == expected);
    call(kPost, HTTP_POST, ca_fixture::kValid, wrongHash.c_str());
    error("400 Bad Request", "digest", 4);
    // CN 全为控制字符：展示名被净化，应答仍是完整 200 JSON 而不是 500。
    call(kPost, HTTP_POST, ca_fixture::kCtrlCn);
    assert(s_httpd.lastRespStatus == "200 OK" &&
           s_httpd.lastRespBody.starts_with(R"({"ok":true,)") &&
           s_httpd.lastRespBody.find("\\u00") == std::string::npos);
    call(kPost, HTTP_POST, ca_fixture::kValid, ca_fixture::kValidSha);
    // 传输层故障：停顿和慢速都以 408 timeout 结束并释放上传槽；断线不应答也不误报 digest。
    for (const auto wire : {CaWire::kStall, CaWire::kTrickle}) {
        s_ca_wire = wire;
        const auto before = s_nowMs;
        call(kPost, HTTP_POST, ca_fixture::kValid);
        assert(s_nowMs - before < 20000U);
        error("408 Request Timeout", "timeout", 3);
        s_ca_wire = CaWire::kNormal;
        assert(ca::begin(ca::Owner::kPhone, ca::Target::kNtrip, 1, s_nowMs) == ca::Result::kOk);
        ca::cancel(ca::Owner::kPhone); // 槽位已释放，蓝牙事务可立即开始。
        call(kInfo, HTTP_GET);
        assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == expected);
        const auto chain = std::string{ca_fixture::kValid} + std::string{ca_fixture::kValid};
        call(kPost, HTTP_POST, chain);
        assert(lastRet == ESP_OK && s_httpd.lastRespStatus == "200 OK");
        const auto imported = s_httpd.lastRespBody;
        const auto prefix = std::string{R"({"ok":true,"target":"mqtt","state":"valid","size":)"} +
                            std::to_string(chain.size()) + ',';
        assert(imported.starts_with(prefix));
        call(kInfo, HTTP_GET);
        assert(s_httpd.lastRespBody == imported);
        call(kPost, HTTP_POST, ca_fixture::kValid, ca_fixture::kValidSha);
        assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == expected);
    }
    {
        s_httpd.lastRespStatus.clear();
        s_httpd.lastRespBody.clear();
        s_ca_wire = CaWire::kLost;
        const auto *route = findUri("/ca");
        s_ca_body = ca_fixture::kValid;
        s_ca_total = s_ca_body.size();
        httpd_req_t req{};
        req.method = HTTP_POST;
        req.uri = kPost;
        req.handle = &s_httpd;
        authenticateFixtureReq(req, *route);
        req.content_len = s_ca_body.size();
        assert(route->handler(&req) == ESP_FAIL);
        assert(s_httpd.lastRespStatus.empty() && s_httpd.lastRespBody.empty());
        s_ca_wire = CaWire::kNormal;
        s_ca_body = {};
        assert(ca::begin(ca::Owner::kPhone, ca::Target::kNtrip, 1, s_nowMs) == ca::Result::kOk);
        ca::cancel(ca::Owner::kPhone);
    }
    call(kInfo, HTTP_GET);
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == expected);
    // B16 / B17b：校验 httpd 5120 B 栈与解析期 408 处理器（仅 POST /ca 返回 CA JSON，其余回默认 408）。
    assert(s_httpd.config.stack_size == 5120U);
    assert(s_httpd.err408Handler != nullptr);
    auto check408 = [](httpd_method_t method, const char *uri, bool expectCaJson) {
        s_httpd.lastRespStatus.clear();
        s_httpd.lastRespType.clear();
        s_httpd.lastRespBody.clear();
        s_httpd.lastRespErrCode = -1;
        httpd_req_t req{};
        req.handle = &s_httpd;
        req.method = method;
        req.uri = uri;
        assert(s_httpd.err408Handler(&req, HTTPD_408_REQ_TIMEOUT) == ESP_FAIL);
        if (expectCaJson) {
            assert(s_httpd.lastRespErrCode == -1);
            assert(s_httpd.lastRespStatus == "408 Request Timeout");
            assert(s_httpd.lastRespType == "application/json");
            assert(s_httpd.lastRespBody == R"({"ok":false,"err":"timeout","code":3})");
        } else {
            assert(s_httpd.lastRespErrCode == static_cast<int>(HTTPD_408_REQ_TIMEOUT));
        }
    };
    check408(HTTP_POST, kPost, true);
    check408(HTTP_POST, "/ca", true);
    check408(HTTP_POST, kDelete, false);
    check408(HTTP_GET, kPost, false);
    check408(HTTP_POST, "/ota", false);
    check408(HTTP_GET, "", false);
    call(kInfo, HTTP_GET);
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == expected);
    call(kDelete, HTTP_POST);
    assert(s_httpd.lastRespStatus == "200 OK" &&
           s_httpd.lastRespBody == R"({"ok":true,"target":"mqtt"})");
    call(kInfo, HTTP_GET);
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.lastRespBody == kNone);
    ca::setTime({});
    s_ctx.web.stopBoot();
    s_ctx.web.unbindStorage();
}

/** @brief 验证全部路由的认证矩阵、限流、吊销及改密持久化。 @note 主机单线程。 */
void testWebAuthentication()
{
    using namespace app::web_auth;
    resetHarness(false, true, false);
    assert(authHttp("/") == ESP_OK && s_httpd.lastRespStatus == "302 Found");
    assert(s_httpd.lastRespLocation == "/login" && s_httpd.lastRespBody.empty());
    assert(s_httpd.lastRespCacheControl == "no-store");
    assert(authHttp("/login") == ESP_OK && s_httpd.lastRespBody == "<gz-login>");
    assert(s_httpd.lastRespType == "text/html; charset=utf-8" &&
           s_httpd.lastRespEncoding == "gzip" && s_httpd.lastRespCacheControl == "no-store");
#if defined(CONFIG_RTK_WIFI_CAPTIVE_PORTAL) && CONFIG_RTK_WIFI_CAPTIVE_PORTAL
    assert(authHttp("/login", {}, nullptr, "portal.example") == ESP_OK);
    assert(s_httpd.lastRespLocation == "http://192.168.10.12/login");
#endif
    assert(simulateIdfV61WsHandshake(1001, nullptr) == ESP_FAIL);
    const std::string unauthorizedClose{"\x11\x31", 2U};
    assert(s_httpd.sent.size() == 1U && s_httpd.sent.back().type == HTTPD_WS_TYPE_CLOSE &&
           s_httpd.sent.back().payload == unauthorizedClose);
    assert(s_webRuntime.ctrlMailbox.freeSlots() == app::WebModule::kCtrlMailboxCap);
    assert(std::ranges::none_of(s_webRuntime.httpdSessions,
                                [](const auto &slot) { return slot.active; }));

    const auto verify401 = [](const char *path, std::string_view body = {},
                              const char *cookie = nullptr) {
        assert(authHttp(path, body, cookie) == (body.empty() ? ESP_OK : ESP_FAIL));
        assert(s_httpd.lastRespStatus == "401 Unauthorized");
        assert(s_httpd.lastRespCacheControl == "no-store");
        assert(s_httpd.lastRespBody == R"({"ok":false,"err":"unauthorized"})");
    };
    verify401("/auth/me");
    verify401("/auth/password", R"({"old":"12345678","new":"changed password"})");
    verify401("/ca/info?target=mqtt");
    verify401("/ca?target=mqtt", "untouched PEM");
    verify401("/ca/delete?target=mqtt");
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    verify401("/ota/info");
    verify401("/ota", "untouched firmware");
    verify401("/ota/rollback");
    assert(s_ota.received == 0 && s_ota.written == 0U);
#endif

    assert(authHttp("/auth/login", std::string(kBodyMax + 1U, 'a')) == ESP_FAIL);
    assert(s_httpd.lastRespStatus == "413 Payload Too Large");
    for (uint32_t attempt = 1U; attempt <= AuthThrottle::kMaxFailures; ++attempt) {
        assert(authHttp("/auth/login", R"({"user":"admin","pass":"bad"})") == ESP_OK);
        assert(
            s_httpd.lastRespStatus ==
            (attempt < AuthThrottle::kMaxFailures ? "401 Unauthorized" : "429 Too Many Requests"));
    }
    assert(authHttp("/auth/login", kDefaultLogin) == ESP_FAIL && s_authBody == kDefaultLogin);
    assert(s_httpd.lastRespBody == R"({"ok":false,"err":"locked","retry_after":30})");
    // 另一来源 IP 不受 A 的锁定影响，从完整次数开始计。
    s_peerIpv4 = kPeerB;
    assert(authHttp("/auth/login", R"({"user":"admin","pass":"bad"})") == ESP_OK);
    assert(s_httpd.lastRespStatus == "401 Unauthorized" &&
           s_httpd.lastRespBody == R"({"ok":false,"err":"invalid_credentials","attempts_left":4})");
    // 取不到对端地址时落入共享未知槽，仍会被锁定。
    s_peerIpv4 = 0U;
    for (uint32_t attempt = 1U; attempt <= AuthThrottle::kMaxFailures; ++attempt) {
        assert(authHttp("/auth/login", R"({"user":"admin","pass":"bad"})") == ESP_OK);
    }
    assert(s_httpd.lastRespStatus == "429 Too Many Requests");
    assert(authHttp("/auth/login", kDefaultLogin) == ESP_FAIL &&
           s_httpd.lastRespStatus == "429 Too Many Requests");
    s_peerIpv4 = kPeerA;
    s_nowMs += AuthThrottle::kLockMs;
    const auto one = loginCookie();
    const auto two = loginCookie();
    assert(one != two && one.size() == kCookieName.size() + 1U + kTokenHexBytes);
    assert(authHttp("/", {}, one.c_str()) == ESP_OK && s_httpd.lastRespBody == "<gz-ui>");
    assert(authHttp("/login", {}, one.c_str()) == ESP_OK && s_httpd.lastRespLocation == "/");
    assert(authHttp("/auth/me", {}, one.c_str()) == ESP_OK);
    assert(s_httpd.lastRespBody ==
           R"({"ok":true,"user":"admin","default_pw":true,"safe_defaults":false})");
    assert(authHttp("/ca/info?target=mqtt", {}, one.c_str()) == ESP_OK &&
           s_httpd.lastRespStatus == "200 OK");
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    assert(authHttp("/ota/info", {}, one.c_str()) == ESP_OK && s_httpd.lastRespStatus == "200 OK");
#endif
    assert(simulateIdfV61WsHandshake(1001, one.c_str()) == ESP_OK);
    assert(simulateIdfV61WsHandshake(1002, two.c_str()) == ESP_OK);
    constexpr auto passwordChange = R"({"old":"12345678","new":"changed password"})";
    nvs_shim_set_write_fail(ESP_FAIL);
    assert(authHttp("/auth/password", passwordChange, one.c_str()) == ESP_OK);
    assert(s_httpd.lastRespStatus == "500 Internal Server Error" && s_httpd.requestedClose.empty());
    nvs_shim_set_write_fail(ESP_OK);
    // C04：恢复出厂关闭写入门时禁止写凭据，且不得改变内存凭据或撤销其他会话。
    assert(app::store::closeWritesForErase());
    assert(authHttp("/auth/password", passwordChange, one.c_str()) == ESP_OK);
    assert(s_httpd.lastRespStatus == "500 Internal Server Error" && s_httpd.requestedClose.empty());
    app::store::reopenWrites();
    assert(authHttp("/auth/password", passwordChange, one.c_str()) == ESP_OK);
    assert(s_httpd.lastRespStatus == "200 OK" && s_httpd.requestedClose == std::vector{1002});
    assert(s_httpd.lastRespCookie.ends_with("; Path=/; HttpOnly; SameSite=Strict"));
    const auto rotated = s_httpd.lastRespCookie.substr(0, one.size());
    assert(rotated != one && rotated != two);
    verify401("/auth/me", {}, one.c_str());
    verify401("/auth/me", {}, two.c_str());
    assert(authHttp("/auth/me", {}, rotated.c_str()) == ESP_OK &&
           s_httpd.lastRespBody.find(R"("default_pw":false)") != std::string::npos);
    assert(simulateWsFrame(1001, HTTPD_WS_TYPE_TEXT, true, R"({"t":"cmd","id":1,"name":"save"})") ==
           ESP_OK);
    assert(authHttp("/auth/logout", {}, rotated.c_str()) == ESP_OK);
    assert(s_httpd.requestedClose == (std::vector{1002, 1001}));
    assert(s_httpd.lastRespCookie == "rtk_sid=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    verify401("/auth/me", {}, rotated.c_str());
    assert(authHttp("/auth/logout") == ESP_OK && s_httpd.requestedClose.size() == 2U);
    s_ctx.web.stopBoot();

    resetHarness(false, true, false);
    assert(authHttp("/auth/login", kDefaultLogin) == ESP_OK &&
           s_httpd.lastRespStatus == "401 Unauthorized");
    static_cast<void>(loginCookie(R"({"user":"admin","pass":"changed password"})"));
    s_ctx.web.stopBoot();
    for (const bool safe : {true, false}) {
        resetHarness(safe, safe, false);
        // 覆盖 safeDefaults=true 与 userNvsReady=false 的独立分支。
        const auto defaults = loginCookie();
        assert(s_httpd.lastRespBody.find(R"("safe_defaults":true)") != std::string::npos);
        assert(authHttp("/auth/password", passwordChange, defaults.c_str()) == ESP_FAIL);
        assert(s_httpd.lastRespStatus == "403 Forbidden" &&
               s_httpd.lastRespBody == R"({"ok":false,"err":"safe_defaults"})");
        s_ctx.web.stopBoot();
    }

    nvs_handle_t nvs{};
    assert(nvs_store_open_cfg("auth", NVS_READWRITE, &nvs) == ESP_OK);
    constexpr uint8_t invalidRecord = 0U;
    assert(nvs_set_blob(nvs, "web", &invalidRecord, sizeof(invalidRecord)) == ESP_OK);
    assert(nvs_set_u8(nvs, "nav_act", 42U) == ESP_OK);
    assert(nvs_commit(nvs) == ESP_OK);
    nvs_close(nvs);
    // C06：检测到高版本布局时不得删除无法识别的 auth/web，且禁止覆盖改密。
    resetHarness(false, true, false, true);
    const auto newerCookie = loginCookie();
    assert(authHttp("/auth/password", passwordChange, newerCookie.c_str()) == ESP_FAIL);
    assert(s_httpd.lastRespStatus == "403 Forbidden" &&
           s_httpd.lastRespBody == R"({"ok":false,"err":"safe_defaults"})");
    assert(nvs_store_open_cfg("auth", NVS_READONLY, &nvs) == ESP_OK);
    size_t len = sizeof(invalidRecord);
    uint8_t preserved = 0xFFU;
    assert(nvs_get_blob(nvs, "web", &preserved, &len) == ESP_OK && len == 1U && preserved == 0U);
    nvs_close(nvs);
    s_ctx.web.stopBoot();

    resetHarness(false, true, false);
    static_cast<void>(loginCookie());
    assert(nvs_store_open_cfg("auth", NVS_READONLY, &nvs) == ESP_OK);
    len = 0U;
    assert(nvs_get_blob(nvs, "web", nullptr, &len) == ESP_ERR_NVS_NOT_FOUND);
    uint8_t activation = 0U;
    assert(nvs_get_u8(nvs, "nav_act", &activation) == ESP_OK && activation == 42U);
    nvs_close(nvs);
    s_ctx.web.stopBoot();
}

/** @brief 统一校验 Web 路由安全与预算契约：全受保护端点鉴权、超大拒收正文排空与 6× 控制字符防膨胀。 */
void testWebRouteContractMatrix()
{
    resetHarness(false, true, false);
    // 1. 所有受保护路由在无 Cookie 时必须拒绝：根页 302 跳转 /login，API 返回 401 JSON。
    assert(authHttp("/", {}) == ESP_OK && s_httpd.lastRespStatus == "302 Found" &&
           s_httpd.lastRespLocation == "/login");
    for (const char *api : {"/auth/me", "/ca/info?target=mqtt"}) {
        assert(authHttp(api, {}) == ESP_OK && s_httpd.lastRespStatus == "401 Unauthorized" &&
               s_httpd.lastRespBody.find("\"ok\":false") != std::string::npos);
    }
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    assert(authHttp("/ota/info", {}) == ESP_OK && s_httpd.lastRespStatus == "401 Unauthorized" &&
           s_httpd.lastRespBody.find("\"ok\":false") != std::string::npos);
#endif
    // 2. 登录端点拒绝超长正文（> kBodyMax）时返回 400 JSON 且不崩溃、不签发 Cookie。
    const std::string oversizedLogin(4096U, 'x');
    assert(authHttp("/auth/login", oversizedLogin) == ESP_FAIL ||
           s_httpd.lastRespStatus == "400 Bad Request" ||
           s_httpd.lastRespStatus == "413 Content Too Large");
    assert(s_httpd.lastRespCookie.empty());
    // 3. 登录后仍可正常访问受保护接口，说明拒收超长请求未污染认证状态或会话表。
    const auto cookie = loginCookie();
    assert(authHttp("/auth/me", {}, cookie.c_str()) == ESP_OK &&
           s_httpd.lastRespStatus == "200 OK");
    s_ctx.web.stopBoot();
}

/** @brief 校验 Web 工厂解锁失败节流（5 次锁定 30 s 返回 busy，期满恢复）与 StoreWriteGate 暂停位原子性。 */
void testUnlockThrottleAndWriteGatePause()
{
    // 1. StoreWriteGate: pausePowerSave 原子阻止新 WriteGuard；reopenWrites 不清除暂停位；resume 后恢复。
    app::store::resumePowerSave();
    app::store::reopenWrites();
    {
        app::store::WriteGuard g1;
        assert(g1.active() && app::store::inFlightWrites() == 1U);
        app::store::pausePowerSave();
        app::store::WriteGuard g2;
        assert(!g2.active() && app::store::inFlightWrites() == 1U);
    }
    assert(app::store::inFlightWrites() == 0U);
    app::store::reopenWrites();
    {
        app::store::WriteGuard g3;
        assert(!g3.active());
    }
    app::store::resumePowerSave();
    {
        app::store::WriteGuard g4;
        assert(g4.active() && app::store::inFlightWrites() == 1U);
    }
    assert(app::store::inFlightWrites() == 0U);

    // 2. Web WS unlock 节流：连续 5 次错口令返回 bad_value，第 6 次（即使口令正确）锁定返回 busy，30 s 后恢复。
    resetHarness();
    constexpr int kFd = 1008;
    assert(simulateIdfV61WsHandshake(kFd) == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    s_httpd.sent.clear();
    for (unsigned i = 1U; i <= app::web_auth::AuthThrottle::kMaxFailures; ++i) {
        const std::string req =
            R"({"t":"unlock","id":)" + std::to_string(i) + R"(,"token":"wrong"})";
        assert(simulateWsFrame(kFd, HTTPD_WS_TYPE_TEXT, true, req) == ESP_OK);
        static_cast<void>(s_ctx.web.poll(s_nowMs));
        runPendingWork();
        assert(!s_httpd.sent.empty() &&
               s_httpd.sent.back().payload.find(R"("err":"bad_value")") != std::string::npos);
    }
    // 锁定期内即使传入正确口令也必须拒绝（busy）。
    assert(simulateWsFrame(kFd, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":99,"token":"123456"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(s_httpd.sent.back().payload == R"({"t":"ack","id":99,"ok":false,"err":"busy"})");
    // 推进 30 s 锁定窗口期满后，正确口令恢复解锁（该轮 poll 可能伴随 1 Hz status 推送）。
    s_nowMs += app::web_auth::AuthThrottle::kLockMs;
    s_httpd.sent.clear();
    assert(simulateWsFrame(kFd, HTTPD_WS_TYPE_TEXT, true,
                           R"({"t":"unlock","id":100,"token":"123456"})") == ESP_OK);
    static_cast<void>(s_ctx.web.poll(s_nowMs));
    runPendingWork();
    assert(std::ranges::any_of(s_httpd.sent, [](const auto &frame) {
        return frame.payload == R"({"t":"ack","id":100,"ok":true})";
    }));
    s_ctx.web.stopBoot();
}

} // namespace

/**
 * @brief 运行真实 WebServer.cpp + WebModule.cpp 的 IDF v6.1 主机回归测试
 * @retval 0 全部通过
 * @note 主机单线程测试入口，支持 ASan/UBSan。
 */
int main()
{
    testHandshakeFaviconAndStopLifecycle();
    testFramingAndConfigBeforeAck();
    testSessionGenAndBackpressure();
    testHeapDiagnosticsAndFrameReserve();
    testTelemetrySubscriptions();
    testCompleteDiagArena();
    testTruncatedDiagArena();
    testRecoveryKeepsSoftAp();
    testIdleAbortAndExitGgaGate();
    testOledExit();
    testShutdownArbitrationAndSoftApResume();
    testCapsUpdates();
    testGnssCutoffRealBackend();
    testCellularStatusAndTable();
    testMqttStatusPushAndThrottle();
    testFenceWeb();
    testFenceDeferredCaps();
    testCaptivePortal();
    testAutoChannel();
    testCaHttpContract();
#if defined(CONFIG_RTK_OTA_ENABLE) && CONFIG_RTK_OTA_ENABLE
    testOtaHttpContract();
    testOtaQuiesceAndWebBusy();
    testOtaReboot();
    testOtaProgress();
    testOtaRollback();
    testOtaOtherSlotAndTotalTimeout();
#endif
    testWebAuthentication();
    testWebRouteContractMatrix();
    testUnlockThrottleAndWriteGatePause();
    std::puts("PASS web_module_check");
    return 0;
}
