import { api, onWs } from "../api.js";
import { badge, debounce, fmtTime, h } from "../dom.js";

interface DeviceEvent { id: number; ts: number; kind: string; data: unknown }
interface Packet { id: number; ts: number; dir: string; op: string | null; topic: string | null; code: number | null; payload: string | null; note: string | null }

export function deviceActivity(sn: string) {
  const events = new Map<number, DeviceEvent>();
  const logs = new Map<number, Packet>();
  const eventBody = h("tbody", { test: "dev-events" });
  const logBody = h("tbody", { test: "dev-log" });
  const snQuery = `sn=${encodeURIComponent(sn)}&limit=60`;
  const packetDetails = (title: string, data: string) => h("details", {}, h("summary", { text: title }), h("pre", { class: "mono", text: data }));
  function table(title: string, columns: string[], body: HTMLElement) {
    return h("section", { class: "card" }, h("h3", { text: title }), h("div", { class: "table-wrap activity-table" },
      h("table", {}, h("thead", {}, h("tr", {}, ...columns.map((text) => h("th", { text })))), body)));
  }
  function newest<T extends { id: number }>(rows: Map<number, T>): T[] {
    const sorted = [...rows.values()].sort((a, b) => b.id - a.id);
    for (const row of sorted.slice(60)) rows.delete(row.id);
    return sorted.slice(0, 60);
  }
  const eventRows = new Map<number, HTMLElement>();
  const logRows = new Map<number, HTMLElement>();
  function update<T extends { id: number }>(body: HTMLElement, values: Map<number, T>, nodes: Map<number, HTMLElement>, row: (v: T) => HTMLElement): void {
    for (const item of newest(values).reverse()) {
      if (nodes.has(item.id)) continue;
      const node = row(item);
      nodes.set(item.id, node);
      const before = Array.from(body.children).find((child) => Number((child as HTMLElement).dataset.id) < item.id);
      body.insertBefore(node, before ?? null);
    }
    for (const [id, node] of nodes) {
      if (!values.has(id)) { node.remove(); nodes.delete(id); }
    }
  }
  const render = debounce(() => {
    update(eventBody, events, eventRows, (e) => h("tr", { "data-id": e.id }, h("td", { text: fmtTime(e.ts) }),
      h("td", {}, packetDetails(e.kind, JSON.stringify(e.data, null, 2)))));
    update(logBody, logs, logRows, (r) => h("tr", { "data-id": r.id }, h("td", { text: fmtTime(r.ts) }),
      h("td", {}, badge(r.dir, r.dir === "tx" ? "pri" : "mut")),
      h("td", {}, packetDetails(r.op ?? r.topic ?? "—", [r.payload, r.note].filter(Boolean).join("\n"))),
      h("td", {}, r.code === null ? "—" : badge(String(r.code), r.code === 0 ? "ok" : "err"))));
  });
  let active = true;
  void Promise.all([api("GET", `/api/events?${snQuery}`), api("GET", `/api/mqtt-log?${snQuery}`)]).then(([e, l]) => {
    if (!active) return;
    for (const event of e.body?.events ?? []) events.set(event.id, event);
    for (const row of l.body?.rows ?? []) logs.set(row.id, row);
    render();
  });
  const off = onWs((m) => {
    if (m.t === "event" && m.event?.sn === sn) { events.set(m.event.id, m.event); render(); }
    if (m.t === "log" && m.row?.sn === sn) { logs.set(m.row.id, m.row); render(); }
  });
  return {
    element: h("div", { class: "grid-2" },
      table("设备事件", ["时间", "事件"], eventBody),
      table("MQTT 收发流水", ["时间", "方向", "操作 / 主题", "结果码"], logBody)),
    dispose: () => { active = false; render.cancel(); off(); },
  };
}
