// VPS 证书实验后端（cert-lab）按设备诊断与事件筛选公共组件：供 NTRIP / HTTP(S) / MQTT 三页共用。
// 所有来自网络的字段一律通过 textContent / h() 渲染，禁止 innerHTML。
import { badge, clear, fmtDateTime, h } from "../dom.js";

export type DiagKind = "ntrip" | "http" | "mqtt";
export type ClientBasis = "id" | "ip" | "ip_multi" | "none";
export type ClientState = "online" | "silent" | "active" | "offline";

export interface TcpInfo {
  ack_age_ms: number;
  rtt_ms: number;
  unacked: number;
}

export interface DiagSession {
  id: number;
  service: string;
  ip: string;
  port: number;
  start: number;
  end: number | null;
  target: string;
  bytes: number;
  gga: number;
  gga_quality: string;
  last_gga: number | null;
  last_data: number | null;
  end_code: string;
  end_text: string;
  err_code: string;
  err_text: string;
  err_detail: string;
  tls: string;
}

export interface DiagLastError extends DiagSession {
  recovered: boolean;
}

export interface DiagHint {
  level: string;
  text: string;
}

export interface DiagClient {
  key: string;
  name: string;
  basis: string;
  state: string;
  service: string;
  ip: string;
  user: string;
  agent: string;
  tls: string;
  current: DiagSession | null;
  live: number;
  tcp: TcpInfo | null;
  first_seen: number;
  last_seen: number;
  count: number;
  errors: number;
  bytes: number;
  last_error: DiagLastError | null;
  hints: DiagHint[];
  recent: DiagSession[];
}

export interface DiagNoise {
  total: number;
  ips: number;
  reasons: Array<[string, number]>;
}

export interface DiagMqttLog {
  ok: boolean;
  error: string;
}

export interface LabEvent {
  t?: number;
  ts?: string;
  service: string;
  peer: string;
  mode: string;
  event: string;
  detail: string;
  device?: string;
  device_basis?: string;
  noise?: boolean;
}

export type DiagAvailability =
  | { status: "ok"; clients: DiagClient[]; noise: DiagNoise; mqttLog: DiagMqttLog | null }
  | { status: "unavailable"; reason: string; level: "err" | "warn" | "mut" };

const KIND_TITLE: Record<DiagKind, string> = {
  ntrip: "按设备诊断（NTRIP）",
  http: "按设备诊断（HTTP / HTTPS）",
  mqtt: "按设备诊断（MQTT Broker 连接）",
};

const SERVICE_NAMES: Record<string, string> = {
  ntrip_plain: "NTRIP 明文 (2101)",
  ntrip_tls: "NTRIP TLS (2102)",
  http_plain: "HTTP 明文 (28080)",
  http_tls: "HTTPS TLS (28443)",
  mqtt: "MQTT Broker",
};

export function serviceLabel(service: string | null | undefined): string {
  if (!service) return "—";
  return SERVICE_NAMES[service] ?? service;
}

export function fmtBytes(n: number | null | undefined): string {
  const v = Number(n ?? 0);
  if (!Number.isFinite(v) || v < 0) return "0 B";
  if (v < 1024) return `${Math.round(v)} B`;
  if (v < 1024 * 1024) return `${(v / 1024).toFixed(1)} KB`;
  return `${(v / (1024 * 1024)).toFixed(2)} MB`;
}

export function fmtDuration(ms: number | null | undefined): string {
  const raw = Number(ms ?? 0);
  if (!Number.isFinite(raw) || raw <= 0) return "<1秒";
  const sec = Math.floor(raw / 1000);
  if (sec < 1) return "<1秒";
  if (sec < 60) return `${sec}秒`;
  const min = Math.floor(sec / 60);
  const remSec = sec % 60;
  if (min < 60) return remSec ? `${min}分${remSec}秒` : `${min}分`;
  const hr = Math.floor(min / 60);
  const remMin = min % 60;
  if (hr < 24) return remMin ? `${hr}小时${remMin}分` : `${hr}小时`;
  const day = Math.floor(hr / 24);
  const remHr = hr % 24;
  return remHr ? `${day}天${remHr}小时` : `${day}天`;
}

export function stateInfo(state: string | null | undefined): { label: string; kind: string } {
  switch (state) {
    case "online":
      return { label: "在线", kind: "ok" };
    case "silent":
      return { label: "无应答", kind: "err" };
    case "active":
      return { label: "近期活跃", kind: "ok" };
    case "offline":
      return { label: "离线", kind: "mut" };
    default:
      return { label: state || "未知", kind: "mut" };
  }
}

export function basisInfo(basis: string | null | undefined): {
  label: string;
  kind: string;
  title: string;
  inferred: boolean;
} {
  switch (basis) {
    case "id":
      return {
        label: "自报 SN",
        kind: "pri",
        title: "设备在协议中自报 SN",
        inferred: false,
      };
    case "ip":
      return {
        label: "按 IP 推测",
        kind: "warn",
        title: "含按同公网 IP 近期 MQTT 会话推断的记录，归属仅供参考",
        inferred: true,
      };
    case "ip_multi":
      return {
        label: "同 IP 多台·未确认",
        kind: "warn",
        title: "同一公网 IP 近期有多台设备，无法确定具体哪一台",
        inferred: true,
      };
    default:
      return {
        label: "未识别",
        kind: "mut",
        title: "设备未自报 SN，且同 IP 无匹配的 MQTT 会话",
        inferred: true,
      };
  }
}

export function ggaQualityInfo(q: string | null | undefined): { label: string; kind: string } | null {
  if (q === null || q === undefined || q === "") return null;
  switch (String(q).trim()) {
    case "0":
      return { label: "无效定位 (0)", kind: "warn" };
    case "1":
      return { label: "单点 GPS (1)", kind: "warn" };
    case "2":
      return { label: "差分 DGPS (2)", kind: "pri" };
    case "4":
      return { label: "RTK 固定解 (4)", kind: "ok" };
    case "5":
      return { label: "RTK 浮点解 (5)", kind: "pri" };
    case "6":
      return { label: "惯导估算 (6)", kind: "warn" };
    default:
      return { label: `定位质量 ${q}`, kind: "mut" };
  }
}

/** 判定设备是否存在异常：err = 严重故障/失联/未恢复错误；warn = 告警提示；null = 正常。 */
export function clientSeverity(c: DiagClient): "err" | "warn" | null {
  const hints = Array.isArray(c.hints) ? c.hints : [];
  if (c.state === "silent") return "err";
  if (c.last_error && !c.last_error.recovered) return "err";
  if (hints.some((x) => x.level === "err")) return "err";
  if (hints.some((x) => x.level === "warn")) return "warn";
  return null;
}

/** 排序权重：0=严重异常，1=警告异常，2=正常在线/活跃，3=正常离线。 */
export function clientSortRank(c: DiagClient): number {
  const sev = clientSeverity(c);
  if (sev === "err") return 0;
  if (sev === "warn") return 1;
  if (c.state === "online" || c.state === "active") return 2;
  return 3;
}

export function sortDiagClients(clients: readonly DiagClient[]): DiagClient[] {
  return [...clients].sort((a, b) => {
    const r = clientSortRank(a) - clientSortRank(b);
    if (r !== 0) return r;
    const t = Number(b.last_seen ?? 0) - Number(a.last_seen ?? 0);
    if (t !== 0) return t;
    return String(a.key ?? "").localeCompare(String(b.key ?? ""));
  });
}

export function extractDiag(lab: any, kind: DiagKind): DiagAvailability {
  if (!lab || typeof lab !== "object") {
    return {
      status: "unavailable",
      reason: "无法连接证书实验后端（/api/lab/status 不可用），暂时无法按设备展示连接诊断。",
      level: "err",
    };
  }
  if (lab.configured === false) {
    return {
      status: "unavailable",
      reason: "当前实例未配置 CERT_LAB_URL，未启用按设备连接诊断。",
      level: "mut",
    };
  }
  const diag = lab.diag;
  if (!diag || typeof diag !== "object") {
    return {
      status: "unavailable",
      reason: "证书实验后端尚未升级诊断接口（缺少 diag 字段），当前以兼容模式显示基础状态与原始日志。",
      level: "warn",
    };
  }
  const rawClients: DiagClient[] = Array.isArray(diag.clients?.[kind]) ? diag.clients[kind] : [];
  const rawNoise = diag.noise?.[kind];
  const noise: DiagNoise = {
    total: Number(rawNoise?.total ?? 0),
    ips: Number(rawNoise?.ips ?? 0),
    reasons: Array.isArray(rawNoise?.reasons)
      ? rawNoise.reasons.filter((r: unknown): r is [string, number] => Array.isArray(r) && r.length >= 2)
      : [],
  };
  const mqttLog: DiagMqttLog | null =
    kind === "mqtt" && diag.mqtt_log && typeof diag.mqtt_log === "object"
      ? { ok: Boolean(diag.mqtt_log.ok), error: String(diag.mqtt_log.error ?? "") }
      : null;
  return {
    status: "ok",
    clients: sortDiagClients(rawClients),
    noise,
    mqttLog,
  };
}

export function filterDiagClients(
  clients: readonly DiagClient[],
  opts: { query: string; onlyAbnormal: boolean },
): DiagClient[] {
  const q = opts.query.trim().toLowerCase();
  return clients.filter((c) => {
    if (opts.onlyAbnormal && clientSeverity(c) === null) return false;
    if (!q) return true;
    const hay = [c.name, c.key, c.ip, c.user, c.service, c.current?.target ?? "", c.last_error?.err_text ?? ""]
      .join(" ")
      .toLowerCase();
    return hay.includes(q);
  });
}

export function filterLabEvents(
  events: readonly LabEvent[] | null | undefined,
  servicePrefix: string,
  opts: { showNoise: boolean; device: string; query: string },
): { rows: LabEvent[]; totalForService: number; hiddenNoise: number; devices: string[] } {
  const all = Array.isArray(events)
    ? events.filter((e) => String(e?.service ?? "").startsWith(servicePrefix)).slice().reverse()
    : [];
  let hiddenNoise = 0;
  const devSet = new Set<string>();
  for (const e of all) {
    const isNoise = Boolean(e.noise);
    if (isNoise && !opts.showNoise) hiddenNoise++;
    const dev = String(e.device ?? "").trim();
    if (dev && (!isNoise || opts.showNoise)) devSet.add(dev);
  }
  const devFilter = opts.device.trim();
  const q = opts.query.trim().toLowerCase();
  const rows = all.filter((e) => {
    if (!opts.showNoise && Boolean(e.noise)) return false;
    if (devFilter && String(e.device ?? "").trim() !== devFilter) return false;
    if (q) {
      const hay = [e.device ?? "", e.peer ?? "", e.service ?? "", e.mode ?? "", e.event ?? "", e.detail ?? ""]
        .join(" ")
        .toLowerCase();
      if (!hay.includes(q)) return false;
    }
    return true;
  });
  return {
    rows,
    totalForService: all.length,
    hiddenNoise,
    devices: [...devSet].sort((a, b) => a.localeCompare(b)),
  };
}

export function displayClientName(c: Pick<DiagClient, "name" | "basis" | "ip">): string {
  const raw = c.name || c.ip || "未知设备";
  if (c.basis === "ip") return `推测 ${raw}`;
  if (c.basis === "ip_multi") return `可能：${raw}`;
  return raw;
}

function eventBadgeKind(event: string): string {
  const s = String(event ?? "");
  if (s.includes("FAIL") || s.includes("ERR") || s === "401" || s === "404" || s === "TLS_ON_PLAIN" || s === "TIMEOUT") {
    return "err";
  }
  if (s.includes("OK") || s.includes("200")) return "ok";
  if (s.includes("END") || s.includes("CLOSED") || s === "STOPPED") return "mut";
  return "pri";
}

function renderRecentTable(kind: DiagKind, recent: readonly DiagSession[], nowMs: number): HTMLElement {
  if (!recent.length) {
    return h("p", { class: "muted", text: "暂无最近会话记录" });
  }
  const showBytes = kind !== "mqtt";
  const showGga = kind === "ntrip";
  const headers = ["开始时间", "时长", "服务 / 目标", "来源"];
  if (showBytes) headers.push(showGga ? "流量 / GGA" : "流量");
  headers.push("结束原因与错误");

  const tbody = h("tbody");
  for (const s of recent) {
    const dur = s.end ? fmtDuration(s.end - s.start) : `进行中 (${fmtDuration(nowMs - s.start)})`;
    const targetParts = [serviceLabel(s.service)];
    if (s.target) targetParts.push(s.target);
    if (s.tls) targetParts.push(s.tls);

    const endCell = h("td");
    const endRow = h("div", { class: "badge-row" });
    if (s.err_code) {
      endRow.appendChild(badge(s.err_text || s.err_code, "err"));
    } else if (!s.end) {
      endRow.appendChild(badge("进行中", "ok"));
    } else {
      const endLabel = s.end_text || s.end_code || "已结束";
      const endKind =
        s.end_code === "upstream_closed" || s.end_code === "upstream_silent" || s.end_code === "upstream_error" || s.end_code === "taken_over"
          ? "warn"
          : s.end_code === "device_lost" || s.end_code === "timeout" || s.end_code === "auth" || s.end_code === "protocol" || s.end_code === "error"
            ? "err"
            : "mut";
      endRow.appendChild(badge(endLabel, endKind));
    }
    if (s.err_code && s.end_text) {
      endRow.appendChild(h("span", { class: "muted", text: s.end_text }));
    }
    endCell.appendChild(endRow);
    if (s.err_detail) {
      endCell.appendChild(h("div", { class: "muted mono diag-detail", text: s.err_detail }));
    }

    const cells: HTMLElement[] = [
      h("td", { class: "mono timestamp", text: fmtDateTime(s.start) }),
      h("td", { class: "mono timestamp", text: dur }),
      h("td", { class: "mono", text: targetParts.join(" · ") }),
      h("td", { class: "mono timestamp", text: s.port ? `${s.ip}:${s.port}` : s.ip }),
    ];
    if (showBytes) {
      const statsCell = h("td", { class: "mono" });
      statsCell.appendChild(h("span", { text: fmtBytes(s.bytes) }));
      if (showGga) {
        statsCell.appendChild(document.createTextNode(` · GGA ${s.gga}`));
        const q = ggaQualityInfo(s.gga_quality);
        if (q) {
          statsCell.appendChild(document.createTextNode(" "));
          statsCell.appendChild(badge(q.label, q.kind));
        }
      }
      cells.push(statsCell);
    }
    cells.push(endCell);
    tbody.appendChild(h("tr", {}, ...cells));
  }

  return h(
    "div",
    { class: "table-wrap" },
    h("table", { class: "diag-recent-table" }, h("thead", {}, h("tr", {}, ...headers.map((t) => h("th", { text: t })))), tbody),
  );
}

export interface DiagPanelHandle {
  el: HTMLElement;
  update(lab: any, nowMs?: number): void;
}

export function createDiagPanel(
  kind: DiagKind,
  opts: { onFilterDevice?: (device: string) => void; filterButtonLabel?: string } = {},
): DiagPanelHandle {
  const expanded = new Set<string>();
  let lastLab: any = undefined;
  let lastNow = Date.now();

  const summaryWrap = h("div", { class: "badge-row" });
  const noticeBox = h("div", { class: "info-banner", hidden: true, test: `diag-notice-${kind}` });
  const listWrap = h("div", { class: "diag-list", test: `diag-list-${kind}` });
  const noiseBar = h("div", { class: "diag-noise", hidden: true, test: `diag-noise-${kind}` });

  const searchInput = h("input", {
    type: "search",
    placeholder: "按设备 / IP 筛选",
    "aria-label": "按设备或 IP 筛选诊断列表",
    test: `diag-search-${kind}`,
    oninput: () => draw(),
  });
  const abnormalCb = h("input", {
    type: "checkbox",
    test: `diag-only-abnormal-${kind}`,
    onchange: () => draw(),
  });

  const toolbar = h(
    "div",
    { class: "diag-toolbar" },
    searchInput,
    h("label", { class: "inline" }, abnormalCb, "仅看异常"),
  );

  const el = h(
    "section",
    { class: "card diag-card", test: `diag-panel-${kind}` },
    h("div", { class: "card-head" }, h("h3", { text: KIND_TITLE[kind] }), summaryWrap),
    toolbar,
    noticeBox,
    listWrap,
    noiseBar,
  );

  const draw = (): void => {
    const avail = extractDiag(lastLab, kind);
    const focused = document.activeElement;
    const focusKey = listWrap.contains(focused) ? focused?.getAttribute("data-test") : null;
    clear(summaryWrap);
    clear(listWrap);

    if (avail.status === "unavailable") {
      toolbar.hidden = true;
      noticeBox.hidden = false;
      noticeBox.className = `info-banner ${avail.level}`;
      noticeBox.textContent = avail.reason;
      noiseBar.hidden = true;
      return;
    }
    toolbar.hidden = false;

    if (kind === "mqtt" && avail.mqttLog && !avail.mqttLog.ok) {
      noticeBox.hidden = false;
      noticeBox.className = "info-banner err";
      noticeBox.textContent = `Broker 日志读取异常，当前可能无法更新最新连接状态：${avail.mqttLog.error || "未知原因"}`;
    } else {
      noticeBox.hidden = true;
      noticeBox.textContent = "";
    }

    const total = avail.clients.length;
    const onlineCnt = avail.clients.filter((c) => c.state === "online").length;
    const activeCnt = avail.clients.filter((c) => c.state === "active").length;
    const silentCnt = avail.clients.filter((c) => c.state === "silent").length;
    const abnormalCnt = avail.clients.filter((c) => clientSeverity(c) !== null).length;
    summaryWrap.append(
      badge(`设备 ${total}`, "mut"),
      badge(`在线 ${onlineCnt}`, onlineCnt > 0 ? "ok" : "mut"),
      ...(kind === "http" ? [badge(`近期活跃 ${activeCnt}`, "mut")] : []),
      ...(silentCnt ? [badge(`无应答 ${silentCnt}`, "err")] : []),
      badge(`异常 ${abnormalCnt}`, abnormalCnt > 0 ? "err" : "mut"),
    );

    const visible = filterDiagClients(avail.clients, {
      query: searchInput.value,
      onlyAbnormal: abnormalCb.checked,
    });

    if (!total) {
      listWrap.appendChild(h("div", { class: "empty", text: "暂未发现设备连接记录" }));
    } else if (!visible.length) {
      listWrap.appendChild(h("div", { class: "empty", text: "没有符合当前筛选条件的设备" }));
    } else {
      for (const c of visible) {
        const sev = clientSeverity(c);
        const st = stateInfo(c.state);
        const bs = basisInfo(c.basis);
        const isOpen = expanded.has(c.key);
        const sevClass = sev ? `sev-${sev}` : c.state === "online" || c.state === "active" ? "sev-ok" : "sev-mut";

        const toggleBtn = h("button", {
          class: "sm",
          "aria-expanded": isOpen ? "true" : "false",
          text: isOpen ? `收起会话 (${c.recent.length})` : `最近会话 (${c.recent.length})`,
          test: `diag-toggle-${c.key}`,
          onclick: () => {
            if (expanded.has(c.key)) expanded.delete(c.key);
            else expanded.add(c.key);
            draw();
          },
        });

        const actions = h("div", { class: "btn-group" });
        if (opts.onFilterDevice && c.name && (kind !== "mqtt" || c.basis === "id")) {
          actions.appendChild(
            h("button", {
              class: "sm",
              text: opts.filterButtonLabel ?? "筛选事件",
              test: `diag-filter-${c.key}`,
              onclick: () => opts.onFilterDevice?.(c.name),
            }),
          );
        }
        actions.appendChild(toggleBtn);

        const service = c.current?.service ?? c.service;
        const tls = c.current?.tls ?? c.tls;
        const idRow = h(
          "div",
          { class: "diag-id" },
          h("span", {
            class: `mono diag-name${bs.inferred ? " inferred" : ""}`,
            title: bs.title,
            text: displayClientName(c),
          }),
          h("span", { class: `badge ${bs.kind}`, title: bs.title, text: bs.label }),
          badge(st.label, st.kind),
          c.live > 1 ? badge(`并发 ${c.live} 连接`, "warn") : false,
          service ? badge(serviceLabel(service), "mut") : false,
        );

        const meta = h("div", { class: "diag-meta" });
        const addMeta = (k: string, v: string | HTMLElement, extraClass = "") => {
          meta.appendChild(h("span", { class: `diag-kv ${extraClass}`.trim() }, `${k} `, typeof v === "string" ? h("strong", { class: "mono", text: v }) : v));
        };

        const peerPort = c.current?.port;
        const peerIp = c.current?.ip ?? c.ip;
        addMeta("来源 IP", peerPort ? `${peerIp}:${peerPort}` : peerIp || "—");

        if (c.current) {
          addMeta("当前时长", fmtDuration(lastNow - c.current.start));
          if (c.current.target) addMeta("目标", c.current.target);
          if (kind !== "mqtt") addMeta("本次流量", fmtBytes(c.current.bytes));
          if (c.tcp) {
            if (c.state === "silent") {
              addMeta("TCP", badge(`已 ${fmtDuration(c.tcp.ack_age_ms)} 无应答 · 未确认 ${c.tcp.unacked}`, "err"));
            } else {
              addMeta("RTT", `${c.tcp.rtt_ms} ms`);
            }
          }
        } else {
          addMeta("最近活动", fmtDateTime(c.last_seen));
          addMeta("累计会话", kind === "mqtt" ? `${c.count} 次` : `${c.count} 次 · ${fmtBytes(c.bytes)}`);
          const latest = c.recent[0];
          if (latest?.end_text) {
            addMeta("上次断开", latest.end_text);
          }
        }

        if (kind === "ntrip") {
          const ggaSrc = c.current ?? c.recent[0];
          if (ggaSrc) {
            const q = ggaQualityInfo(ggaSrc.gga_quality);
            const ggaNode = h("span", { class: "badge-row diag-inline-val" }, h("strong", { class: "mono", text: `${ggaSrc.gga} 次` }));
            if (q) ggaNode.appendChild(badge(q.label, q.kind));
            else if (ggaSrc.gga === 0) ggaNode.appendChild(badge("未上报", "warn"));
            addMeta("GGA", ggaNode);
          }
        }

        if (c.user && c.user !== c.name) addMeta("账号", c.user);
        if (tls) addMeta("TLS", tls);

        const item = h("article", { class: `diag-item ${sevClass}`, test: `diag-item-${c.key}` }, h("div", { class: "diag-head" }, idRow, actions), meta);

        if (c.last_error) {
          const le = c.last_error;
          const errLine = h(
            "div",
            { class: `diag-err-line ${le.recovered ? "recovered" : "active"}` },
            badge(
              le.recovered ? (bs.inferred ? "曾出错 · 后续有成功会话" : "曾出错 · 已恢复") : "最近错误 · 未恢复",
              le.recovered ? "ok" : "err",
            ),
            h("span", { text: le.err_text || le.err_code || "连接异常" }),
            h("span", { class: "muted mono", text: fmtDateTime(le.end ?? le.start) }),
            !le.recovered && le.err_detail ? h("span", { class: "muted mono diag-detail", text: le.err_detail }) : false,
          );
          item.appendChild(errLine);
        }

        const extraHints = (Array.isArray(c.hints) ? c.hints : []).filter(
          (hint) => !(hint.level === "err" && c.last_error && !c.last_error.recovered && hint.text === c.last_error.err_text),
        );
        if (extraHints.length) {
          const hintsWrap = h("div", { class: "diag-hints" });
          for (const hint of extraHints) {
            const lvl = hint.level === "err" ? "err" : "warn";
            hintsWrap.appendChild(
              h("div", { class: `diag-hint ${lvl}` }, badge(lvl === "err" ? "排查" : "提示", lvl), h("span", { text: hint.text })),
            );
          }
          item.appendChild(hintsWrap);
        }

        if (isOpen) {
          item.appendChild(h("div", { class: "diag-recent", test: `diag-recent-${c.key}` }, renderRecentTable(kind, c.recent ?? [], lastNow)));
        }

        listWrap.appendChild(item);
      }
    }

    if (focusKey) {
      const button = Array.from(listWrap.querySelectorAll("button")).find((b) => b.dataset.test === focusKey);
      (button ?? searchInput).focus({ preventScroll: true });
    }

    noiseBar.hidden = false;
    clear(noiseBar);
    if (avail.noise.total <= 0) {
      noiseBar.appendChild(h("span", { text: "公网扫描噪声：0 次（扫描器连接与设备列表隔离）" }));
    } else {
      noiseBar.appendChild(
        h("span", {
          text: `已隔离公网扫描噪声：累计 ${avail.noise.total} 次（近期 ${avail.noise.ips} 个 IP，不混入设备列表）`,
        }),
      );
      for (const [reason, count] of avail.noise.reasons) {
        noiseBar.appendChild(badge(`${reason} ×${count}`, "mut"));
      }
    }
  };

  return {
    el,
    update(lab: any, nowMs = Date.now()) {
      lastLab = lab;
      lastNow = nowMs;
      draw();
    },
  };
}

export interface LabEventsHandle {
  el: HTMLElement;
  update(lab: any): void;
  setDeviceFilter(device: string): void;
}

export function createLabEventsCard(servicePrefix: string, title: string, emptyText: string): LabEventsHandle {
  let lastEvents: LabEvent[] = [];
  let deviceOptionsKey = "";

  const countSpan = h("span", { class: "muted mono", test: `events-count-${servicePrefix}` });
  const deviceSelect = h(
    "select",
    {
      "aria-label": "按设备筛选事件",
      test: `events-device-${servicePrefix}`,
      onchange: () => draw(),
    },
    h("option", { value: "", text: "全部设备" }),
  );
  const queryInput = h("input", {
    type: "search",
    placeholder: "搜索设备 / 来源 / 事件 / 详情",
    "aria-label": "搜索事件日志",
    test: `events-query-${servicePrefix}`,
    oninput: () => draw(),
  });
  const showNoiseCb = h("input", {
    type: "checkbox",
    test: `events-noise-${servicePrefix}`,
    onchange: () => draw(),
  });
  const noiseLabelText = h("span", { text: "显示扫描噪声" });
  const clearBtn = h("button", {
    class: "sm",
    text: "清除筛选",
    hidden: true,
    test: `events-clear-filter-${servicePrefix}`,
    onclick: () => {
      deviceSelect.value = "";
      queryInput.value = "";
      draw();
    },
  });

  const tbody = h("tbody", { test: `events-body-${servicePrefix}` });

  const el = h(
    "section",
    { class: "card", test: `events-card-${servicePrefix}` },
    h("div", { class: "card-head" }, h("h3", { text: title }), countSpan),
    h(
      "div",
      { class: "event-toolbar" },
      deviceSelect,
      queryInput,
      h("label", { class: "inline" }, showNoiseCb, noiseLabelText),
      clearBtn,
    ),
    h(
      "div",
      { class: "table-wrap" },
      h(
        "table",
        {},
        h("thead", {}, h("tr", {}, ...["时间", "设备", "服务", "来源", "模式", "事件", "详情"].map((t) => h("th", { text: t })))),
        tbody,
      ),
    ),
  );

  const syncDeviceOptions = (devices: string[], force = false): void => {
    const selected = deviceSelect.value;
    const list = selected && !devices.includes(selected) ? [selected, ...devices] : devices;
    const nextKey = list.join("\0");
    if (nextKey === deviceOptionsKey) return;
    if (!force && typeof document !== "undefined" && document.activeElement === deviceSelect) return;
    deviceOptionsKey = nextKey;
    clear(deviceSelect);
    deviceSelect.appendChild(h("option", { value: "", text: "全部设备" }));
    for (const dev of list) {
      deviceSelect.appendChild(h("option", { value: dev, text: dev }));
    }
    deviceSelect.value = selected;
  };

  const draw = (): void => {
    const res = filterLabEvents(lastEvents, servicePrefix, {
      showNoise: showNoiseCb.checked,
      device: deviceSelect.value,
      query: queryInput.value,
    });
    syncDeviceOptions(res.devices);
    noiseLabelText.textContent = res.hiddenNoise > 0 ? `显示扫描噪声（已隐藏 ${res.hiddenNoise} 条）` : "显示扫描噪声";
    clearBtn.hidden = !deviceSelect.value && !queryInput.value.trim();

    const shown = res.rows.slice(0, 100);
    countSpan.textContent =
      res.hiddenNoise > 0
        ? `显示 ${shown.length} / ${res.rows.length} 条 · 已隐藏 ${res.hiddenNoise} 条噪声`
        : `显示 ${shown.length} / ${res.rows.length} 条`;

    clear(tbody);
    if (!shown.length) {
      const msg =
        res.totalForService === 0
          ? emptyText
          : res.hiddenNoise > 0 && !deviceSelect.value && !queryInput.value.trim()
            ? `暂无设备事件（已隐藏 ${res.hiddenNoise} 条公网扫描噪声，可勾选上方“显示扫描噪声”查看）`
            : "没有符合当前筛选条件的事件";
      tbody.appendChild(h("tr", {}, h("td", { colspan: "7", class: "muted", text: msg })));
      return;
    }

    for (const e of shown) {
      const timeStr = typeof e.t === "number" && Number.isFinite(e.t) ? fmtDateTime(e.t) : e.ts || "—";
      const devCell = h("td", { class: "mono" });
      if (e.noise) {
        devCell.appendChild(badge("噪声", "mut"));
        if (e.device) devCell.appendChild(document.createTextNode(` ${e.device}`));
      } else {
        devCell.textContent = e.device || "—";
        if (e.device && e.device_basis) {
          const basis = basisInfo(e.device_basis);
          devCell.append(" ", h("span", { class: `badge ${basis.kind}`, title: basis.title, text: basis.label }));
        }
      }
      tbody.appendChild(
        h(
          "tr",
          { class: e.noise ? "event-noise-row" : "" },
          h("td", { class: "mono timestamp", text: timeStr }),
          devCell,
          h("td", { class: "mono", text: e.service }),
          h("td", { class: "mono timestamp", text: e.peer }),
          h("td", { class: "mono", text: e.mode }),
          h("td", {}, badge(e.event, eventBadgeKind(e.event))),
          h("td", { class: "mono", text: e.detail }),
        ),
      );
    }
  };

  return {
    el,
    update(lab: any) {
      lastEvents = Array.isArray(lab?.events) ? lab.events : [];
      draw();
    },
    setDeviceFilter(device: string) {
      const d = device.trim();
      if (d) {
        syncDeviceOptions(Array.from(new Set([...(deviceOptionsKey ? deviceOptionsKey.split("\0") : []), d])), true);
        deviceSelect.value = d;
      } else {
        deviceSelect.value = "";
      }
      draw();
      el.scrollIntoView?.({ behavior: "smooth", block: "nearest" });
    },
  };
}
