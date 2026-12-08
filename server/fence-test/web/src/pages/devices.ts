import { api, onWs } from "../api.js";
import { clear, fmtDateTime, h, badge } from "../dom.js";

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
  const devices = new Map<string, any>();
  const body = h("tbody", { test: "device-rows" });
  const info = h("span", { class: "muted" });
  const render = (): void => {
    clear(body);
    const list = [...devices.values()].sort((a, b) => a.sn.localeCompare(b.sn));
    for (const d of list) {
      body.appendChild(
        h(
          "tr",
          { test: `dev-${d.sn}` },
          h("td", {}, h("a", { href: `#/devices/${encodeURIComponent(d.sn)}`, text: d.sn })),
          h("td", {}, badge(d.online ? "在线" : "离线", d.online ? "ok" : "mut")),
          h("td", { test: "sync" }, syncBadge(d.sync_state), " ", h("span", { class: "muted", text: d.sync_note ?? "" })),
          h("td", { text: d.fw ?? "—" }),
          h("td", { text: `${d.slots_used ?? 0}/${d.slots_total ?? 0}` }),
          h("td", { text: d.set_ver ?? "—" }),
          h("td", { class: "mono", text: d.position ? `${d.position.lat.toFixed(6)}, ${d.position.lon.toFixed(6)}` : "—" }),
          h("td", { text: d.queue_pending ? `${d.queue_pending} 待发` : "—" }),
          h("td", {}, d.conflicts_open ? badge(`${d.conflicts_open} 冲突`, "err") : "—"),
          h("td", { text: fmtDateTime(d.last_seen) }),
        ),
      );
    }
    info.textContent = `共 ${list.length} 台`;
  };
  const load = async (): Promise<void> => {
    const r = await api("GET", "/api/devices");
    if (r.status !== 200) return;
    devices.clear();
    for (const d of r.body.devices) devices.set(d.sn, d);
    render();
  };
  const head = ["SN", "在线", "同步状态", "固件", "槽占用", "set_ver", "GGA 位置", "离线队列", "冲突", "最后通信"];
  root.appendChild(
    h(
      "div",
      { class: "card" },
      h("div", { class: "card-head" }, h("h2", {}, "设备列表 ", info), h("button", { class: "primary sm", text: "刷新", onclick: () => void load(), test: "refresh" })),
      h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, ...head.map((t) => h("th", { text: t })))), body)),
    ),
  );
  void load();
  const off = onWs((m) => {
    if (m.t === "device" && m.device) {
      devices.set(m.device.sn, m.device);
      render();
    }
  });
  return off;
}
