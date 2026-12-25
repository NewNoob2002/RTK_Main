import { describe, expect, it } from "vitest";
import {
  basisInfo,
  clientSeverity,
  displayClientName,
  extractDiag,
  filterDiagClients,
  filterLabEvents,
  fmtBytes,
  fmtDuration,
  ggaQualityInfo,
  sortDiagClients,
  stateInfo,
  type DiagClient,
  type DiagSession,
  type LabEvent,
} from "../src/pages/labClients.js";

function makeSession(over: Partial<DiagSession> = {}): DiagSession {
  return {
    id: 1,
    service: "ntrip_tls",
    ip: "1.2.3.4",
    port: 50000,
    start: 1_700_000_000_000,
    end: null,
    target: "/Office",
    bytes: 2048,
    gga: 3,
    gga_quality: "4",
    last_gga: 1_700_000_010_000,
    last_data: 1_700_000_012_000,
    end_code: "",
    end_text: "",
    err_code: "",
    err_text: "",
    err_detail: "",
    tls: "TLSv1.2/AES128",
    ...over,
  };
}

function makeClient(over: Partial<DiagClient> = {}): DiagClient {
  return {
    key: "1826M0001",
    name: "1826M0001",
    basis: "id",
    state: "online",
    service: "ntrip_tls",
    ip: "1.2.3.4",
    user: "1826M0001",
    agent: "NTRIP P2",
    tls: "TLSv1.2",
    current: makeSession(),
    live: 1,
    tcp: { ack_age_ms: 100, rtt_ms: 25, unacked: 0 },
    first_seen: 1_700_000_000_000,
    last_seen: 1_700_000_100_000,
    count: 1,
    errors: 0,
    bytes: 2048,
    last_error: null,
    hints: [],
    recent: [makeSession()],
    ...over,
  };
}

describe("按设备诊断排序与异常判定", () => {
  it("异常设备排在前面：严重异常 > 警告 > 正常在线/活跃 > 正常离线", () => {
    const offlineOk = makeClient({ key: "off-ok", state: "offline", current: null, last_seen: 5000 });
    const onlineRecovered = makeClient({
      key: "on-rec",
      state: "online",
      last_seen: 4000,
      last_error: { ...makeSession({ err_code: "ca_rejected", err_text: "CA 错", end: 3000 }), recovered: true },
    });
    const activeHttp = makeClient({ key: "http-act", service: "http_tls", state: "active", current: null, last_seen: 6000 });
    const warnOnly = makeClient({
      key: "warn-gga",
      state: "online",
      last_seen: 3000,
      hints: [{ level: "warn", text: "已连接但还没收到 GGA" }],
    });
    const offlineErr = makeClient({
      key: "off-err",
      state: "offline",
      current: null,
      last_seen: 2000,
      last_error: { ...makeSession({ err_code: "ca_rejected", err_text: "CA 错", end: 2000 }), recovered: false },
      hints: [{ level: "err", text: "设备不信任服务端证书" }],
    });
    const silentDev = makeClient({
      key: "silent-1",
      state: "silent",
      last_seen: 7000,
      tcp: { ack_age_ms: 22000, rtt_ms: 40, unacked: 3 },
    });

    const sorted = sortDiagClients([offlineOk, onlineRecovered, activeHttp, warnOnly, offlineErr, silentDev]);
    expect(sorted.map((c) => c.key)).toEqual(["silent-1", "off-err", "warn-gga", "http-act", "on-rec", "off-ok"]);
    expect(clientSeverity(onlineRecovered)).toBeNull();
    expect(clientSeverity(offlineErr)).toBe("err");
    expect(clientSeverity(warnOnly)).toBe("warn");
  });

  it("按关键字与仅看异常筛选设备", () => {
    const ok = makeClient({ key: "1826M0001", name: "1826M0001", ip: "10.0.0.1" });
    const bad = makeClient({
      key: "1826M0002",
      name: "1826M0002",
      ip: "10.0.0.2",
      hints: [{ level: "warn", text: "无 GGA" }],
    });
    expect(filterDiagClients([ok, bad], { query: "", onlyAbnormal: true }).map((c) => c.key)).toEqual(["1826M0002"]);
    expect(filterDiagClients([ok, bad], { query: "10.0.0.1", onlyAbnormal: false }).map((c) => c.key)).toEqual(["1826M0001"]);
  });
});

describe("状态、身份依据与格式化文案", () => {
  it("区分已确认身份与推断身份", () => {
    expect(basisInfo("id")).toMatchObject({ label: "自报 SN", inferred: false });
    expect(basisInfo("ip")).toMatchObject({ label: "按 IP 推测", inferred: true, kind: "warn" });
    expect(basisInfo("ip_multi")).toMatchObject({ inferred: true, kind: "warn" });
    expect(basisInfo("none")).toMatchObject({ label: "未识别", inferred: true, kind: "mut" });

    expect(displayClientName({ name: "1826M0056", basis: "id", ip: "1.2.3.4" })).toBe("1826M0056");
    expect(displayClientName({ name: "1826M0056", basis: "ip", ip: "1.2.3.4" })).toBe("推测 1826M0056");
    expect(displayClientName({ name: "1826M0001 / 1826M0002", basis: "ip_multi", ip: "1.2.3.4" })).toBe("可能：1826M0001 / 1826M0002");
  });

  it("映射连接状态与 GGA 定位质量", () => {
    expect(stateInfo("online")).toEqual({ label: "在线", kind: "ok" });
    expect(stateInfo("silent")).toEqual({ label: "无应答", kind: "err" });
    expect(stateInfo("active")).toEqual({ label: "近期活跃", kind: "ok" });
    expect(stateInfo("offline")).toEqual({ label: "离线", kind: "mut" });

    expect(ggaQualityInfo("4")).toEqual({ label: "RTK 固定解 (4)", kind: "ok" });
    expect(ggaQualityInfo("5")).toEqual({ label: "RTK 浮点解 (5)", kind: "pri" });
    expect(ggaQualityInfo("0")).toEqual({ label: "无效定位 (0)", kind: "warn" });
    expect(ggaQualityInfo("")).toBeNull();
  });

  it("安全格式化字节与时长（含边界值）", () => {
    expect(fmtBytes(0)).toBe("0 B");
    expect(fmtBytes(1536)).toBe("1.5 KB");
    expect(fmtBytes(2 * 1024 * 1024)).toBe("2.00 MB");
    expect(fmtDuration(-500)).toBe("<1秒");
    expect(fmtDuration(45_000)).toBe("45秒");
    expect(fmtDuration(125_000)).toBe("2分5秒");
    expect(fmtDuration(3_660_000)).toBe("1小时1分");
  });
});

describe("旧后端兼容与事件噪声筛选", () => {
  it("妥善处理 lab 为 null、未配置及缺少 diag 字段的旧后端", () => {
    const nullRes = extractDiag(null, "mqtt");
    expect(nullRes.status).toBe("unavailable");
    if (nullRes.status === "unavailable") expect(nullRes.level).toBe("err");

    const unconf = extractDiag({ configured: false }, "ntrip");
    expect(unconf.status).toBe("unavailable");
    if (unconf.status === "unavailable") expect(unconf.reason).toContain("CERT_LAB_URL");

    const legacy = extractDiag({ configured: true, services: {}, events: [] }, "http");
    expect(legacy.status).toBe("unavailable");
    if (legacy.status === "unavailable") {
      expect(legacy.level).toBe("warn");
      expect(legacy.reason).toContain("diag");
    }
  });

  it("透传 MQTT broker 日志异常并正常保留客户端与噪声统计", () => {
    const res = extractDiag(
      {
        configured: true,
        diag: {
          clients: { mqtt: [makeClient({ key: "1826M0099", name: "1826M0099", service: "mqtt" })], ntrip: [], http: [] },
          noise: { mqtt: { total: 4, ips: 2, reasons: [["TLS 握手失败", 4]] }, ntrip: { total: 0, ips: 0, reasons: [] }, http: { total: 0, ips: 0, reasons: [] } },
          mqtt_log: { ok: false, error: "permission denied: docker.sock" },
        },
      },
      "mqtt",
    );
    expect(res.status).toBe("ok");
    if (res.status === "ok") {
      expect(res.mqttLog).toEqual({ ok: false, error: "permission denied: docker.sock" });
      expect(res.clients).toHaveLength(1);
      expect(res.noise.total).toBe(4);
    }
  });

  it("事件表默认隐藏噪声、支持按设备筛选且兼容旧后端无 noise/device 字段", () => {
    const events: LabEvent[] = [
      { ts: "08:00:01", service: "ntrip_tls", peer: "9.9.9.9:1111", mode: "tls_valid", event: "TLS_FAIL", detail: "http request", device: "9.9.9.9", noise: true },
      { t: 1_700_000_002_000, ts: "08:00:02", service: "ntrip_tls", peer: "1.2.3.4:2222", mode: "tls_valid", event: "RELAY_OK", detail: "ok", device: "1826M0056", noise: false },
      { ts: "08:00:03", service: "ntrip_plain", peer: "5.6.7.8:3333", mode: "plain", event: "NTRIP_OK", detail: "legacy event" },
      { ts: "08:00:04", service: "http_tls", peer: "1.2.3.4:4444", mode: "tls_valid", event: "HTTP_200", detail: "other svc", device: "1826M0056", noise: false },
    ];

    const def = filterLabEvents(events, "ntrip", { showNoise: false, device: "", query: "" });
    expect(def.hiddenNoise).toBe(1);
    expect(def.rows.map((e) => e.event)).toEqual(["NTRIP_OK", "RELAY_OK"]);
    expect(def.devices).toEqual(["1826M0056"]);

    const withNoise = filterLabEvents(events, "ntrip", { showNoise: true, device: "", query: "" });
    expect(withNoise.hiddenNoise).toBe(0);
    expect(withNoise.rows).toHaveLength(3);

    const byDev = filterLabEvents(events, "ntrip", { showNoise: false, device: "1826M0056", query: "" });
    expect(byDev.rows.map((e) => e.event)).toEqual(["RELAY_OK"]);
  });
});
