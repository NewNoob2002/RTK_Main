// P2 4G 联网模块实现（ADR-0021 / N1）：UART1 驱动、PWREN 控制与关机参与者。
// net.* 持久化由 StorageModule 负责，kNet 读取设置快照并发布拨号结果。
// 线程：init 启动前单线程；wait/poll/onCommand 仅 kNet 执行器任务；
//       shutdownBegin/shutdownIsDone/shutdownTimeout/submitAt 可跨任务（仅原子量与单写者缓冲）。
// 堆档位：UART 启动期分配；MQTT UFS 缓存未命中时经 CA 模块限量借用证书。
#include "modules/net/NetModule.hpp"
#include "modules/net/NtripGga.hpp"

#include <algorithm>
#include <cinttypes>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <span>

#include "driver/gpio.h"
#include "driver/uart.h"
#if defined(ESP_PLATFORM)
#include "esp_intr_alloc.h" // 主机仿真无此头；仅 CONFIG_UART_ISR_IN_IRAM 时用到 ESP_INTR_FLAG_IRAM
#include "esp_timer.h"      // pollCellTime 取 64 位单调开机毫秒，与 SystemModule 的 CA 时间仲裁同源
#endif
#include "modules/system/UartIsrCore.hpp" // UART 中断绑 core1，避免 core0 射频临界区触发 FIFO 溢出
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "AppConfig.hpp"
#include "AppContext.hpp"
#include "board/BoardProfile.hpp"
#include "cellular/AtParse.hpp"
#include "cellular/Policy.hpp"
#include "def/IndicatorDef.hpp"
#include "def/NetDef.hpp"
#include "def/StorageDef.hpp"
#include "fw/Log.hpp"
#include "modules/ca/CaStore.hpp"
#include "modules/net/NetLog.hpp"
#include "modules/power/PowerModule.hpp"
#include "rtos/EspStatus.hpp"
#include "rtos/SpinLock.hpp"

#if defined(RTK_MQTT_CA_EMBEDDED) && RTK_MQTT_CA_EMBEDDED
// 链接器符号指向 CMake 已确认长度的只读 PEM，元素布局与 Flash 中的字节一致。
extern "C" const std::array<uint8_t, RTK_MQTT_CA_SIZE>
    kMqttCaStart asm("_binary_rtk_mqtt_ca_start");
#endif

namespace app {
namespace {

// 与 GnssModule/ConsoleUart 一致：CONFIG_UART_ISR_IN_IRAM=y 时显式传 ESP_INTR_FLAG_IRAM，避免 IDF 安装期补标志日志。
#if CONFIG_UART_ISR_IN_IRAM
constexpr int kUartIntrFlags = ESP_INTR_FLAG_IRAM;
#else
constexpr int kUartIntrFlags = 0;
#endif

constexpr uint32_t kBaudBoot = 115200U;
constexpr uint32_t kMqttConfigCoalesceMs = 1000U;
constexpr uint32_t kMqttPollMs = 50U;
constexpr uint32_t kNtripCaRetryMs = 1000U;
// EC600U +QSSLOPEN 结果 579：TLS 握手失败。2026-12-11 P2 台架（docs/reports/HIL-g3-ntrip-tls.md）
// 实测 CA 不符、主机名不符、对端为明文服务均为 579；端口拒绝与不可达为 566（TCP 连接失败）。
constexpr int32_t kQsslHandshakeFailed = 579;
constexpr uint32_t kNtripCaUploadMs = 3500U; // 模组文件命令超时 3 s，另留 UART 应答余量。
constexpr auto kNtripTlsUrcPrefixes = std::to_array<std::string_view>({"+QSSLOPEN:", "+QSSLURC:"});
constexpr uint32_t kNavStandbyMs = 5U * 60U * 1000U;
constexpr uint32_t kNavProbeQuietMs = 5000U; // LTE 页连续查询在退出待机后不能立即重新上电。
using Field = net_store::Field;

// kNet 独占，AT 空闲后才能修改路径。
constinit std::array<char, 32U> s_mqtt_ca_path{};

static_assert(mqtt::kRemoteAlarmTimeoutMs == indicator::kMaxDurationMs,
              "远程报警标志超时须与指示引擎安全超时一致");

#if RTK_GNSS_ENABLED
/** @brief 把 1e-9 度定点坐标四舍五入为 1e-7 度。 @param e9: 原始定点坐标。 @retval 1e-7 度定点值。 @note 纯函数。 */
int32_t roundE9ToE7(int64_t e9) noexcept
{
    constexpr int64_t kHalf = 50;
    constexpr int64_t kScale = 100;
    // 纬经度范围 [-180e9, 180e9]，除 100 后恒落在 int32_t 内。
    return static_cast<int32_t>((e9 >= 0 ? (e9 + kHalf) : (e9 - kHalf)) / kScale);
}
#endif

/** @brief 映射为 MQTT 定位字段。 @param data: 定位发布槽。 @retval 固定协议值。 @note kNet 读快照。 */
std::string_view mqttFix(const data::DataCenter &data) noexcept
{
#if RTK_GNSS_ENABLED
    const auto fix = data.gnssFix.read().fix;
    if (fix.valid) {
        switch (fix.quality) {
        case gnss::FixQuality::kRtkFixed:
            return "fixed";
        case gnss::FixQuality::kRtkFloat:
            return "float";
        case gnss::FixQuality::kDgps:
            return "dgps";
        case gnss::FixQuality::kUnknown:
        case gnss::FixQuality::kInvalid:
            return "none";
        default:
            return "single";
        }
    }
#else
    static_cast<void>(data);
#endif
    return "none";
}

/** @brief 汇总 MQTT 上行所需的设备状态快照（noinline 避免中间快照在 pollMqtt 栈帧中跨 poll 常驻）。
 * @param data: 数据中心快照源。 @param nowMs: 单调毫秒。 @retval 组装后的 MQTT 设备状态。 @note 仅 kNet。 */
[[gnu::noinline]] mqtt::DeviceState readMqttDeviceState(const data::DataCenter &data,
                                                        uint32_t nowMs) noexcept
{
    const uint8_t state = data.alarmState.read().state;
    const uint8_t alarm = state <= 2U ? state : 0U;
    const auto power = data.powerStatus.read();
    const auto netSnap = data.netStatus.read();
    const auto correction = data.rtcmSources.read().recentCorrection(nowMs);
    const bool netRtk = correction && correction->source == cellular::RtcmSource::kNtrip;
    constexpr uint8_t kMaxBatteryPct = 100U;
    constexpr uint8_t kMaxValidCsq = 31U;
    constexpr uint32_t kMsPerSec = 1000U;
    mqtt::DeviceState device{
        .fix = mqttFix(data),
        .alarm = alarm,
        .netRtk = netRtk,
        .soc = power.batteryPct <= kMaxBatteryPct ? std::optional{power.batteryPct} : std::nullopt,
        .charging = power.active ? std::optional{static_cast<bool>(power.charging)} : std::nullopt,
        .csq = netSnap.csq <= kMaxValidCsq ? std::optional{netSnap.csq} : std::nullopt,
        .uptimeS = nowMs / kMsPerSec,
    };
#if RTK_GNSS_ENABLED
    const auto gnssFix = data.gnssFix.read().fix;
    if (gnssFix.valid && device.fix != "none" && data.ggaAllowed()) {
        const int32_t latE7 = roundE9ToE7(gnssFix.latE9);
        const int32_t lonE7 = roundE9ToE7(gnssFix.lonE9);
        // 越界坐标会违反 v1.1 范围约束，保持 posValid=false 而不是发出非法包。
        if (mqtt::positionInRange(latE7, lonE7)) {
            device.posValid = true;
            device.latE7 = latE7;
            device.lonE7 = lonE7;
            device.altMm = gnssFix.altMm;
            device.sats = gnssFix.satsUsed;
        }
    }
#endif
    return device;
}

// kNet 独占：LTE、NTRIP、MQTT 与 HTTP 探测前缀合并后的 URC 表，init 填充后只读，须与 AtEngine 同寿命。
constexpr size_t kMaxUrcPrefixes = 24U;
constinit std::array<std::string_view, kMaxUrcPrefixes> s_urc_prefixes{};
constinit size_t s_urc_prefix_count = 0U;

/** @brief 从命令参数区读取 4 字节小端无符号整数。 @param args: 参数字节。 @param len: 参数长度。 @retval 解码值，不足 4 字节返回 0。 */
[[nodiscard]] uint32_t readCommandTokenLe32(std::span<const uint8_t> args, size_t len) noexcept
{
    constexpr size_t kByte3Index = 3U;
    constexpr unsigned kByte3Shift = 24U;
    if (len < sizeof(uint32_t) || args.size() < sizeof(uint32_t)) {
        return 0U;
    }
    return static_cast<uint32_t>(args[0]) | (static_cast<uint32_t>(args[1]) << 8U) |
           (static_cast<uint32_t>(args[2]) << 16U) |
           (static_cast<uint32_t>(args[kByte3Index]) << kByte3Shift);
}

/**
 * @brief HTTP 探测借用 ca/http 的 PEM
 * @param revision: 列表查询使用的版本
 * @param[out] pem: 借用的 PEM
 * @retval 借用结果
 * @note 仅 kNet，可阻塞于 NVS；须经 releaseHttpPem 归还。
 */
ca::Result acquireHttpPem(uint32_t revision, std::span<const uint8_t> &pem) noexcept
{
    return ca::acquirePem(ca::Target::kHttp, ca::Owner::kHttpProbe, revision, pem);
}

/**
 * @brief 归还 HTTP 探测借用的 PEM
 * @note 仅 kNet；只释放属于 kHttpProbe 的事务缓冲。
 */
void releaseHttpPem() noexcept
{
    ca::releasePem(ca::Owner::kHttpProbe);
}

/**
 * @brief 把框架状态码映射为模块结果码
 * @param s: 框架状态码
 * @retval 对应结果码；未映射值归为 kIoError
 * @note 纯函数，线程/ISR 安全。
 */
fw::Result toResult(fw::Status s) noexcept
{
    switch (s) {
    case fw::Status::kOk:
        return fw::Result::kOk;
    case fw::Status::kInvalidArg:
        return fw::Result::kInvalidArg;
    case fw::Status::kNoSpace:
        return fw::Result::kNoSpace;
    case fw::Status::kBusy:
        return fw::Result::kBusy;
    case fw::Status::kNotSupported:
        return fw::Result::kNotSupported;
    case fw::Status::kInvalidState:
        return fw::Result::kInvalidState;
    default:
        return fw::Result::kIoError;
    }
}

/**
 * @brief 取定长字段的文本视图
 * @param field: 以 0 结尾的字段
 * @retval 视图（不含结尾 0）
 * @note 纯函数，线程/ISR 安全。
 */
std::string_view fieldView(const Field &field) noexcept
{
    return std::string_view(field.data(), ::strnlen(field.data(), field.size()));
}

/**
 * @brief 把 UART 事件队列唤醒一次（事件类型无意义，wait() 会忽略）
 * @param queue: UART 事件队列句柄，可为 nullptr
 * @note 任意任务可调用，不阻塞。
 */
void wakeQueue(void *queue) noexcept
{
    if (queue == nullptr) {
        return;
    }
    const uart_event_t ev{.type = UART_EVENT_MAX, .size = 0U, .timeout_flag = false};
    static_cast<void>(xQueueSend(static_cast<QueueHandle_t>(queue), &ev, 0));
}

} // namespace

namespace {

/**
 * @brief 设置 PWREN 电平并记录失败
 * @param gpio: 板级表给出的 PWREN 引脚号（已核实为输出）
 * @param on: true=高电平
 * @retval true gpio_set_level 成功
 * @note 线程安全（单次 GPIO 写）；不分配堆，非 ISR。
 */
bool setPwren(int gpio, bool on) noexcept
{
    const esp_err_t err = gpio_set_level(static_cast<gpio_num_t>(gpio), on ? 1U : 0U);
    if (err != ESP_OK) {
        FW_LOGE(fw::TraceCat::kSys, "net: PWREN %s failed err=%d", on ? "high" : "low",
                static_cast<int>(err));
    }
    return err == ESP_OK;
}

} // namespace

/**
 * @brief LinkFsm 电源钩子：拉高/拉低 PWREN 并清 UART 输入
 * @param ctx: 回调上下文指针
 * @param on: true=上电，false=断电
 * @retval true GPIO 写成功（或板上无 PWREN 脚）；false gpio_set_level 失败
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。断电失败时 FSM 进入 kPowerFault 周期重试，
 *       不得宣告已断电；上电失败由 FSM 的探测超时/恢复阶梯兜底。
 */
bool NetModule::powerHook(void *ctx, bool on) noexcept
{
    const auto *self = static_cast<const NetModule *>(ctx);
    bool ok = true;
    if (self->pinsConfigured_ && self->pwrenGpio_ >= 0) {
        // 引脚号来自板级表，已核实为输出 GPIO；on 对应高电平（PWRKEY 已硬件接地）。
        ok = setPwren(self->pwrenGpio_, on);
        if ((self->rt_ != nullptr) && !on) {
            // 断电 GPIO 失败：FSM 进入 kPowerFault 重试，PW1 另走 onTimeout 硬切（r3 I5 / r4 R5）。
            self->rt_->pwrenFault.store(!ok, std::memory_order_release);
        }
    }
    if (self->rt_ != nullptr && self->rt_->uartInstalled) {
        // 断电/上电边界都丢弃 UART 接收残留，旧模块的字节不得进入下一轮会话（r4 R2）。
        static_cast<void>(uart_flush_input(static_cast<uart_port_t>(self->uartPort_)));
    }
    FW_LOGI(fw::TraceCat::kSys, "net: PWREN %s%s", on ? "high" : "low", ok ? "" : " FAILED");
    return ok;
}

/**
 * @brief LinkFsm 波特率钩子：切换 UART 波特率并清输入
 * @param ctx: 回调上下文指针
 * @param baud: 目标波特率
 * @retval true 成功/条件成立
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
bool NetModule::baudHook(void *ctx, uint32_t baud) noexcept
{
    const auto *self = static_cast<const NetModule *>(ctx);
    if (self->rt_ == nullptr || !self->rt_->uartInstalled) {
        return false;
    }
    const auto port = static_cast<uart_port_t>(self->uartPort_);
    // 波特率上限 460800，转换为 IDF 的 uint32 无损。
    const bool ok = uart_set_baudrate(port, baud) == ESP_OK;
    static_cast<void>(uart_flush_input(port));
    return ok;
}

/**
 * @brief AtEngine 写钩子：非阻塞写 UART，整次调用受“固定预算 + 线上时间”约束
 * @param ctx: 回调上下文指针
 * @param bytes: 待写字节
 * @retval true 全部写入且在预算内发送完成；超时或部分发送返回 false（引擎按写失败处理并重新同步）
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。TX 环形缓冲为 0 时 uart_write_bytes 会以
 *       portMAX_DELAY 等待 TX 锁与 FIFO 信号量（IDF v6.1 esp_driver_uart/src/uart.c:1646,1673），
 *       故改用只填空闲 FIFO 的 uart_tx_chars 循环，预算 = kWriteBaseMs + 字节数×10 位/波特率。
 */
bool NetModule::writeHook(void *ctx, std::span<const uint8_t> bytes) noexcept
{
    const auto *self = static_cast<const NetModule *>(ctx);
    if (self->rt_ == nullptr || !self->rt_->uartInstalled || bytes.empty()) {
        return false;
    }
    const auto port = static_cast<uart_port_t>(self->uartPort_);
    uint32_t baud = 0U;
    if ((uart_get_baudrate(port, &baud) != ESP_OK) || (baud == 0U)) {
        baud = cellular::kPolicy.bootBaud;
    }
    const uint64_t bits = static_cast<uint64_t>(bytes.size()) * 10ULL * 1000ULL;
    const auto wireMs = static_cast<uint32_t>((bits + baud - 1U) / baud) + 1U;
    const TickType_t budget = pdMS_TO_TICKS(kWriteBaseMs + wireMs) + 1U;
    const TickType_t start = xTaskGetTickCount();
    size_t sent = 0U;
    while (sent < bytes.size()) {
        // 每次写 FIFO 前（含首次与零进展后的重试）都先查截止：到期即停（r4 R7/r5 F6），
        // 返回 false 后引擎按写失败标记通道不可信并重新同步。
        if ((xTaskGetTickCount() - start) >= budget) {
            return false;
        }
        // IDF API 取 const char*：以只读字节视图转换。
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        const auto *chunk = reinterpret_cast<const char *>(bytes.subspan(sent).data());
        const int n = uart_tx_chars(port, chunk, static_cast<uint32_t>(bytes.size() - sent));
        if (n < 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
        if (sent < bytes.size()) {
            vTaskDelay(1);
        }
    }
    const TickType_t elapsed = xTaskGetTickCount() - start;
    if (elapsed >= budget) {
        return false;
    }
    return uart_wait_tx_done(port, budget - elapsed) == ESP_OK;
}

/**
 * @brief 合并 LTE、NTRIP、MQTT 与 HTTP 探测的 URC 前缀
 * @retval 静态合并表视图，生命周期为整个程序
 * @note 仅启动期 kNet 调用；表容量按各组前缀之和预留，超出的前缀会被丢弃。
 */
std::span<const std::string_view> NetModule::urcPrefixes() noexcept
{
    s_urc_prefix_count = 0U;
    for (const auto prefix : mqtt::Client::prefixes()) {
        if (s_urc_prefix_count < s_urc_prefixes.size()) {
            s_urc_prefixes[s_urc_prefix_count++] = prefix;
        }
    }
    for (const auto prefix : http::Probe::prefixes()) {
        if (s_urc_prefix_count < s_urc_prefixes.size()) {
            s_urc_prefixes[s_urc_prefix_count++] = prefix;
        }
    }
    for (const auto prefix : kNtripTlsUrcPrefixes) {
        if (s_urc_prefix_count < s_urc_prefixes.size()) {
            s_urc_prefixes[s_urc_prefix_count++] = prefix;
        }
    }
    return std::span<const std::string_view>{s_urc_prefixes}.first(s_urc_prefix_count);
}

/**
 * @brief AtEngine URC 钩子：转发给 LinkFsm
 * @param ctx: 回调上下文指针
 * @param line: 一行文本（不含换行）
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
void NetModule::urcHook(void *ctx, std::string_view line) noexcept
{
    const auto *self = static_cast<NetModule *>(ctx);
    const uint32_t now = rtos::nowMs();
    if (line.starts_with("+QMT")) {
        self->rt_->mqtt.onUrc(line, now);
    } else if (line.starts_with("+QHTTP")) {
        self->rt_->httpProbe.onUrc(line, now);
    } else {
        self->rt_->fsm.onUrc(line, now);
    }
}

/** @brief 接收槽位打开结果。 @param ctx: 模块。 @param id: 槽位。 @param ok: 打开成功。 @note 仅 kNet。 */
void NetModule::connOpened(void *ctx, uint8_t id, bool ok) noexcept
{
    auto &self = *static_cast<NetModule *>(ctx);
    auto &rt = *self.rt_;
    if (id == rt.ntripSlot) {
        self.ntrip_rtcm_peak_.discontinuity();
        if (ok) {
            // 首次打开及源表成功不打断独立的 MQTT 退避。opened 会清除旧错误。
            if (id == kStreamSlot && rt.ntrip.state() == cellular::NtripState::kError) {
                rt.mqtt.streamOpened();
            }
            rt.ntrip.opened(rtos::nowMs());
        } else {
            rt.ntrip.closed();
            // 打开失败通知发生在退避前，可区分 SSL 配置、握手与普通链路故障。
            if (rt.ntripSlotTls) {
                const auto issue = rt.fsm.snapshot(rtos::nowMs()).conn[id];
                if (cellular::LinkFsm::tlsConfigFailure(issue)) {
                    rt.ntrip.transportFailed(cellular::NtripError::kTlsSetup);
                } else if (issue.lastError == cellular::ConnError::kQiopenError &&
                           issue.lastErrorCode == kQsslHandshakeFailed) {
                    rt.ntrip.transportFailed(cellular::NtripError::kTlsHandshake);
                }
            }
        }
        rt.requestOffset = 0U;
        rt.requestSent = false;
    }
}

/** @brief 冻结已断开的会话。 @param ctx: 模块。 @param id: 槽位。 @note 仅 kNet。 */
void NetModule::connClosed(void *ctx, uint8_t id) noexcept
{
    auto &rt = *static_cast<NetModule *>(ctx)->rt_;
    if (id == rt.ntripSlot) {
        rt.ntrip.closed();
    }
    if (id == rt.txSlot) {
        rt.txSlot = kNoNtripSlot;
    }
}

/** @brief 解码响应并向 RTCM 仲裁提交数据块。 @param ctx: 模块。 @param id: 槽位。 @param data: 网络块。 @note 仅 kNet。 */
void NetModule::connData(void *ctx, uint8_t id, std::span<const uint8_t> data) noexcept
{
    auto &rt = *static_cast<NetModule *>(ctx)->rt_;
    if (id != rt.ntripSlot || !rt.requestSent) {
        return;
    }
    rt.ntrip.receive(
        data, rtos::nowMs(),
        [](void *owner, [[maybe_unused]] std::span<const uint8_t> body) noexcept {
            auto &module = *static_cast<NetModule *>(owner);
            auto &runtime = *module.rt_;
            const auto now = runtime.ntrip.lastDataMs();
            runtime.lastRtcm = now;
#if RTK_GNSS_ENABLED
            const auto &dc = module.context_->data;
            const auto accepted = module.context_->rtcmPipe.submit(
                cellular::RtcmSource::kNtrip, body, dc.gnssWorkMode.read().active, now);
            if (accepted == RtcmPipe::PushResult::kOk) {
                module.ntrip_rtcm_peak_.observe(body);
            } else {
                module.ntrip_rtcm_peak_.discontinuity();
            }
#endif
            auto status = module.context_->data.ntripStatus.read();
            status.bytes = runtime.ntrip.streamBytes();
            status.blocks = runtime.ntrip.streamBlocks();
            status.lastDataMs = now;
            status.state = runtime.ntrip.state();
            module.context_->data.ntripStatus.write(status);
            module.context_->data.uiEvents.notifyWake();
        },
        ctx);
}

/** @brief 释放发送缓冲，发送失败交给 L1。 @param ctx: 模块。 @param id: 槽位。 @param ok: 模块确认。 @note 仅 kNet。 */
void NetModule::connSendDone(void *ctx, uint8_t id, bool ok) noexcept
{
    auto &rt = *static_cast<NetModule *>(ctx)->rt_;
    if (id == rt.txSlot) {
        rt.txSlot = kNoNtripSlot;
        if (!ok && id == rt.ntripSlot) {
            rt.fsm.retryConn(id, rtos::nowMs());
        }
    }
}

/**
 * @brief 输出逐槽连接故障与当前 L1 退避
 * @param ctx: 未使用的回调上下文
 * @param id: 槽位
 * @param op: AT 命令或操作短名
 * @param issue: 故障快照
 * @note 仅 kNet 任务。
 */
void NetModule::connIssue(void * /*ctx*/, uint8_t id, const char *op,
                          const cellular::ConnSnapshot &issue) noexcept
{
    FW_LOGW(fw::TraceCat::kSys,
            "net: conn%u op=%s reason=%s code=%" PRId32 " fails=%u backoff_ms=%" PRIu32,
            static_cast<unsigned>(id), op, cellular::connErrorName(issue.lastError),
            issue.lastErrorCode, static_cast<unsigned>(issue.fails), issue.backoffRemainingMs);
}

/**
 * @brief 控制台 AT 响应行回调转发
 * @param ctx: 回调上下文指针
 * @param line: 一行文本（不含换行）
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
void NetModule::atLineThunk(void *ctx, std::string_view line) noexcept
{
    const auto *self = static_cast<const NetModule *>(ctx);
    self->rt_->mailbox.onLine(line);
    self->rt_->fsm.onDiagLine(line);
}

/**
 * @brief 控制台 AT 完成回调转发（按 token 丢弃过期结果）
 * @param ctx: 回调上下文指针
 * @param rsp: 命令响应
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
void NetModule::atDoneThunk(void *ctx, const cellular::AtResponse &rsp) noexcept
{
    static_cast<NetModule *>(ctx)->rt_->mailbox.onDone(rsp);
}

/**
 * @brief 关机参与者 begin：记录 PW1 传入的绝对截止时刻并置位关机请求，唤醒 kNet
 * @param stage: 关机阶段（本模块不区分，统一在 kQuiesce 处理）
 * @param deadlineMs: PW1 对本参与者的绝对截止时刻（rtos::nowMs 时基，0 表示未指定）
 * @param ctx: NetModule 实例指针
 * @note 由 PowerModule 任务调用，仅写原子量与投递唤醒事件；非 ISR，不分配堆，不阻塞。
 */
void NetModule::shutdownBegin(board::ShutdownStage stage, uint32_t deadlineMs, void *ctx) noexcept
{
    static_cast<void>(stage);
    const auto *self = static_cast<NetModule *>(ctx);
    if (self->rt_ == nullptr) {
        return;
    }
    self->rt_->shutdownDeadline.store((deadlineMs != 0U) ? deadlineMs : 1U,
                                      std::memory_order_release);
    self->rt_->shutdownReq.store(true, std::memory_order_release);
    wakeQueue(self->rt_->uartQueue); // kNet 可能正阻塞在长超时上：让它立刻起步，沿用同一截止时刻
}

/**
 * @brief 关机参与者 isDone：读取关机完成标志
 * @param ctx: NetModule 实例指针
 * @retval true 模块已断电或关机超时收尾完成
 * @note 由 PowerModule 任务调用，仅读原子量；非 ISR，不分配堆。
 */
bool NetModule::shutdownIsDone(void *ctx) noexcept
{
    const auto *self = static_cast<const NetModule *>(ctx);
    return (self->rt_ == nullptr) || self->rt_->shutdownDone.load(std::memory_order_acquire);
}

/**
 * @brief 关机参与者 onTimeout：PW1 有界等待到期仍未完成时，受控硬切 PWREN 兜底
 * @param ctx: NetModule 实例指针
 * @note 由 PowerModule 任务调用，只做一次 gpio_set_level（线程安全）；非 ISR，不分配堆，不阻塞。
 */
void NetModule::shutdownTimeout(void *ctx) noexcept
{
    const auto *self = static_cast<NetModule *>(ctx);
    if (self->rt_ == nullptr) {
        return;
    }
    if (!self->rt_->forceCutReq.exchange(true, std::memory_order_acq_rel)) {
        FW_LOGW(fw::TraceCat::kSys, "net: PW1 timeout, hard-cut PWREN");
    }
    // PW1 在参与者未完成期间每个周期重复调用：GPIO 写失败时下个周期自然重试。
    if (self->cutPower()) {
        self->rt_->pwrenFault.store(false, std::memory_order_release);
        // 先置清理标志再宣告完成：kNet 下一轮在 drainUart 之前结算引擎/邮箱并丢弃残留 RX（r5 F2）。
        self->rt_->cutCleanupPending.store(true, std::memory_order_release);
        self->rt_->shutdownDone.store(true, std::memory_order_release);
    }
}

/**
 * @brief 硬切 4G 电源：PWREN 拉低并检查返回值
 * @retval true 已成功拉低；false 无 PWREN 脚或 GPIO 写失败
 * @note 仅 kNet 任务调用；不分配堆。
 */
bool NetModule::cutPower() const noexcept
{
    if (!pinsConfigured_ || pwrenGpio_ < 0) {
        return true;
    }
    const esp_err_t err = gpio_set_level(static_cast<gpio_num_t>(pwrenGpio_), 0U);
    if (err != ESP_OK) {
        FW_LOGE(fw::TraceCat::kSys, "net: PWREN cut failed err=%d", static_cast<int>(err));
        return false;
    }
    return true;
}

fw::Result NetModule::init() noexcept
{
    if (initialized_) {
        return fw::Result::kInvalidState;
    }
    if (rt_ == nullptr) {
        return fw::Result::kOk; // 未分配运行态：不触碰 GPIO/UART
    }
    const board::Profile &profile = board::current();
    if (!board::hasFeature(profile, board::Feature::kCellular) || profile.cellular.uart < 0 ||
        profile.cellular.pwrenGpio < 0) {
        return fw::Result::kOk; // 板型不含 4G
    }
    uartPort_ = profile.cellular.uart;
    pwrenGpio_ = profile.cellular.pwrenGpio;
    pinsConfigured_ = true;
    rt_->enabled = context_->bootConfig.netEnable;
    static_cast<void>(context_->data.ntripConfig.read(rt_->configRev));
    static_cast<void>(context_->data.mqttConfig.read(rt_->mqttRev));
    rt_->mqtt.bindCaPort(mqtt::caPort());
    rt_->mqtt.bindCfgPort(mqtt::cfgPort());
    refreshMqttCa();
    if (!rt_->httpProbe.bindScratch(rt_->ntripTx)) {
        return fw::Result::kInvalidState;
    }
    const fw::Result uartResult = initUart();
    if (!fw::isOk(uartResult)) {
        return uartResult;
    }
    cellular::AtPort port;
    port.ctx = this;
    port.write = &NetModule::writeHook;
    port.onUrc = &NetModule::urcHook;
    port.urcPrefixes = urcPrefixes();
    rt_->engine.bind(port);
    rt_->engine.setDeadThreshold(cellular::kPolicy.deadTimeouts);
    cellular::LinkHooks hooks;
    hooks.ctx = this;
    hooks.setPower = &NetModule::powerHook;
    hooks.setBaud = &NetModule::baudHook;
    cellular::ConnEvents events;
    events.ctx = this;
    events.onOpened = &NetModule::connOpened;
    events.onClosed = &NetModule::connClosed;
    events.onData = &NetModule::connData;
    events.onSendDone = &NetModule::connSendDone;
    events.onIssue = &NetModule::connIssue;
    rt_->fsm.bind(rt_->engine, hooks, events);
    applyConfig();
    initialized_ = true;
    present_.store(true, std::memory_order_release);
    FW_LOGI(fw::TraceCat::kSys, "net: ready uart%d tx=%d rx=%d pwren=GPIO%d en=%d", uartPort_,
            profile.cellular.txGpio, profile.cellular.rxGpio, pwrenGpio_, rt_->enabled ? 1 : 0);
    return fw::Result::kOk;
}

fw::Result NetModule::initUart() noexcept
{
    const board::CellularPins &pins = board::current().cellular;
    const auto port = static_cast<uart_port_t>(uartPort_);
    // PWREN 先锁低再切输出，避免上电毛刺把模块意外拉起。
    const auto pwren = static_cast<gpio_num_t>(pwrenGpio_);
    esp_err_t err = gpio_set_level(pwren, 0U);
    if (err != ESP_OK) {
        return toResult(rtos::fromEspErr(err));
    }
    gpio_config_t pwrenCfg{};
    pwrenCfg.pin_bit_mask = 1ULL << static_cast<unsigned>(pwrenGpio_);
    pwrenCfg.mode = GPIO_MODE_OUTPUT;
    pwrenCfg.pull_up_en = GPIO_PULLUP_DISABLE;
    pwrenCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    pwrenCfg.intr_type = GPIO_INTR_DISABLE;
    err = gpio_config(&pwrenCfg);
    if (err != ESP_OK) {
        return toResult(rtos::fromEspErr(err));
    }
    QueueHandle_t queue = nullptr;
    err = uart_core::installOnCore1(port, static_cast<int>(kUartRxBufBytes),
                                    static_cast<int>(kUartTxBufBytes), kUartQueueLen, &queue,
                                    kUartIntrFlags);
    if (err != ESP_OK) {
        return toResult(rtos::fromEspErr(err));
    }
    rt_->uartInstalled = true;
    rt_->uartQueue = queue;
    const uart_config_t uartCfg{
        .baud_rate = static_cast<int>(kBaudBoot),
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0U,
        .rx_glitch_filt_thresh = 0U,
        .source_clk = UART_SCLK_DEFAULT,
        .flags = {},
    };
    err = uart_param_config(port, &uartCfg);
    if (err != ESP_OK) {
        return initFailed(toResult(rtos::fromEspErr(err)));
    }
    err = uart_set_pin(port, pins.txGpio, pins.rxGpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        return initFailed(toResult(rtos::fromEspErr(err)));
    }
    return fw::Result::kOk;
}

/**
 * @brief init 失败回滚：断电并释放 UART 驱动后返回原错误
 * @param cause: 触发回滚的错误码
 * @retval cause 原样返回
 * @note 仅启动期单线程调用；非 ISR。
 */
fw::Result NetModule::initFailed(fw::Result cause) noexcept
{
    static_cast<void>(stopBoot());
    return cause;
}

fw::Status NetModule::stopBoot() noexcept
{
    static_cast<void>(cutPower());
    if (initialized_) {
        rt_->engine.powerDown(rtos::nowMs());
        rt_->cellTime.reset(); // 引擎已结算旧命令，回调不再指向调度器
    }
    if (rt_ != nullptr && rt_->uartInstalled) {
        static_cast<void>(uart_driver_delete(static_cast<uart_port_t>(uartPort_)));
        rt_->uartInstalled = false;
        rt_->uartQueue = nullptr;
    }
    present_.store(false, std::memory_order_release);
    initialized_ = false;
    return fw::Status::kOk;
}

fw::Status NetModule::registerShutdown() noexcept
{
    if (!present() || shutdownRegistered_) {
        return fw::Status::kOk;
    }
    power::ShutdownParticipant entry;
    entry.name = "net_power";
    entry.begin = &NetModule::shutdownBegin;
    entry.isDone = &NetModule::shutdownIsDone;
    entry.userCtx = this;
    entry.onTimeout = &NetModule::shutdownTimeout;
    entry.stage = board::ShutdownStage::kQuiesce;
    entry.milestone = power::ShutdownMilestone::kNetPower;
    const fw::Status status = power::registerShutdownParticipant(entry);
    shutdownRegistered_ = fw::isOk(status);
    return status;
}

/**
 * @brief 将 StorageModule 提交的 APN 快照交给状态机。
 * @note 启动期及 kNet 任务，非 ISR。
 */
void NetModule::applyConfig() noexcept
{
    const uint32_t trialGeneration =
        rt_->mqtt.bearerTrialNeedsNet() ? rt_->mqtt.stagedGeneration() : 0U;
    ApnConfig cfg{};
    if (trialGeneration != 0U) {
        if (rt_->bearerApnGeneration == trialGeneration) {
            return;
        }
        cfg = context_->data.bearerApnCandidate.read();
        rt_->bearerApnGeneration = trialGeneration;
    } else {
        uint32_t revision = 0U;
        cfg = context_->data.apnConfig.read(revision);
        if (rt_->bearerApnGeneration == 0U && rt_->apnRev == revision) {
            return;
        }
        rt_->bearerApnGeneration = 0U;
        rt_->apnRev = revision;
    }
    const uint8_t auth =
        cfg.auth == kAutoApnAuth ? (fieldView(cfg.user).empty() ? 0U : 1U) : cfg.auth;
    rt_->fsm.setConfig(fieldView(cfg.apn), fieldView(cfg.user), fieldView(cfg.pass), auth,
                       cfg.configured);
}

void NetModule::onCommand(const fw::Command &cmd, fw::CommandResult &res) noexcept
{
    res.status = fw::Result::kOk;
    res.detail = 0;
    if (!initialized_ || rt_ == nullptr) {
        res.status = fw::Result::kInvalidState;
        return;
    }
    const uint32_t now = rtos::nowMs();
    switch (cmd.verb) {
    case static_cast<uint8_t>(NetVerb::kPowerOn):
        rt_->forcedOn = true;
        rt_->devOff = false;
        break;
    case static_cast<uint8_t>(NetVerb::kPowerOff):
        rt_->forcedOn = false;
        rt_->devOff = true;
        break;
    case static_cast<uint8_t>(NetVerb::kReset):
        if (!rt_->fsm.requestReset(now)) {
            res.status = fw::Result::kInvalidState;
        }
        break;
    case verb(NetVerb::kNtripConnect):
        rt_->ntrip.resetRetryWait();
        rt_->manualStop = false;
        break;
    case verb(NetVerb::kNtripDisconnect):
        rt_->ntrip.resetRetryWait();
        rt_->manualStop = true;
        stopNtrip();
        break;
    case verb(NetVerb::kMqttConnect):
        rt_->mqttManualStop = false;
        rt_->mqtt.reconnect();
        break;
    case verb(NetVerb::kMqttDisconnect):
        rt_->mqttManualStop = true;
        break;
    case verb(NetVerb::kNtripTable):
        static_cast<void>(requestTable());
        break;
    case verb(NetVerb::kHttpProbe):
        // args[0..3] 为小端请求令牌，与 data.httpRequest 的 token 配对，避免读到过期请求。
        startHttpProbe(now, readCommandTokenLe32(cmd.args, cmd.argLen), res);
        break;
    case verb(NetVerb::kHttpAbort):
        rt_->httpProbe.abort(now);
        publishHttp(now, true);
        break;
    default:
        res.status = fw::Result::kNotSupported;
        break;
    }
}

/**
 * @brief 按使能/低电量/关机状态更新上电策略（ADR-0021 §2.9）
 * @param requested: Storage 发布的开关请求
 * @param nowMs: 当前毫秒时间戳
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。低电量只禁止“新上电”，在线模块保持。
 */
void NetModule::updatePolicy(const NetConfigView &requested, uint32_t nowMs) noexcept
{
    Runtime &rt = *rt_;
    const bool changed = requested.enableRevision != rt.enableRevision;
    if (changed) {
        rt.enableRevision = requested.enableRevision;
        rt.forcedOn = false;
        rt.devOff = false;
    }
    rt.enabled = requested.enable;
    NetGateInput in;
    in.shutdown = rt.shutdownStarted || rt.shutdownReq.load(std::memory_order_acquire);
    const auto snapshot = context_->data.powerStatus.read();
    // simbat 退出也会递增会话号，仅在活动会话与快照一致时使用模拟值。
    const auto sim = power::simulatedBatterySession();
    const bool simulated =
        sim.pct != board::kBatteryPctUnknown && sim.session == snapshot.batterySimSession;
    in.batteryPct = simulated ? snapshot.batteryPct : snapshot.batteryRawPct;
    const NetGateDecision decision = rt.gate.update(in);
    const bool enabled = (rt.enabled || rt.forcedOn) && !rt.devOff && !in.shutdown;
    rt.fsm.setPowerAllowed(decision.powerAllowed);
    rt.fsm.setStartAllowed(decision.startAllowed);
    // 用户关闭 4G 时先给已打开的 QMT 会话一个有界的关闭机会。
    rt.fsm.setEnabled(enabled || (!in.shutdown && rt.fsm.configReady() && rt.mqtt.needsClose()));
    const bool probe = rt.mailbox.takeNavProbe();
    const bool freshProbe =
        probe && (!rt.navProbeSeen || nowMs - rt.lastNavProbeMs >= kNavProbeQuietMs);
    if (probe) {
        rt.lastNavProbeMs = nowMs;
        rt.navProbeSeen = true;
    }
    if (enabled || rt.devOff || !decision.powerAllowed || !requested.navProbeAllowed) {
        rt.standby = false;
    } else if (rt.standby) {
        // 五分钟小于半个 uint32_t 时钟周期，差值比较在回绕处保持正确。
        rt.standby = static_cast<int32_t>(nowMs - rt.standbyUntilMs) < 0;
    } else if (changed || (freshProbe && rt.fsm.canProbe(nowMs))) {
        rt.standby = true;
        rt.standbyUntilMs = nowMs + kNavStandbyMs;
    }
    rt.fsm.setStandby(rt.standby);
}

/**
 * @brief PW1 onTimeout 硬切 PWREN 成功后的清理：结算引擎/邮箱并丢弃 UART 残留
 * @param nowMs: 当前毫秒时间戳
 * @note 仅 kNet 执行器任务调用，须先于 drainUart/任何 RX 消费；与 FSM 断电同等清理：
 *       engine.powerDown 以 kAborted 结算在途/排队命令（邮箱经完成回调以 ABORTED 结算），再 uart_flush_input。
 *       PowerModule 线程只能置标志，不得碰引擎（r5 F2）。
 */
void NetModule::serviceCutCleanup(uint32_t nowMs) noexcept
{
    Runtime &rt = *rt_;
    if (!rt.cutCleanupPending.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    // 先标记中止：powerDown 以 kAborted 结算在途 QFUPL 时 onDone 会归还借用的 CA。
    rt.httpProbe.abort(nowMs);
    rt.engine.powerDown(nowMs);
    rt.cellTime.reset(); // 须在引擎结算旧命令之后，避免回调悬空
    if (rt.uartInstalled) {
        static_cast<void>(uart_flush_input(static_cast<uart_port_t>(uartPort_)));
        if (rt.uartQueue != nullptr) {
            xQueueReset(static_cast<QueueHandle_t>(rt.uartQueue));
        }
    }
}

/**
 * @brief 处理关机请求并上报完成；到 PW1 截止时刻仍未完成则硬切 PWREN
 * @param nowMs: 当前毫秒时间戳
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
void NetModule::serviceShutdown(uint32_t nowMs) noexcept
{
    Runtime &rt = *rt_;
    if (!rt.shutdownStarted && rt.shutdownReq.load(std::memory_order_acquire)) {
        rt.shutdownStarted = true;
        // 使用 PW1 传入的同一绝对截止时刻（kNet 晚起步也不重新计 2 s）；缺省时才从现在起算。
        uint32_t deadline = rt.shutdownDeadline.load(std::memory_order_acquire);
        if (deadline == 0U) {
            deadline = nowMs + cellular::kShutdownTotalMs;
        }
        rt.shutdownDeadlineMs = deadline;
        // 探测不参与关机排队：立即中止并归还 CA（AT 在途时由 onDone 归还），不占用关机预算。
        rt.httpProbe.abort(nowMs);
        // MQTT 使用同一个绝对截止，最多占 400 ms，给 LTE 关闭保留剩余预算。
        const auto left = static_cast<int32_t>(deadline - nowMs);
        rt.mqttQuiesceAt =
            nowMs +
            (left > 0 ? std::min(mqtt::kDisconnectBudgetMs, static_cast<uint32_t>(left)) : 0U);
    }
    if (!rt.shutdownStarted || rt.shutdownDone.load(std::memory_order_acquire)) {
        return;
    }
    if (!rt.shutdownFsmStarted && (!rt.mqtt.needsClose() || !rt.fsm.configReady() ||
                                   static_cast<int32_t>(nowMs - rt.mqttQuiesceAt) >= 0)) {
        rt.shutdownFsmStarted = true;
        rt.fsm.beginShutdown(nowMs, rt.shutdownDeadlineMs);
    }
    const bool fsmDone = rt.shutdownFsmStarted && rt.fsm.shutdownDone();
    const bool pastDeadline = static_cast<int32_t>(nowMs - rt.shutdownDeadlineMs) >= 0;
    const bool fault = rt.pwrenFault.load(std::memory_order_acquire);
    // FSM 正常收尾但最后一次拉低 PWREN 的 GPIO 调用失败：不得上报完成，立即重试硬切；
    // FSM 到点仍未完成（钩子被拖慢/任务饥饿）：板型受控硬切。成功后才上报完成。
    const bool needCut =
        fsmDone ? fault : (pastDeadline || rt.forceCutReq.load(std::memory_order_acquire));
    if (needCut) {
        if (cutPower()) {
            rt.pwrenFault.store(false, std::memory_order_release);
            rt.shutdownDone.store(true, std::memory_order_release);
            // 硬切成功后同样结算引擎在途命令并清空接收残留，下次上电从干净状态开始（r4 R2）。
            rt.httpProbe.abort(nowMs);
            rt.engine.powerDown(nowMs);
            rt.cellTime.reset(); // 须在引擎结算旧命令之后，避免回调悬空
            if (rt.uartInstalled) {
                static_cast<void>(uart_flush_input(static_cast<uart_port_t>(uartPort_)));
            }
        }
    } else if (fsmDone) {
        rt.shutdownDone.store(true, std::memory_order_release);
    }
}

namespace {

/**
 * @brief 判断链路相位是否允许调试 AT
 * @param phase: 当前链路相位
 * @retval true 同步完成之后（SimCheck/Register/PdpUp/Ready）；不含上/断电与同步中
 * @note 纯函数，线程/ISR 安全。
 */
bool diagPhaseAllowed(cellular::Phase phase) noexcept
{
    return (phase == cellular::Phase::kSimCheck) || (phase == cellular::Phase::kRegister) ||
           (phase == cellular::Phase::kPdpUp) || (phase == cellular::Phase::kReady);
}

} // namespace

/**
 * @brief 把控制台 AT 邮箱中的命令提交给引擎
 * @param nowMs: 当前毫秒时间戳
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
void NetModule::serviceAtMailbox(uint32_t nowMs) noexcept
{
    Runtime &rt = *rt_;
    std::string_view text;
    uint32_t token = 0U;
    std::string_view prefix;
    if (!rt.mailbox.take(text, token, prefix)) {
        return;
    }
    if (rt.standby || rt.shutdownStarted || rt.shutdownReq.load(std::memory_order_acquire) ||
        !diagPhaseAllowed(rt.fsm.phase())) {
        // 提交后模块已进入关机/断电重启/同步等相位：不再发往模块，直接以 ABORTED 结算（r3 I7）。
        cellular::AtResponse rsp;
        rsp.result = cellular::AtResult::kAborted;
        rsp.nowMs = nowMs;
        rsp.token = token;
        rt.mailbox.onDone(rsp);
        return;
    }
    cellular::AtCommand cmd;
    cmd.text = text;
    cmd.timeoutMs = cellular::at_timeout::kDebugDefault;
    cmd.onLine = &NetModule::atLineThunk;
    cmd.onDone = &NetModule::atDoneThunk;
    cmd.ctx = this;
    cmd.token = token;
    cmd.matchPrefix = prefix; // 同前缀 URC 与应答行按命令推导的前缀归属（裁决 r3 I2）
    if ((prefix == "+CEREG:") || (prefix == "+CREG:") || (prefix == "+CGREG:")) {
        cmd.match = &cellular::isRegQueryLine; // 与 FSM 同一规则：前缀 AND 查询形状（r5 F3）
    }
    if (!rt.engine.submit(cmd, nowMs)) {
        rt.mailbox.reject(); // 队列满：按 CAS 退回 kPending 或回收已被取消的请求
    }
}

fw::Status NetModule::submitAt(std::string_view text) noexcept
{
    if (!present() || rt_ == nullptr) {
        return fw::Status::kInvalidState;
    }
    if (rt_->shutdownReq.load(std::memory_order_acquire)) {
        return fw::Status::kInvalidState; // 关机开始后拒绝新 AT
    }
    // 只读 kNet 发布的原子镜像，不碰 FSM 的非原子成员。
    const auto phase =
        static_cast<cellular::Phase>(rt_->phaseMirror.load(std::memory_order_acquire));
    if (!diagPhaseAllowed(phase)) {
        return fw::Status::kInvalidState;
    }
    const fw::Status status = rt_->mailbox.submit(text);
    if (fw::isOk(status)) {
        wakeQueue(rt_->uartQueue); // 让 kNet 立刻取走，不必等下一个定时点
    }
    return status;
}

/**
 * @brief 读取 UART 并喂给 AtEngine
 * @param nowMs: 当前毫秒时间戳
 * @retval true 读满一块，可能仍有积压
 * @note 仅 kNet 执行器任务调用，非 ISR；不分配堆。
 */
bool NetModule::drainUart(uint32_t nowMs) noexcept
{
    Runtime &rt = *rt_;
    if (!rt.uartInstalled) {
        return false;
    }
    const auto port = static_cast<uart_port_t>(uartPort_);
    size_t buffered = 0U;
    if (uart_get_buffered_data_len(port, &buffered) == ESP_OK) {
        // 此读数受 UART RX 缓冲大小限制，转换到 32 位无损。
        recordPeak(uart_measurement_.hwm, static_cast<uint32_t>(buffered));
    }
    const int n = uart_read_bytes(port, rt.rxChunk.data(), rt.rxChunk.size(), 0);
    if (n <= 0) {
        return false;
    }
    const auto count = static_cast<size_t>(n);
    rt.engine.feed(std::span<const uint8_t>(rt.rxChunk.data(), count), nowMs);
    return count == rt.rxChunk.size(); // 读满一块说明还有积压
}

/**
 * @brief 判断蜂窝快照的显示字段是否变化。
 * @param last: 上一快照。
 * @param next: 本轮快照。
 * @retval OLED 需要刷新。
 * @note 纯函数，可跨任务调用。
 */
[[nodiscard]] static bool displayChanged(const cellular::LinkSnapshot &last,
                                         const cellular::LinkSnapshot &next) noexcept
{
    return last.phase != next.phase || last.sim != next.sim || last.reg != next.reg ||
           last.csq != next.csq || last.pdpUp != next.pdpUp || last.level != next.level ||
           last.recoveryCount != next.recoveryCount || last.imei != next.imei ||
           last.iccid != next.iccid || last.ip != next.ip;
}

void NetModule::stopNtrip() noexcept
{
    auto &rt = *rt_;
    if (rt.ntripSlot != kNoNtripSlot) {
        static_cast<void>(rt.fsm.closeConn(rt.ntripSlot));
    }
    rt.ntripSlot = kNoNtripSlot;
    rt.ntripSlotTls = false;
    rt.ntripSlotVerify = false;
    rt.ntrip.stop();
}

/** @brief 将定长配置字段解释为字符串。 @param field: 保持 NUL 结尾的文本。 @retval 文本视图。 */
template <size_t N> static std::string_view ntripField(const std::array<char, N> &field) noexcept
{
    return {field.data(), strnlen(field.data(), field.size())};
}

void NetModule::sendNtrip(uint32_t nowMs, const cellular::NtripConfig &cfg) noexcept
{
    auto &rt = *rt_;
    const uint8_t slot = rt.ntripSlot;
    if (rt.requestSent && rt.ntrip.state() == cellular::NtripState::kIdle) {
        stopNtrip();
        return;
    }
    // ntripTx 与 httpProbe 的暂存区共用：探测期间暂停 NTRIP 发送，终态后恢复。
    if (rt.txSlot != kNoNtripSlot || rt.httpProbe.holdsScratch() || !rt.fsm.connOpen(slot)) {
        return;
    }
    if (!rt.requestSent) {
        const cellular::NtripRequest request{ntripField(cfg.host),
                                             ntripField(cfg.mount),
                                             ntripField(cfg.user),
                                             ntripField(cfg.pass),
                                             cfg.port,
                                             rt.tableActive,
                                             appVersion(),
                                             cfg.rev2};
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): char 写入 uint8_t 对象表示。
        auto *text = reinterpret_cast<char *>(rt.ntripTx.data());
        const auto chars = std::span{text, rt.ntripTx.size()};
        const size_t len = cellular::makeNtripRequest(request, chars);
        // 两次发送之间 HTTP 可借用暂存区，因此按当前会话配置重新生成请求。
        if (len <= rt.requestOffset) {
            rt.ntrip.transportFailed(cellular::NtripError::kResponse);
            return;
        }
        const auto count = std::min<size_t>(len - rt.requestOffset, cellular::kSendChunkBytes);
        if (rt.fsm.sendConn(slot, std::span{rt.ntripTx}.subspan(rt.requestOffset, count), nowMs)) {
            rt.txSlot = slot;
            rt.requestOffset = static_cast<uint16_t>(rt.requestOffset + count); // 不超过 448 B。
            rt.requestSent = rt.requestOffset == len;
        }
        return;
    }
#if RTK_GNSS_ENABLED
    auto &data = context_->data;
    if (rt.ntrip.ggaDue(nowMs, cfg.ggaIntervalS, data.ggaAllowed())) {
        const auto gga = ntripGga(data, rt.ntripTx, nowMs);
        if (!gga.empty() && rt.fsm.sendConn(slot, gga, nowMs)) {
            rt.txSlot = slot;
            rt.ntrip.ggaSent(nowMs);
            rt.lastGga = nowMs;
            rt.ggaSent = true;
            auto status = data.ntripStatus.read();
            status.lastGgaMs = nowMs;
            status.ggaSent = true;
            data.ntripStatus.write(status);
            data.uiEvents.notifyWake();
        }
    }
#endif
}

bool NetModule::updateNtripConfig(uint32_t nowMs, uint32_t revision) noexcept
{
    auto &rt = *rt_;
    constexpr uint32_t kConfigCoalesceMs = 1000U;
    if (revision != rt.configRev) {
        rt.configRev = revision;
        rt.ntripConfigSince = nowMs;
        rt.configPending = true;
    }
    if (!rt.configPending) {
        return true;
    }
    if (nowMs - rt.ntripConfigSince < kConfigCoalesceMs) {
        return false;
    }
    rt.configPending = false;
    stopNtrip();
    rt.ntrip.connect(false, true, nowMs);
    rt.ntrip.stop();
    return true;
}

/** @brief 发布一次源表的终态，再释放槽位。 @param ticket: 请求序号。 @param error: 完成原因。 @note 仅 kNet。 */
void NetModule::finishTable(uint32_t ticket, cellular::NtripError error) noexcept
{
    auto &rt = *rt_;
    {
        const auto lock = rtos::spinLockOps(app::data::DataCenter::sharedMux());
        const fw::LockGuard guard(lock);
        rt.tableResultError = error;
        rt.tableResultTicket = ticket;
    }
    if (error == cellular::NtripError::kNone) {
        auto status = context_->data.ntripStatus.read();
        status.tableMounts = rt.ntrip.tableMountCount();
        status.tableSkippedLong = rt.ntrip.tableSkippedLong();
        status.tableSkippedInvalid = rt.ntrip.tableSkippedInvalid();
        context_->data.ntripStatus.write(status);
        FW_LOGI(fw::TraceCat::kSys,
                "ntrip: table done mounts=%" PRIu32 " skipped_long=%" PRIu32
                " skipped_invalid=%" PRIu32,
                status.tableMounts, status.tableSkippedLong, status.tableSkippedInvalid);
    } else {
        FW_LOGW(fw::TraceCat::kSys, "ntrip: table failed error=%s",
                cellular::ntripErrorName(error));
    }
    stopNtrip();
    rt.tableActive = false;
    rt.tableSeq.store(ticket + 1U, std::memory_order_release);
}

/** @brief 推进一次源表请求并结算终态。 @param nowMs: 单调时钟。 @param available: LTE 可用且已配置 caster。 @param configChanged: 本轮收到新的 NTRIP 配置。 @note 仅 kNet。 */
void NetModule::pollTable(uint32_t nowMs, bool available, bool configChanged) noexcept
{
    auto &rt = *rt_;
    const uint32_t ticket = rt.tableSeq.load(std::memory_order_acquire);
    if ((ticket & 1U) != 0U && !rt.tableActive) {
        {
            const auto lock = rtos::spinLockOps(app::data::DataCenter::sharedMux());
            const fw::LockGuard guard(lock);
            rt.tableResultTicket = 0U;
        }
        // 沿用拉表期间暂停串流的约定，源表使用独立槽位隔离迟到 URC。
        stopNtrip();
        rt.tableActive = true;
        rt.tableSinceMs = nowMs;
    }
    if (rt.tableActive) {
        const bool registered = rt.ntripSlot != kNoNtripSlot;
        if (!available || (registered && configChanged)) {
            finishTable(ticket, cellular::NtripError::kLink);
        } else if (registered &&
                   (rt.ntrip.tableDone() || rt.ntrip.error() != cellular::NtripError::kNone)) {
            finishTable(ticket, rt.ntrip.error());
        } else if (nowMs - rt.tableSinceMs >= cellular::kNtripSilenceMs) {
            finishTable(ticket, cellular::NtripError::kTimeout);
        }
    }
}

void NetModule::guardNtripTransport() noexcept
{
    const auto &rt = *rt_;
    if (rt.ntripSlot == kNoNtripSlot) {
        return;
    }
    const auto cfg = context_->data.ntripConfig.read();
    const bool tls = cfg.tls;
    const bool verify = tls && cfg.caCustom;
    if (tls != rt.ntripSlotTls || verify != rt.ntripSlotVerify) {
        stopNtrip();
    } else if (verify) {
        const auto ca = ca::slotCa(ca::Target::kNtrip);
        if (!ca::usable(ca.state) || ca.revision != rt.ntripCaRevision) {
            stopNtrip();
        }
    }
}

void NetModule::ntripCaLine(void *ctx, std::string_view line) noexcept
{
    if (!line.starts_with("+QFUPL:")) {
        return;
    }
    auto &rt = *static_cast<NetModule *>(ctx)->rt_;
    const auto fields = cellular::argsOf(line);
    const auto hex = cellular::fieldAt(fields, 1U);
    if (hex.empty()) {
        rt.ntripCaVerified = false;
        return;
    }
    uint16_t checksum = 0U;
    constexpr int kHexBase = 16;
    const auto [end, error] = std::from_chars(hex.begin(), hex.end(), checksum, kHexBase);
    int32_t size = 0;
    rt.ntripCaVerified = cellular::parseInt(cellular::fieldAt(fields, 0U), size) &&
                         size == rt.ntripCaSize && error == std::errc{} && end == hex.end() &&
                         checksum == rt.ntripCaChecksum;
}

void NetModule::ntripCaDone(void *ctx, const cellular::AtResponse &rsp) noexcept
{
    auto &rt = *static_cast<NetModule *>(ctx)->rt_;
    const bool ok = rsp.result == cellular::AtResult::kOk;
    if (rt.ntripCaStep == NtripCaStep::kUpload) {
        ca::releasePem(ca::Owner::kNtrip);
        if (ok && rt.ntripCaVerified) {
            rt.ntripCaStep = NtripCaStep::kReady;
            return;
        }
    } else if (ok || rsp.result == cellular::AtResult::kCmeError ||
               rsp.result == cellular::AtResult::kError) {
        // 首次写入时文件可能不存在。最终以 QFUPL 已确认且大小与校验和相符为准。
        rt.ntripCaStep = NtripCaStep::kUpload;
        return;
    }
    rt.ntripCaStep = NtripCaStep::kDelete;
    rt.ntripCaRetry = true;
    rt.ntripCaRetryAt = rsp.nowMs + kNtripCaRetryMs;
    rt.ntripCaFailed = rsp.result != cellular::AtResult::kAborted;
}

bool NetModule::prepareNtripCa(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    const auto meta = ca::slotCa(ca::Target::kNtrip);
    if (!ca::usable(meta.state) || meta.size == 0U) {
        rt.ntrip.transportFailed(cellular::NtripError::kTlsCa);
        return false;
    }
    if (rt.ntripCaStep == NtripCaStep::kReady && rt.ntripCaRevision == meta.revision) {
        return true; // UFS 在模块复位后仍在，SSL 配置和握手会重新执行。
    }
    if (rt.engine.busy() || rt.httpProbe.active() || !httpReady()) {
        return false;
    }
    if (rt.ntripCaRevision != meta.revision) {
        rt.ntripCaRevision = meta.revision;
        rt.ntripCaStep = NtripCaStep::kDelete;
        rt.ntripCaRetry = false;
        rt.ntripCaFailed = false;
    }
    if (rt.ntripCaRetry && static_cast<int32_t>(nowMs - rt.ntripCaRetryAt) < 0) {
        if (rt.ntripCaFailed) {
            rt.ntrip.transportFailed(cellular::NtripError::kTlsSetup);
        }
        return false;
    }
    rt.ntripCaRetry = false;
    rt.ntripCaFailed = false;
    if (rt.ntripCaStep == NtripCaStep::kDelete) {
        const cellular::AtCommand cmd{.text = "AT+QFDEL=\"UFS:ntrip.pem\"",
                                      .timeoutMs = cellular::at_timeout::kMedium,
                                      .onDone = &ntripCaDone,
                                      .ctx = this};
        // CA 准备属于建链阶段，重试时清除上一轮失败，保留认证失败计数。
        if (rt.engine.submit(cmd, nowMs)) {
            rt.ntrip.connect(rt.tableActive, false, nowMs);
        }
    } else {
        uploadNtripCa(nowMs, meta.revision, meta.size);
    }
    return false;
}

void NetModule::uploadNtripCa(uint32_t nowMs, uint32_t revision, uint16_t size) noexcept
{
    auto &rt = *rt_;
    // 仅在上传命令可提交时借用事务缓冲，完成回调释放。MQTT、HTTPS 与导入共用此所有权。
    std::span<const uint8_t> pem{};
    const auto result = ca::acquirePem(ca::Target::kNtrip, ca::Owner::kNtrip, revision, pem);
    if (result != ca::Result::kOk) {
        rt.ntripCaRetry = true;
        rt.ntripCaRetryAt = nowMs + kNtripCaRetryMs;
        if (result != ca::Result::kBusy && result != ca::Result::kTransaction) {
            rt.ntripCaFailed = true;
            rt.ntrip.transportFailed(cellular::NtripError::kTlsSetup);
        }
        return;
    }
    rt.ntripCaSize = size;
    unsigned checksum = 0U;
    for (size_t i = 0U; i < pem.size(); ++i) {
        checksum ^= static_cast<unsigned>(pem[i]) << (i % 2U == 0U ? 8U : 0U);
    }
    rt.ntripCaChecksum = static_cast<uint16_t>(checksum); // 每次异或均为 16 位。
    rt.ntripCaVerified = false;
    std::array<char, cellular::AtEngine::kCmdBytes> text{};
    std::snprintf(text.data(), text.size(), "AT+QFUPL=\"UFS:ntrip.pem\",%zu,3,0", pem.size());
    const cellular::AtCommand cmd{.text = text.data(),
                                  .timeoutMs = kNtripCaUploadMs,
                                  .onLine = &ntripCaLine,
                                  .onDone = &ntripCaDone,
                                  .ctx = this,
                                  .payload = pem};
    if (rt.engine.submit(cmd, nowMs)) {
        // 重试或配置合并可能在删除旧文件后重置会话，实际上传时重新标记建链。
        if (rt.ntrip.state() != cellular::NtripState::kConnecting) {
            rt.ntrip.connect(rt.tableActive, false, nowMs);
        }
    } else {
        ca::releasePem(ca::Owner::kNtrip);
        rt.ntripCaRetry = true;
        rt.ntripCaRetryAt = nowMs + kNtripCaRetryMs;
    }
}

/** @brief 复核定位并推进串流等待。 @param nowMs: 单调毫秒。 @param wantStream: 串流已启用。 @note 仅 kNet。 */
void NetModule::pollStreamWait(uint32_t nowMs, bool wantStream) noexcept
{
    auto &rt = *rt_;
    bool validGga = false;
#if RTK_GNSS_ENABLED
    const auto &data = context_->data;
    const auto stamp = data.gatedGgaMs.load(std::memory_order_acquire);
    rt.ntrip.noteGga(stamp);
    if (wantStream && (rt.ntrip.held() || rt.ntrip.state() == cellular::NtripState::kStreaming ||
                       rt.ntrip.state() == cellular::NtripState::kRequesting)) {
        // 发送缓冲可能仍由模组或 HTTP 探测持有。
        std::array<uint8_t, data::kGnssMaxQueryBytes> frame{};
        validGga = !ntripGga(context_->data, frame, nowMs).empty();
    }
#else
    static_cast<void>(wantStream);
#endif
    rt.ntrip.pollRetry(nowMs, validGga);
}

/** @brief 释放等待中的槽或交由 L1 重试。 @param nowMs: 单调毫秒。 @note 仅 kNet。 */
void NetModule::handleStreamError(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    // 拉表不受串流认证失败上限约束，由 pollTable 结算（复审 R10）。
    if (!rt.tableActive && (!rt.ntrip.retry() || rt.ntrip.held())) {
        static_cast<void>(rt.fsm.closeConn(rt.ntripSlot));
        rt.ntripSlot = kNoNtripSlot;
    } else if (rt.fsm.connOpen(rt.ntripSlot)) {
        rt.fsm.retryConn(rt.ntripSlot, nowMs);
    }
}

/** @brief 推进 NTRIP 拉表及流连接。 @param nowMs: 单调时钟。 @note 仅 kNet。 */
void NetModule::pollNtrip(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    const auto &data = context_->data;
    uint32_t revision = 0U;
    const auto cfg = data.ntripConfig.read(revision);
    const bool available = rt.enabled && !rt.devOff && !rt.shutdownStarted;
#if RTK_GNSS_ENABLED
    context_->rtcmPipe.configureSource(available ? cfg.source : cellular::RtcmSourceMode::kPhone,
                                       available && cfg.enable && !rt.manualStop, nowMs);
#endif
    pollTable(nowMs, available && cfg.host[0] != '\0', revision != rt.configRev);
    const bool configReady = updateNtripConfig(nowMs, revision);
    if (!available) {
        stopNtrip();
        return;
    }
    if (!configReady) {
        return;
    }
    const bool wantStream =
        cfg.enable && !rt.manualStop && rt.ntrip.retry() && cfg.mount[0] != '\0';
    pollStreamWait(nowMs, wantStream);
    const uint8_t slot = rt.tableActive ? kTableSlot : kStreamSlot;
    const bool error = rt.ntrip.state() == cellular::NtripState::kError;
    // openConn 仅接受 Idle；已登记的在途打开或 L1 退避由 FSM 继续推进。
    // kConnecting 也允许补登记：低电/配网停机时 FSM 会把待开槽静默回收为 Idle（N3 复审 R4）；
    // openConn 只接受 Idle，对在途打开/退避无副作用。
    const bool connecting = rt.ntrip.state() == cellular::NtripState::kConnecting;
    const bool wantsOpen = (rt.ntripSlot == kNoNtripSlot || error || connecting) &&
                           cfg.host[0] != '\0' &&
                           (rt.tableActive || (wantStream && !rt.ntrip.held()));
    // ca_custom=0 时仅加密不校验证书，无需上传 UFS:ntrip.pem。
    const bool verify = cfg.tls && cfg.caCustom;
    if (wantsOpen && verify && !prepareNtripCa(nowMs)) {
        if (rt.tableActive && rt.ntrip.error() != cellular::NtripError::kNone) {
            finishTable(rt.tableSeq.load(std::memory_order_acquire), rt.ntrip.error());
        }
        return;
    }
    if (wantsOpen && rt.fsm.openConn(slot, ntripField(cfg.host), cfg.port, cfg.tls, verify)) {
        rt.ntrip.connect(rt.tableActive, false, nowMs);
        rt.ntripSlot = slot;
        rt.ntripSlotTls = cfg.tls;
        rt.ntripSlotVerify = verify;
        rt.requestOffset = 0U;
        rt.requestSent = false;
    }
    if (rt.ntripSlot == kNoNtripSlot) {
        return;
    }
    static_cast<void>(rt.ntrip.expire(nowMs));
    if (rt.ntrip.state() == cellular::NtripState::kError) {
        handleStreamError(nowMs);
        return;
    }
    sendNtrip(nowMs, cfg);
}

namespace {
/** @brief 内嵌 CA 构建下自定义槽为空时仍视为具备 CA。 @param state: CA 槽状态。 @retval 实际可用于 TLS。 @note 纯函数。 */
[[nodiscard]] bool mqttCaActual(ca::State state) noexcept
{
#if defined(RTK_MQTT_CA_EMBEDDED) && RTK_MQTT_CA_EMBEDDED
    if (state == ca::State::kNone) {
        return true;
    }
#endif
    return ca::usable(state);
}

constexpr unsigned kMqttCaCloseTickShift = 6U;    ///< 窗口 tick = 64 ms
constexpr uint16_t kMqttCaCloseWindowTicks = 80U; ///< 约 5.1 s，防止异常卡死

/** @brief 把单调毫秒折成窗口 tick。 @param nowMs: 单调毫秒。 @retval 16 位 tick。 @note 纯函数。 */
[[nodiscard]] uint16_t mqttCaCloseTick(uint32_t nowMs) noexcept
{
    return static_cast<uint16_t>(nowMs >> kMqttCaCloseTickShift);
}
} // namespace

/**
 * @brief 按存储版本和时钟变化刷新 CA 元数据
 * @note 启动或 kNet，AT 空闲后改绑。仅 TLS 会话需因 CA 变化重连，明文 MQTT 只更新绑定；
 *       失效日志由 serviceMqttCaClose 在边沿记录，不依赖 AT 空闲。
 */
void NetModule::refreshMqttCa() noexcept
{
    auto &rt = *rt_;
    const auto meta = ca::mqttCa();
    const bool usable = ca::usable(meta.state);
    if (rt.engine.busy() || rt.mqtt.blocksCaRefresh() ||
        (rt.mqttCaBound && rt.mqttCaRev == meta.revision && rt.mqttCaUsable == usable)) {
        return;
    }
    rt.mqttCaRev = meta.revision;
    rt.mqttCaUsable = usable;
    rt.mqttCaActual = mqttCaActual(meta.state);
    rt.mqttCaBound = true;
    rt.mqtt.bindCa(nullptr, std::span<const uint8_t>{});
    if (usable) {
        constexpr int kHashPrefixChars = 16;
        const auto hex = ca::hexOf(meta.hash);
        std::snprintf(s_mqtt_ca_path.data(), s_mqtt_ca_path.size(), "UFS:n3a_%.*s.pem",
                      kHashPrefixChars, hex.data());
        rt.mqtt.bindCa(s_mqtt_ca_path.data(), {.acquire = &ca::acquireMqttPem,
                                               .release = &ca::releaseMqttPem,
                                               .revision = meta.revision,
                                               .size = meta.size});
    }
#if defined(RTK_MQTT_CA_EMBEDDED) && RTK_MQTT_CA_EMBEDDED
    if (meta.state == ca::State::kNone) {
        rt.mqtt.bindCa("UFS:n3a_" RTK_MQTT_CA_ID ".pem", kMqttCaStart);
    }
#endif
    const bool adopted = rt.mqtt.adoptCa(meta.hash);
    if (rt.mqtt.tlsActive() && (!adopted || !rt.mqttCaActual)) {
        rt.mqtt.reconnect();
    }
}

/**
 * @brief 观察 TLS 绑定失效并在 AT 空闲窗口抢先推进 MQTT 关闭
 * @param nowMs: 单调毫秒。
 * @retval true 本轮已提前执行 pollMqtt，调用方不得重复推进。
 * @note 仅 kNet，在 LinkFsm 轮询之前调用。持续非空 QIRD 会让 LinkFsm 在每次应答后立即排队下一次读，
 *       使 pollMqtt 之后永远看不到 AT 空闲；这里在引擎刚结算、尚未被 LinkFsm 再占用时先推进 MQTT。
 *       只有 TLS 会话实际失去可用 CA 才记日志并进入优先窗口，明文 MQTT 不受影响。
 */
bool NetModule::serviceMqttCaClose(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    const auto meta = ca::mqttCa();
    if (rt.mqttCaCloseDeadline == 0U && rt.mqttCaBound && rt.mqttCaActual &&
        !mqttCaActual(meta.state) && rt.mqtt.tlsActive()) {
        // 实际 CA 可用性只在失效边沿清零，之后由 refreshMqttCa 重新绑定时恢复；0 保留给“无窗口”。
        rt.mqttCaActual = false;
        rt.mqttCaCloseDeadline =
            static_cast<uint16_t>((mqttCaCloseTick(nowMs) + kMqttCaCloseWindowTicks) | 1U);
        FW_LOGW(fw::TraceCat::kSys, "mqtt: tls ca became unusable (%s), closing session",
                ca::nameOf(meta.state));
    }
    if (rt.mqttCaCloseDeadline == 0U) {
        return false;
    }
    // 回绕安全的有界窗口：会话已关闭或超时即恢复正常 NTRIP 读流。
    if (!rt.mqtt.tlsActive() ||
        static_cast<int16_t>(mqttCaCloseTick(nowMs) - rt.mqttCaCloseDeadline) >= 0) {
        rt.mqttCaCloseDeadline = 0U;
        return false;
    }
    if (rt.engine.busy()) {
        return false;
    }
    pollMqtt(nowMs);
    return true;
}

/** @brief 读取配置与快照并推进 MQTT，安排在已有 LTE/NTRIP 命令之后。 @param nowMs: 单调毫秒。 @note 仅 kNet。 */
void NetModule::pollMqtt(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    const auto &data = context_->data;
    refreshMqttCa();
    uint32_t revision = 0U;
    const auto cfg = data.mqttConfig.read(revision);
    if (revision != rt.mqttRev) {
        rt.mqttRev = revision;
        if (!rt.mqtt.bearerStagedActive()) {
            rt.mqttChangedAt = nowMs;
            rt.mqttConfigPending = true;
        }
    }
    if (rt.mqttConfigPending && !rt.mqtt.bearerStagedActive() &&
        nowMs - rt.mqttChangedAt >= kMqttConfigCoalesceMs) {
        rt.mqttConfigPending = false;
        rt.mqtt.reconnect();
    }
    const bool enabled = rt.enabled && !rt.devOff && !rt.shutdownStarted && !rt.mqttManualStop;
    const bool ready = rt.fsm.configReady() && !rt.shutdownFsmStarted;
    const auto sn = data.settingsSn.read();
    const auto device = readMqttDeviceState(data, nowMs);
#if RTK_GNSS_ENABLED
    std::string_view gga;
    const bool telemetryDue = enabled && ready && !rt.engine.busy() && rt.mqtt.telemetryDue(nowMs);
    if (telemetryDue && device.fix != "none" && data.ggaAllowed()) {
        constexpr auto kGga = static_cast<uint8_t>(gnss::OutputMsg::kGga);
        const auto ggaBuf = rt.mqtt.telemetryScratch().first<data::kGnssMaxQueryBytes>();
        const auto latest = context_->data.gnssLatest.query(kGga, ggaBuf);
        if (latest.ok && data.ggaAllowed()) {
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): NMEA 是只读文本字节。
            gga = {reinterpret_cast<const char *>(ggaBuf.data()), latest.len};
        }
    }
#else
    const std::string_view gga;
#endif
    rt.mqtt.poll(rt.engine, nowMs,
                 {.config = cfg,
                  .sn = sn.data(),
                  .fw = appVersion(),
                  .gga = gga,
                  .device = device,
                  .ready = ready,
                  .enabled = enabled,
                  .configStable = !rt.mqttConfigPending || rt.mqtt.bearerStagedActive()});
    if (rt.mqtt.takeBearerCommitAdopted()) {
        // 采用的会话与本次读取的正式配置一致；后续修订仍按常规变更重连。
        rt.mqttRev = revision;
        rt.mqttConfigPending = false;
    }
    if (rt.mqtt.stagedResetRequired() && rt.fsm.requestReset(nowMs)) {
        rt.mqtt.stagedResetStarted(nowMs);
    }
    const bool mqttAllowed = enabled && cfg.enable && cfg.host.front() != '\0';
    applyServerWarning(net::stepServerWarning(rt.serverWarning, rt.mqtt.warning(), mqttAllowed));
}

/**
 * @brief 推进 EC600U UTC 采样，取得新样本后发布到 DataCenter 并记日志
 * @param nowMs: 32 位单调开机毫秒。
 * @note 仅 kNet，不分配堆。驻网且未被表格或 HTTPS 探测独占 AT 通道时才排队 AT+QLTS=1；
 *       样本锚点在 OK 响应结算当下按 64 位开机毫秒锁定（与 SystemModule 的 uptimeMs64 同源）。
 */
void NetModule::pollCellTime(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    const bool ready = rt.enabled && !rt.devOff && !rt.gate.lowLatched() && !rt.shutdownStarted &&
                       !rt.shutdownFsmStarted && rt.fsm.configReady();
    const bool blocked = rt.tableActive || rt.httpProbe.active();
#if defined(ESP_PLATFORM)
    // esp_timer_get_time 返回非负开机微秒。
    const auto uptimeMs = static_cast<uint64_t>(esp_timer_get_time()) / 1000ULL;
#else
    const auto uptimeMs = static_cast<uint64_t>(nowMs);
#endif
    rt.cellTime.poll(rt.engine, nowMs, uptimeMs, ready, blocked);
    CellTimeSample sample{};
    if (rt.cellTime.takeSample(sample)) {
        context_->data.cellTime.write(sample);
        const uint64_t epochSec = sample.epochMs / 1000U; // 与 PRIu64 同型，主机与固件格式一致
        FW_LOGI(fw::TraceCat::kSys, "net: cell utc synced seq=%" PRIu32 " epoch_s=%" PRIu64,
                sample.seq, epochSec);
    }
}

/** @brief 按 ca/http 版本与状态刷新探测器的 CA 绑定。 @note 仅 kNet 或启动；在途探测由 Probe 暂存，下次启动前生效。 */
void NetModule::refreshHttpCa() noexcept
{
    auto &rt = *rt_;
    const auto meta = ca::slotCa(ca::Target::kHttp);
    if (rt.httpCaBound && rt.httpProbe.caRevision() == meta.revision &&
        rt.httpProbe.caState() == meta.state) {
        return;
    }
    // 在途探测持有旧 CA 借用，bindCa 会拒绝；下一轮 poll 再重试。
    rt.httpCaBound = rt.httpProbe.bindCa({.acquire = &acquireHttpPem,
                                          .release = &releaseHttpPem,
                                          .revision = meta.revision,
                                          .hash = meta.hash,
                                          .size = meta.size,
                                          .state = meta.state}) ||
                     rt.httpCaBound;
}

/** @brief 蜂窝链路是否允许 HTTPS 探测。 @retval true 4G 使能、未低电/关机且配置就绪。 @note 仅 kNet。 */
bool NetModule::httpReady() const noexcept
{
    const auto &rt = *rt_;
    return rt.enabled && !rt.devOff && !rt.gate.lowLatched() && !rt.shutdownStarted &&
           rt.fsm.configReady() && !rt.shutdownFsmStarted;
}

/** @brief 推进 HTTPS 探测并发布状态，安排在 MQTT 之后。 @param nowMs: 单调毫秒。 @note 仅 kNet。 */
void NetModule::pollHttpProbe(uint32_t nowMs) noexcept
{
    auto &rt = *rt_;
    refreshHttpCa();
    rt.httpProbe.poll(rt.engine, nowMs, httpReady());
    publishHttp(nowMs, false);
}

/** @brief 发布探测状态；终态切换时记一条日志。 @param nowMs: 单调毫秒。 @param force: 忽略周期立即发布。 @note 仅 kNet；日志不含 URL 与查询串。 */
void NetModule::publishHttp(uint32_t nowMs, bool force) noexcept
{
    auto &rt = *rt_;
    const auto status = rt.httpProbe.status(nowMs);
    const bool changed = status.state != rt.httpState;
    const bool periodic =
        status.state == http::State::kRunning && (nowMs - rt.httpPublishMs) >= kPublishPeriodMs;
    if (!force && !changed && !periodic) {
        return;
    }
    if (changed && (status.state == http::State::kOk || status.state == http::State::kFailed)) {
        FW_LOGI(fw::TraceCat::kSys,
                "http: %s step=%s err=%s(%" PRId32 ") code=%" PRIu32 " elapsed_ms=%" PRIu32,
                status.state == http::State::kOk ? "ok" : "failed",
                http::Probe::stepName(status.step), http::Probe::errorName(status.error),
                status.error, status.httpCode, status.elapsedMs);
    }
    rt.httpState = status.state;
    rt.httpPublishMs = nowMs;
    context_->data.httpStatus.write(status);
    if (status.state != http::State::kRunning) {
        // 终态已发布（含预览），归还借用的 ntripTx，NTRIP 请求/GGA 发送得以恢复。
        rt.httpProbe.releaseScratch();
    }
}

/** @brief 处理 kHttpProbe 命令：读取请求槽并启动探测。 @param nowMs: 单调毫秒。 @param token: 命令携带的请求令牌。 @param[out] res: 命令结果。 @note 仅 kNet；失败原因经 data.httpStatus 同步给控制台。 */
void NetModule::startHttpProbe(uint32_t nowMs, uint32_t token, fw::CommandResult &res) noexcept
{
    auto &rt = *rt_;
    const auto req = context_->data.httpRequest.read();
    if (req.token != token) {
        res.status = fw::Result::kInvalidState; // 请求已被后续命令覆盖
        return;
    }
    if (rt.txSlot != kNoNtripSlot) {
        res.status = fw::Result::kBusy; // ntripTx 正被在途 NTRIP 发送占用
        res.detail = http::kBusy;
        return;
    }
    refreshHttpCa();
    // 重置“已发布状态”，使本次立即失败（bad_url/no_ca 等）也会触发终态日志与发布。
    rt.httpState = http::State::kIdle;
    const std::string_view url{req.url.data(), ::strnlen(req.url.data(), req.url.size())};
    const int32_t rc =
        rt.httpProbe.start(url, nowMs, httpReady(), req.readBody, req.tls, req.useCa);
    publishHttp(nowMs, true);
    res.detail = rc;
    if (rc == http::kOk) {
        return;
    }
    switch (rc) {
    case http::kBadUrl:
        res.status = fw::Result::kInvalidArg;
        break;
    case http::kBusy:
        res.status = fw::Result::kBusy;
        break;
    default:
        res.status = fw::Result::kInvalidState;
        break;
    }
}

void NetModule::applyServerWarning(net::ServerWarningAction action) noexcept
{
    // 服务器 warning → 指示报警（N3b）。warn_status 仍只反映本地围栏（core::AlarmSource 冻结，未改）。
    if (action == net::ServerWarningAction::kNone) {
        return;
    }
    const bool start = (action == net::ServerWarningAction::kStart);
    context_->data.remoteSpeaker.store(start, std::memory_order_relaxed);
    FW_LOGI(fw::TraceCat::kSys, "mqtt: warning alarm %s", start ? "start" : "stop");
#if defined(ESP_PLATFORM)
    if (start) {
        const auto status = indicator::play(indicator::Source::kServerWarning,
                                            indicator::PatternId::kServerWarning);
        if (!fw::isOk(status)) {
            FW_LOGW(fw::TraceCat::kSys, "mqtt: warning alarm play failed (%d)",
                    static_cast<int>(status));
        }
    } else {
        indicator::stop(indicator::Source::kServerWarning);
    }
#endif
}

namespace {

/** @brief 检测并记录新的 MQTT 步骤故障或退避日志。 @param prior: 上次发布快照。 @param current: 当前快照。 @note 仅 kNet。 */
void logMqttFaultIfChanged(const mqtt::Status &prior, const mqtt::Status &current) noexcept
{
    if (current.lastStep == mqtt::Action::kIdle) {
        return;
    }
    // 清理期间尚无退避倒计时，进入退避后补记当时的剩余时间。
    const bool enteredBackoff =
        prior.state == mqtt::State::kClosing && current.state == mqtt::State::kBackoff;
    if (enteredBackoff || current.lastErrorAt != prior.lastErrorAt ||
        current.lastStep != prior.lastStep || current.lastError != prior.lastError ||
        current.lastErrorSource != prior.lastErrorSource) {
        FW_LOGW(fw::TraceCat::kSys,
                "mqtt: step=%s code=%" PRId32 " reason=%s fails=%u backoff_ms=%" PRIu32,
                mqtt::stepName(current.lastStep), current.lastError, mqtt::errorText(current),
                static_cast<unsigned>(current.fails), current.backoffRemainingMs);
    }
}

} // namespace

/** @brief 发布串流快照。 @param nowMs: 单调毫秒。 @retval 是否需要唤醒显示。 @note 仅 kNet。 */
bool NetModule::publishStreamStatus(uint32_t nowMs) noexcept
{
    auto &data = context_->data;
    const auto &rt = *rt_;
    const auto prior = data.ntripStatus.read();
    const NtripStatus ntrip{.waitReason = rt.ntrip.waitReason(),
                            .remainingMs = rt.ntrip.remainingMs(nowMs),
                            .silentCount = rt.ntrip.silentCount(),
                            .configRev = rt.configPending ? prior.configRev : rt.configRev,
                            .bytes = rt.ntrip.streamBytes(),
                            .blocks = rt.ntrip.streamBlocks(),
                            .lastDataMs = rt.lastRtcm,
                            .lastGgaMs = rt.lastGga,
                            .tableMounts = prior.tableMounts,
                            .tableSkippedLong = prior.tableSkippedLong,
                            .tableSkippedInvalid = prior.tableSkippedInvalid,
                            .state = rt.ntrip.state(),
                            .error = rt.ntrip.error(),
                            .casterCode = rt.ntrip.responseCode(),
                            .valid = true,
                            .ggaSent = rt.ggaSent};
    data.ntripStatus.write(ntrip);
    return prior.state != ntrip.state || prior.bytes != ntrip.bytes ||
           prior.lastGgaMs != ntrip.lastGgaMs;
}

/** @brief 发布网络快照并记录新故障。 @param nowMs: 单调毫秒。 @note 仅 kNet。 */
void NetModule::publishStatus(uint32_t nowMs) noexcept
{
    Runtime &rt = *rt_;
    const cellular::Phase phase = rt.fsm.phase();
    // Phase 枚举底层为 uint8_t，窄化安全。
    rt.phaseMirror.store(static_cast<uint8_t>(phase), std::memory_order_release);
    if (context_ == nullptr) {
        return;
    }
    const bool phaseChanged = (phase != rt.lastPhase);
    if (rt.published && !phaseChanged && ((nowMs - rt.lastPublishMs) < kPublishPeriodMs)) {
        return;
    }
    const cellular::LinkSnapshot snap = rt.fsm.snapshot(nowMs);
    auto &data = context_->data;
    const auto previous = data.netStatus.read();
    const bool wakeOled = phaseChanged || displayChanged(previous, snap);
    data.netStatus.write(snap);
    const bool streamChanged = publishStreamStatus(nowMs);
    const auto mqttStatus = rt.mqtt.status(nowMs);
    logMqttFaultIfChanged(data.mqttStatus.read(), mqttStatus);
    data.mqttStatus.write(mqttStatus);
    data.mqttWarning.write(rt.mqtt.warning());
    if (wakeOled || streamChanged) {
        data.uiEvents.notifyWake();
    }
    if (phaseChanged || previous.sim != snap.sim || previous.reg != snap.reg) {
        logLinkTransition(rt.lastPhase, snap);
        rt.lastPhase = phase;
    }
    rt.lastPublishMs = nowMs;
    rt.published = true;
}

void NetModule::wake() noexcept
{
    wakeQueue(rt_ != nullptr ? rt_->uartQueue : nullptr);
}

void NetModule::wait(uint32_t maxMs) noexcept
{
    if (!initialized_ || rt_ == nullptr || rt_->uartQueue == nullptr) {
        vTaskDelay(pdMS_TO_TICKS(maxMs));
        return;
    }
    Runtime &rt = *rt_;
    const uint32_t now = rtos::nowMs();
    uint32_t timeout = std::min(maxMs, rt.fsm.msToNextWork(now));
    timeout = std::min(timeout, rt.engine.msToDeadline(now));
    if (rt.fsm.configReady() && (rt.mqtt.needsClose() || context_->data.mqttConfig.read().enable)) {
        // 网络异步等待期间 AT 引擎没有期限，仍要推进 MQTT 退避和定时发布。
        timeout = std::min(timeout, kMqttPollMs);
    }
    if (rt.mqtt.bearerStagedActive()) {
        timeout = std::min(timeout, kMqttPollMs);
    }
    if (rt.httpProbe.active()) {
        // HTTP 探测的等待型步骤没有 AT 期限，仍须按固定节拍推进。
        timeout = std::min(timeout, kMqttPollMs);
    }
    if (rt.standby) {
        // 与 updatePolicy 一样用有符号差值处理毫秒回绕。
        const auto left = static_cast<int32_t>(rt.standbyUntilMs - now);
        timeout = std::min(timeout, left > 0 ? static_cast<uint32_t>(left) : 0U);
    }
    if (rt.shutdownReq.load(std::memory_order_acquire) && !rt.shutdownStarted) {
        timeout = 0U; // PW1 已开始而 kNet 尚未起步：不再睡
    } else if (rt.shutdownStarted && !rt.shutdownDone.load(std::memory_order_acquire)) {
        const auto left = static_cast<int32_t>(rt.shutdownDeadlineMs - now);
        timeout = std::min(timeout, (left > 0) ? static_cast<uint32_t>(left) : 0U);
    }
    uart_event_t ev{};
    if (xQueueReceive(static_cast<QueueHandle_t>(rt.uartQueue), &ev, pdMS_TO_TICKS(timeout)) !=
        pdTRUE) {
        return;
    }
    if (ev.type == UART_FIFO_OVF || ev.type == UART_BUFFER_FULL) {
        // 溢出：丢弃残留输入并复位事件队列，同时告知 AtEngine 已丢字节：
        // 正在读原始数据的命令立刻以 kError 终结，其余走重新同步，不把残片误判为应答。
        ++rt.uartOverflows;
        auto &counter = ev.type == UART_FIFO_OVF ? uart_measurement_.fifoOverflows
                                                 : uart_measurement_.bufferFull;
        counter.fetch_add(1U, std::memory_order_relaxed);
        const auto port = static_cast<uart_port_t>(uartPort_);
        static_cast<void>(uart_flush_input(port));
        xQueueReset(static_cast<QueueHandle_t>(rt.uartQueue));
        rt.engine.onRxLost(rtos::nowMs());
    }
}

/** @brief 记录 NTRIP 状态或错误切换。 @note 仅 kNet。 */
void NetModule::logNtripStatus() noexcept
{
    auto &rt = *rt_;
    const auto reason = rt.ntrip.waitReason();
    if (std::string_view{rt.loggedWait} != reason) {
        FW_LOGI(fw::TraceCat::kSys, "ntrip: wait %s->%s", rt.loggedWait, reason);
        rt.loggedWait = reason;
        rt.published = false;
    }
    const auto state = rt.ntrip.state();
    const auto error = rt.ntrip.error();
    if (state != rt.loggedNtripState || error != rt.loggedNtripError) {
        FW_LOGI(fw::TraceCat::kSys, "ntrip: state %s->%s error=%s",
                cellular::ntripStateName(rt.loggedNtripState), cellular::ntripStateName(state),
                cellular::ntripErrorName(error));
        // CA 上传可能短于周期快照间隔，状态边沿在本轮立即发布。
        rt.published = false;
        rt.loggedNtripState = state;
        rt.loggedNtripError = error;
    }
}

bool NetModule::poll(uint32_t nowMs) noexcept
{
    if (!initialized_ || rt_ == nullptr) {
        return false;
    }
    Runtime &rt = *rt_;
    const auto requested = context_->data.netConfig.read();
    updatePolicy(requested, nowMs);
    serviceCutCleanup(nowMs);
    serviceShutdown(nowMs);
    serviceAtMailbox(nowMs);
    guardNtripTransport();
    const bool backlog = drainUart(nowMs);
    rt.engine.poll(nowMs);
    applyConfig();
    // CA 失效优先关闭：先给 MQTT 一个 AT 空闲窗口，再让 LinkFsm 续排下一次 QIRD。
    const bool mqttPolled = serviceMqttCaClose(nowMs);
    if (!rt.shutdownStarted || rt.shutdownFsmStarted) {
        rt.fsm.poll(nowMs);
    }
    if (requested.enableToken != 0U && rt.enabled && !rt.devOff && !rt.shutdownStarted &&
        rt.fsm.configReady()) {
        context_->data.netReadyToken.store(requested.enableToken, std::memory_order_release);
    }
    if (!rt.shutdownStarted || rt.shutdownFsmStarted) {
        pollNtrip(nowMs);
    }
    if (!mqttPolled) {
        pollMqtt(nowMs);
    }
    pollCellTime(nowMs);
    pollHttpProbe(nowMs);
    if (rt.shutdownStarted && !rt.shutdownFsmStarted) {
        serviceShutdown(nowMs);
    }
    // 每轮采样，避免 500 ms 快照周期漏掉短断线。两项服务可以按任意顺序恢复。
    const bool pdp = rt.fsm.configReady();
    const bool stream = pdp && rt.ntrip.state() == cellular::NtripState::kStreaming;
    const bool online = pdp && rt.mqtt.status(nowMs).state == mqtt::State::kOnline;
    auto recovery = context_->data.netRecovery.read();
    if (recovery.observe(nowMs, pdp, stream, online)) {
        context_->data.netRecovery.write(recovery);
    }
    logNtripStatus();
    publishStatus(nowMs);
    return backlog;
}

} // namespace app
