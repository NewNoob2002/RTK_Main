import { api, onWs, onWsState, wsState } from "../api.js";
import { fmtDateTime, h, badge, toast, debounce } from "../dom.js";
import { alarmBadges, battery, capabilityBadges, fixBadge, hasFenceAlarm, signal, type DeviceSummary } from "./deviceStatus.js";

export const SYNC_LABEL: Record<string, [string, string]> = {
  unknown: ["未知", "mut"],
  syncing: ["同步中", "pri"],
  synced: ["已同步", "ok"],
  stale: ["待对账", "warn"],
  conflict: ["冲突", "err"],
  offline: ["离线", "mut"],
  error: ["错误", "err"],
};
export const syncBadge = (s: string): HTMLElement => {
  const [t, k] = SYNC_LABEL[s] ?? [s, "mut"];
  return badge(t, k);
};

export function devicesPage(root: HTMLElement): () => void {
  const devices = new Map<string, DeviceSummary>();
  const body = h("tbody", { test: "device-rows" });
  const info = h("span", { class: "muted" });
  const online = h("strong");
  const offline = h("strong");
  const alarms = h("strong");
  const search = h("input", { type: "search", placeholder: "搜索 SN 或固件", "aria-label": "搜索设备", oninput: () => render() });
  const filter = h("select", { "aria-label": "筛选设备", onchange: () => render() },
    ...[["all", "全部设备"], ["online", "仅在线"], ["offline", "仅离线"], ["alarm", "有报警"], ["v11", "支持 v1.1"]].map(([value, text]) => h("option", { value, text })));
  const hasAlarm = (d: DeviceSummary) => d.online && (hasFenceAlarm(d) || d.health.remote_alarm === 1);
  let alive = true;
  let loading = false;

  function render(): void {
    const all = [...devices.values()];
    const query = search.value.trim().toLowerCase();
    const list = all.filter((d) => {
      if (query && !`${d.sn} ${d.fw ?? ""}`.toLowerCase().includes(query)) return false;
      if (filter.value === "online") return d.online;
      if (filter.value === "offline") return !d.online;
      if (filter.value === "alarm") return hasAlarm(d);
      if (filter.value === "v11") return d.capabilities.supportsProfileList || d.capabilities.supportsRemoteAlarm || !!d.telemetry;
      return true;
    }).sort((a, b) => Number(b.online) - Number(a.online) || a.sn.localeCompare(b.sn));
    const live = all.filter((d) => d.online).length;
    online.textContent = String(live);
    offline.textContent = String(all.length - live);
    alarms.textContent = String(all.filter(hasAlarm).length);
    info.textContent = `${list.length} / ${all.length} 台`;
    const rows = list.map((d) => h("tr", { test: `dev-${d.sn}` },
      h("td", {}, h("a", { href: `#/devices/${encodeURIComponent(d.sn)}`, class: "device-link mono", text: d.sn }),
        h("div", { class: "badge-row" }, ...capabilityBadges(d)), h("small", { class: "muted", text: d.fw ?? "—" })),
      h("td", {}, badge(d.online ? "在线" : "离线", d.online ? "ok" : "mut"),
        h("div", { class: "badge-row", test: "sync", title: d.sync_note }, syncBadge(d.sync_state), d.conflicts_open > 0 && badge(`${d.conflicts_open} 冲突`, "err"))),
      h("td", {}, fixBadge(d.fix), h("div", { class: "badge-row" }, d.health.net_rtk === undefined ? null : badge(d.health.net_rtk ? "网络 RTK" : "无网络差分", d.health.net_rtk ? "ok" : "mut"))),
      h("td", {}, battery(d.health), h("div", {}, signal(d.health.csq))),
      h("td", {}, h("div", { class: "badge-row" }, ...alarmBadges(d))),
      h("td", { class: "mono" }, h("div", { text: `set ${d.telemetry?.set_ver ?? d.set_ver ?? "—"}` }), h("div", { text: `profile ${d.telemetry?.profile_rev ?? d.profile_rev ?? "—"}` })),
      h("td", { class: "timestamp", text: fmtDateTime(d.last_seen) }),
    ));
    body.replaceChildren(...(rows.length ? rows : [h("tr", {}, h("td", { colspan: "7", class: "empty", text: "没有符合条件的设备" }))]));
  }

  const renderSoon = debounce(render);
  const load = async (): Promise<void> => {
    if (loading) return;
    loading = true;
    try {
      const r = await api<{ devices: DeviceSummary[] }>("GET", "/api/devices");
      if (!alive) return;
      if (r.status !== 200) return toast("读取设备列表失败", "err");
      for (const d of r.body.devices) {
        if ((devices.get(d.sn)?.last_seen ?? 0) <= d.last_seen) devices.set(d.sn, d);
      }
      render();
    } finally {
      loading = false;
    }
  };

  const kpi = (label: string, value: HTMLElement) => h("div", { class: "fleet-kpi" }, h("span", { text: label }), value);
  root.append(
    h("div", { class: "page-head" }, h("h2", { text: "设备总览" }), h("button", { class: "sm", text: "刷新", onclick: () => void load(), test: "refresh" })),
    h("div", { class: "fleet-metrics" }, kpi("在线设备", online), kpi("离线设备", offline), kpi("报警中", alarms)),
    h("section", { class: "card" },
      h("div", { class: "card-head" }, h("div", { class: "device-filters" }, search, filter), info),
      h("div", { class: "table-wrap" }, h("table", { class: "fleet-table" },
        h("thead", {}, h("tr", {}, ...["设备 / 协议", "连接 / 同步", "定位", "电量 / 4G", "报警", "修订号", "最近活跃"].map((text) => h("th", { text })))), body))),
  );
  render();
  const off = onWs((m) => {
    if (m.t === "device" && m.device) {
      devices.set(m.device.sn, m.device);
      renderSoon();
    }
  });
  const offState = onWsState(() => { if (wsState.connected) void load(); });
  void load();
  return () => { alive = false; off(); offState(); renderSoon.cancel(); };
}
