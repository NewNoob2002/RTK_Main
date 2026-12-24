// 系统状态打印组：link/rtcm/gnss/sys 各段与聚合打印。
// 仅 console REPL 任务；逐行写控制台，读 DataCenter 快照，不分配堆、非 ISR。

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "esp_system.h"
#include "esp_timer.h"

#include "AppConfig.hpp"
#include "AppContext.hpp"
#include "app/BootFaults.hpp"
#include "app/HardwareStatus.hpp"
#include "board/BoardProfile.hpp"
#include "cli/Out.hpp"
#include "modules/rtcm/RtcmModule.hpp"
#include "modules/system/SystemMemory.hpp"
#include "modules/system/SystemModule.hpp"
#include "support/ConsoleSupport.hpp"
#include "SystemCmdsPrivate.hpp"

namespace app {

namespace detail {

uint64_t kibTenths(uint64_t bytes) noexcept
{
    return (bytes * kTenthsPerUnit) / kBytesPerKib;
}

// NOLINTBEGIN(readability-function-size): ADR-0013 §2.4，保留线性流程或平铺分派，理由见契约。
/**
 * @brief 打印链路、会话、白名单与告警快照
 * @note 仅 console REPL 任务；输出可阻塞，非 ISR。不拆（ADR-0013 §2.4）：同段报告共享快照，拆分需重复采样或传递六个以上参数。
 * @note 不拆（ADR-0013 §2.4）：读取一份快照后顺序打印；拆开要么重复读快照（同一段报告内数值可能不一致）， 要么传 6 个以上参数。
 */
void printLinkSection() noexcept
{
    const auto &data = appContext().data;
    const auto system = data.systemStatus.read();
    const auto link = data.linkStatus.read();
    const auto sessions = data.sessions.read();
    const auto store = data.storeStatus.read();
    const auto alarm = data.alarmState.read();
    const auto stats = data.linkStats.read();
    const auto heartbeat = data.heartbeat.read();

    cli::printSection("link");
    cli::printKv("state", "%s", system.linkRunning ? "running" : "not running");
    cli::printKv("bt", "%s", system.btReady ? "ready" : "init failed");
    cli::printKv("policy", "%s", policyName(link.policy));
    cli::printKv("pairing", "%s", link.pairing ? "open" : "closed");
    // 会话数与白名单数上限均不超过 kMaxAlarms/kMaxSessions，转换到 unsigned 无损。
    cli::printKv("sessions", "%u / %u", static_cast<unsigned>(sessions.count),
                 static_cast<unsigned>(kMaxSessions));
    std::array<char, kMacStrBuf> macBuf{};
    for (size_t idx = 0U; idx < sessions.count; ++idx) {
        const SessionSnapshot &session = sessions.entries[idx];
        formatMac(session.addr, macBuf);
        cli::printKv("session", "handle=0x%08" PRIx32 " role=%s mac=%s", session.handle,
                     roleName(session.role), macBuf.data());
    }
    cli::printKv("whitelist", "%u (pending=%s, store=%s)",
                 static_cast<unsigned>(link.whitelistCount), store.whitelistPending ? "yes" : "no",
                 esp_err_to_name(store.whitelistError));
    for (size_t idx = 0U; idx < link.whitelistCount; ++idx) {
        formatMac(link.whitelist[idx], macBuf);
        cli::printKv("wl_addr", "%s", macBuf.data());
    }
    // state/level 均为 uint8_t，转换到 unsigned 无损。
    cli::printKv("alarm", "state=%u level=%u override=%s", static_cast<unsigned>(alarm.state),
                 static_cast<unsigned>(alarm.level), alarm.override ? "yes" : "no");
    if (heartbeat.present) {
        cli::printKv("heartbeat", "seq=%u battery=%u%% state=%u",
                     static_cast<unsigned>(heartbeat.value.seq),
                     static_cast<unsigned>(heartbeat.value.batteryPct),
                     static_cast<unsigned>(heartbeat.value.localState));
    } else {
        cli::printKv("heartbeat", "none");
    }
    cli::printKv("traffic",
                 "rx=%" PRIu32 " tx=%" PRIu32 " push=%" PRIu32 " werr=%" PRIu32 " disc=%" PRIu32
                 " drop=%" PRIu32,
                 stats.framesRx, stats.repliesTx, stats.pushesTx, stats.writeErrors,
                 stats.disconnects, stats.rxDropped);
    cli::printKv("parser", "crc_err=%" PRIu32 " len_err=%" PRIu32, stats.parserCrcErrors,
                 stats.parserLengthErrors);
    cli::printKv("spp_tx",
                 "accepted=%" PRIu32 " completed=%" PRIu32 " cancelled=%" PRIu32
                 " B errors=%" PRIu32,
                 stats.txAccepted, stats.txCompleted, stats.txCancelled, stats.txErrors);
    cli::printKv("spp_flow",
                 "cong=%" PRIu32 " high_water=%" PRIu32 " B paused=%" PRIu32 " inflight=%" PRIu32,
                 stats.txCong, stats.txHighWater, stats.txPaused, stats.txInflight);
    cli::printKv("spp_events",
                 "anon_write_fail=%" PRIu32 " stray=%" PRIu32 " dispatch_pauses=%" PRIu32
                 " cancelled=%" PRIu32,
                 stats.txAnonWriteFail, stats.txStrayWrite, stats.dispatchPauses,
                 stats.dispatchCancelled);
    cli::printKv(
        "spp_rx",
        "evt_drop=%" PRIu32 " wakes=%" PRIu32 " s0=%" PRIu32 "/%" PRIu32 "(drop=%" PRIu32 ") "
        "s1=%" PRIu32 "/%" PRIu32 "(drop=%" PRIu32 ")",
        stats.evtDropped, stats.rxWakeCalls, stats.rxUsed[0], stats.rxHighWater[0],
        stats.rxDroppedBytes[0], stats.rxUsed[1], stats.rxHighWater[1], stats.rxDroppedBytes[1]);
}
// NOLINTEND(readability-function-size)

namespace {

/**
 * @brief 打印 PN 原文、比对结论与四个组件的统一状态
 * @param data: 数据中心
 * @note 仅 console REPL 任务，输出可阻塞，非 ISR，不分配堆。
 */
void printHardwareStatus(const data::DataCenter &data) noexcept
{
    const auto pn = data.phonePn.read();
    const auto report = readHardwareReport(data);
    std::array<char, kPnTextBuf> pnBuf{};
    std::array<char, kPnFlagsTextBuf> flagsBuf{};
    static_cast<void>(formatPnText(pn, pnBuf));
    static_cast<void>(formatPnFlags(report.flags, flagsBuf));
    cli::printKv("pn", "%s (%s)", pnBuf.data(), flagsBuf.data());
    const auto hwRev = data.hwRev.read();
    cli::printKv("hw_rev", "%s", hwRev[0] != '\0' ? hwRev.data() : "(default)");
    cli::printKv("hw", "cellular=%s oled=%s radio=%s tilt=%s",
                 board::componentStateName(report.cellular), board::componentStateName(report.oled),
                 board::componentStateName(report.radio), board::componentStateName(report.tilt));
    const uint32_t faults = data.bootFaults.load(std::memory_order_acquire);
    for (size_t i = 0U; i < kBootFaultNames.size(); ++i) {
        if ((faults & faultBit(static_cast<BootFault>(i))) != 0U) { // i 小于枚举项数，转换安全。
            // 组件名均为短字面量，长度转 int 无损。
            cli::printKv("boot_fault", "%.*s (skipped, see 'sys boot')",
                         static_cast<int>(kBootFaultNames[i].size()), kBootFaultNames[i].data());
        }
    }
}

} // namespace

/**
 * @brief 打印系统段（堆、运行时长、执行器）
 * @note 仅 console REPL/模块任务路径，非 ISR；不分配堆。
 */
void printSysSection() noexcept
{
    const auto &self = appContext();
    const auto &data = self.data;
    const auto system = data.systemStatus.read();
    const auto exec = data.execStats.read();

    const uint64_t freeKib = kibTenths(system.freeHeap);
    const uint64_t minKib = kibTenths(system.minFreeHeap);
    const int64_t uptimeUs = esp_timer_get_time();
    const uint64_t uptimeMs = (uptimeUs >= 0) ? (static_cast<uint64_t>(uptimeUs) / kUsPerMs) : 0ULL;

    cli::printSection("sys");
    const auto *profile = self.boardProfile;
    cli::printKv("board", "%s", profile != nullptr ? profile->name : "unknown");
    printHardwareStatus(data);
    cli::printKv("psram", "%s", self.psramInitialized ? "initialized" : "uninitialized");
    cli::outPrintf("  radio=%s reason=%s\n", radioModeName(self.radioMode),
                   radioReasonName(self.radioReason));
    cli::printKv("uptime", "%" PRIu64 " ms", uptimeMs);
    cli::printKv("heap_free", "%" PRIu32 " B (%llu.%llu KB)", system.freeHeap,
                 static_cast<unsigned long long>(freeKib / kTenthsPerUnit),
                 static_cast<unsigned long long>(freeKib % kTenthsPerUnit));
    cli::printKv("heap_min", "%" PRIu32 " B (%llu.%llu KB)", system.minFreeHeap,
                 static_cast<unsigned long long>(minKib / kTenthsPerUnit),
                 static_cast<unsigned long long>(minKib % kTenthsPerUnit));
    if (self.radioMode == RadioMode::kBluetooth) {
        cli::printKv("snapshot_ms", "%" PRIu32 " ms", data.linkStatus.read().snapshotMs);
    }
    cli::printKv("exec",
                 "rounds=%" PRIu32 " overruns=%" PRIu32 " max_rnd=%" PRIu32 " ms cmds=%" PRIu32
                 " drops=%" PRIu32 " stk_hwm=%" PRIu32 " B",
                 exec.rounds, exec.overruns, exec.maxRoundMs, exec.commands, exec.resultDrops,
                 exec.stackFree);
#if RTK_GNSS_ENABLED
    const auto ioExec = data.ioExecStats.read();
    cli::printKv("io_exec",
                 "rounds=%" PRIu32 " overruns=%" PRIu32 " max_rnd=%" PRIu32 " ms cmds=%" PRIu32
                 " drops=%" PRIu32 " stk_hwm=%" PRIu32 " B",
                 ioExec.rounds, ioExec.overruns, ioExec.maxRoundMs, ioExec.commands,
                 ioExec.resultDrops, ioExec.stackFree);
#endif
}

namespace {

/** 首行输出前取得的链路概览数据。 */
struct LinkOverview {
    LinkStatus link;
    Sessions sessions;
    AlarmState alarm;
    LinkStats stats;
};

/**
 * @brief  打印 link 概览段（状态、会话、报警）
 * @param system: 与 sys 段共享的系统快照
 * @param overview: 首行输出前取得的链路快照
 * @note 仅 console REPL 任务，输出可阻塞，非 ISR。
 */
void printStatusLink(const SystemStatus &system, const LinkOverview &overview) noexcept
{
    const auto &[link, sessions, alarm, stats] = overview;
    cli::printSection("link");
    cli::printKv("state", "%s (bt=%s, policy=%s, pair=%s)", system.linkRunning ? "running" : "down",
                 system.btReady ? "ready" : "err", policyName(link.policy),
                 link.pairing ? "open" : "closed");
    // 会话数/白名单/报警字段均为小无符号整数，转换到 unsigned 无损。
    cli::printKv("sessions", "%u/%u  wl=%u  rx=%" PRIu32 "  tx=%" PRIu32 "  drop=%" PRIu32,
                 static_cast<unsigned>(sessions.count), static_cast<unsigned>(kMaxSessions),
                 static_cast<unsigned>(link.whitelistCount), stats.framesRx, stats.repliesTx,
                 stats.rxDropped);
    cli::printKv("alarm", "state=%u  level=%u  override=%s", static_cast<unsigned>(alarm.state),
                 static_cast<unsigned>(alarm.level), alarm.override ? "yes" : "no");
}

/**
 * @brief  打印 rtcm 概览段（转发量、速率与错误计数）
 * @param rtcm: 首行输出前取得的 RTCM 快照
 * @param demux: 首行输出前取得的分流统计
 * @note 仅 console REPL 任务，输出可阻塞，非 ISR。
 */
void printStatusRtcm(const RtcmStats &rtcm, const DemuxStats &demux) noexcept
{
    const uint64_t rtcmKib = kibTenths(rtcm.bytes);
    cli::printSection("rtcm");
    cli::printKv("forward", "%" PRIu32 " frames, %llu.%llu KB, %" PRIu32 " B/s", rtcm.frames,
                 static_cast<unsigned long long>(rtcmKib / kTenthsPerUnit),
                 static_cast<unsigned long long>(rtcmKib % kTenthsPerUnit), rtcm.bytesPerSec);
    cli::printKv("errors",
                 "role=%" PRIu32 "  unknown=%" PRIu32 " B  prod_rej=%" PRIu32 "  rtcm_rej=%" PRIu32,
                 rtcm.rejectedRole, demux.unknownBytes, demux.productRejects, demux.rtcmRejects);
}

/**
 * @brief  打印 sys 概览段（堆、执行器，GNSS 启用时附 io 执行器与 GNSS 环形）
 * @param system: 与 link 段共享的系统快照
 * @param exec: 首行输出前取得的链路执行器快照
 * @note 仅 console REPL 任务，输出可阻塞，非 ISR；GNSS 快照在链路执行器统计输出后读取。
 */
void printStatusSys(const SystemStatus &system, const rtos::ExecStats &exec) noexcept
{
    const uint64_t freeKib = kibTenths(system.freeHeap);
    const uint64_t minKib = kibTenths(system.minFreeHeap);
    cli::printSection("sys");
    const auto *profile = appContext().boardProfile;
    cli::printKv("board", "%s", profile != nullptr ? profile->name : "unknown");
    cli::printKv("heap", "free=%llu.%llu KB  min=%llu.%llu KB%s",
                 static_cast<unsigned long long>(freeKib / kTenthsPerUnit),
                 static_cast<unsigned long long>(freeKib % kTenthsPerUnit),
                 static_cast<unsigned long long>(minKib / kTenthsPerUnit),
                 static_cast<unsigned long long>(minKib % kTenthsPerUnit),
                 isInternalHeapLowWater(system.minFreeHeap) ? "  [WARN min<24KB]" : "");
    cli::printKv("exec",
                 "rounds=%" PRIu32 "  overruns=%" PRIu32 "  max_rnd=%" PRIu32
                 " ms  link_stk=%" PRIu32 " B",
                 exec.rounds, exec.overruns, exec.maxRoundMs, exec.stackFree);
#if RTK_GNSS_ENABLED
    const auto &data = appContext().data;
    const auto ioExec = data.ioExecStats.read();
    const auto gnss = data.gnssStatus.read();
    const auto rWr = data.gnssAppRing.typedWriterStats();
    const auto rRd = data.gnssAppRing.readerTotals();
    const auto sub = data.gnssAppSub.snapshot();
    cli::printKv("io_exec",
                 "rounds=%" PRIu32 "  overruns=%" PRIu32 "  max_rnd=%" PRIu32 " ms  io_stk=%" PRIu32
                 " B",
                 ioExec.rounds, ioExec.overruns, ioExec.maxRoundMs, ioExec.stackFree);
    cli::printSection("gnss");
    cli::printKv("state", "%s  model=%s  baud=%" PRIu32 "  baud_fail=%" PRIu32,
                 ::gnss::stateName(gnss.state), ::gnss::modelName(gnss.model), gnss.hostBaud,
                 data.gnssBaudFailCount.load(std::memory_order_relaxed));
    cli::printKv("pipe", "push=%" PRIu32 "  drop=%" PRIu32 "  written=%" PRIu32 " B",
                 gnss.pipe.pushedFrames, gnss.pipe.droppedFrames, gnss.pipe.writtenBytes);
    const auto gate = data.ggaGateStatus.read();
    cli::printKv("gate",
                 "gga_gate=%s  min_sats=%u  blocked=%s  gga_blocked=%" PRIu32
                 "  gate_trans=%" PRIu32,
                 gate.enabled ? "on" : "off", static_cast<unsigned>(gate.minSats),
                 gate.blocked ? "yes" : "no", gate.ggaBlocked, gate.gateTrans);
    cli::printKv("app_ring",
                 "cap=%uB hwm=%zuB mask=0x%02" PRIX32 " wr=%" PRIu32 " rd=%" PRIu32 " drop=%" PRIu32
                 " gga_drop=%" PRIu32 " qovsz=%" PRIu32,
                 static_cast<unsigned>(kGnssAppRingBytes), rWr.highWaterBytes, sub.activeMask,
                 rWr.base.records, rRd.base.records,
                 rRd.base.dropped + rWr.oversizeDrop + rWr.pinnedDrop,
                 data.gnssAppRing.ggaDropCount(), sub.queryOversizeTotal);
#endif
}

} // namespace

int cmdStatusOverview(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: status [link|rtcm|sys|all]");
    }
    // 控制台输出可能阻塞，先采样以便 link 和 sys 共用同一份系统状态。
    const auto &data = appContext().data;
    const auto system = data.systemStatus.read();
    const auto exec = data.execStats.read();
    if (appContext().radioMode == RadioMode::kWifiConfig) {
        printStatusSys(system, exec);
        return 0;
    }
    const LinkOverview overview{
        .link = data.linkStatus.read(),
        .sessions = data.sessions.read(),
        .alarm = data.alarmState.read(),
        .stats = data.linkStats.read(),
    };
    const auto rtcm = data.rtcmStats.read();
    const auto demux = data.demuxStats.read();

    printStatusLink(system, overview);
    printStatusRtcm(rtcm, demux);
    printStatusSys(system, exec);
    return 0;
}

/**
 * @brief 打印 GNSS 段（状态、管道、环形缓冲、观测）
 * @note 仅 console REPL/模块任务路径，非 ISR；不分配堆。
 */
void printGnssSection() noexcept
{
#if RTK_GNSS_ENABLED
    const auto &data = appContext().data;
    const auto gnss = data.gnssStatus.read();
    const auto rWr = data.gnssAppRing.typedWriterStats();
    const auto rRd = data.gnssAppRing.readerTotals();
    const auto sub = data.gnssAppSub.snapshot();
    cli::printSection("gnss");
    cli::printKv("state", "%s  model=%s  baud=%" PRIu32 "  baud_fail=%" PRIu32,
                 ::gnss::stateName(gnss.state), ::gnss::modelName(gnss.model), gnss.hostBaud,
                 data.gnssBaudFailCount.load(std::memory_order_relaxed));
    cli::printKv("pipe", "push=%" PRIu32 "  drop=%" PRIu32 "  written=%" PRIu32 " B",
                 gnss.pipe.pushedFrames, gnss.pipe.droppedFrames, gnss.pipe.writtenBytes);
    const auto gate = data.ggaGateStatus.read();
    cli::printKv("gate",
                 "gga_gate=%s  min_sats=%u  blocked=%s  gga_blocked=%" PRIu32
                 "  gate_trans=%" PRIu32,
                 gate.enabled ? "on" : "off", static_cast<unsigned>(gate.minSats),
                 gate.blocked ? "yes" : "no", gate.ggaBlocked, gate.gateTrans);
    cli::printKv("app_ring",
                 "cap=%uB hwm=%zuB mask=0x%02" PRIX32 " wr=%" PRIu32 "/%" PRIu32 "B overwr=%" PRIu32
                 " nosub=%" PRIu32 " ovsz=%" PRIu32 " pin=%" PRIu32 " gga_drop=%" PRIu32,
                 static_cast<unsigned>(kGnssAppRingBytes), rWr.highWaterBytes, sub.activeMask,
                 rWr.base.records, rWr.base.bytes, rWr.base.overwritten, rWr.noSubscriber,
                 rWr.oversizeDrop, rWr.pinnedDrop, data.gnssAppRing.ggaDropCount());
    cli::printKv("app_reader",
                 "rec=%" PRIu32 "/%" PRIu32 "B drop=%" PRIu32 " filt=%" PRIu32 " pin=%" PRIu32
                 " qovsz=%" PRIu32,
                 rRd.base.records, rRd.base.bytes, rRd.base.dropped, rRd.filtered, rRd.pinnedDrop,
                 sub.queryOversizeTotal);
#else
    cli::printSection("gnss");
    cli::printKv("state", "disabled");
#endif
}

int cmdStatusLink(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: status link");
    }
    if (!requireBluetooth()) {
        return cli::kCmdFail;
    }
    printLinkSection();
    return 0;
}

int cmdStatusRtcm(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: status rtcm");
    }
    if (!requireBluetooth()) {
        return cli::kCmdFail;
    }
    printRtcmStatus();
    return 0;
}

int cmdStatusGnss(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: status gnss");
    }
    printGnssSection();
    return 0;
}

int cmdStatusSys(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: status sys");
    }
    printSysSection();
    return 0;
}

int cmdStatusAll(void * /*ctx*/, int argc, char ** /*argv*/) noexcept
{
    if (argc != 1) {
        return cli::fail("usage: status all");
    }
    if (appContext().radioMode == RadioMode::kBluetooth) {
        printLinkSection();
        printRtcmStatus();
    }
    printGnssSection();
    printSysSection();
    return 0;
}

} // namespace detail

} // namespace app
