import { api, onWs } from "../api.js";
import { clear, fmtDateTime, h, badge } from "../dom.js";

export function eventsPage(root: HTMLElement): () => void {
  let sn = "";
  let kind = "";
  let rows: any[] = [];
  const body = h("tbody", { test: "event-rows" });
  const render = (): void => {
    clear(body);
    for (const e of rows) {
      body.appendChild(h("tr", { test: "event-row" }, h("td", { text: fmtDateTime(e.ts) }), h("td", { text: e.sn ?? "" }), h("td", {}, badge(e.kind, "pri")), h("td", { class: "mono", text: JSON.stringify(e.data) })));
    }
  };
  const load = async (): Promise<void> => {
    const p = new URLSearchParams({ limit: "300" });
    if (sn) p.set("sn", sn);
    if (kind) p.set("kind", kind);
    const r = await api("GET", `/api/events?${p}`);
    if (r.status === 200) {
      rows = r.body.events;
      render();
    }
  };
  root.appendChild(
    h(
      "div",
      { class: "card" },
      h("h2", { text: "事件" }),
      h("label", {}, "SN", h("input", { test: "ev-sn", oninput: (e: Event) => (sn = (e.target as HTMLInputElement).value) })),
      h("label", {}, "类型", h("input", { test: "ev-kind", placeholder: "fence.alarm / dev.ca / conflict / online …", oninput: (e: Event) => (kind = (e.target as HTMLInputElement).value) })),
      h("button", { class: "primary", text: "查询", onclick: () => void load() }),
      h("table", {}, h("thead", {}, h("tr", {}, ...["时间", "SN", "类型", "数据"].map((t) => h("th", { text: t })))), body),
    ),
  );
  void load();
  return onWs((m) => {
    if (m.t !== "event" || !m.event) return;
    if ((sn && m.event.sn !== sn) || (kind && m.event.kind !== kind)) return;
    rows.unshift(m.event);
    rows = rows.slice(0, 300);
    render();
  });
}
