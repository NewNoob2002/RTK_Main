import { api, onWs } from "../api.js";
import { clear, fmtDateTime, fmtTime, h, badge } from "../dom.js";

export function logPage(root: HTMLElement): () => void {
  const f: Record<string, string> = { sn: "", dir: "", op: "", code: "", topic: "", q: "", limit: "200" };
  const inputs: Record<string, HTMLInputElement | HTMLSelectElement> = {};
  const body = h("tbody", { test: "log-rows" });
  const count = h("span", { class: "muted" });
  let rows: any[] = [];

  const qs = (extra: Record<string, string> = {}): string => {
    const p = new URLSearchParams();
    for (const [k, v] of Object.entries({ ...f, ...extra })) if (v !== "") p.set(k, v);
    return p.toString();
  };
  const rowEl = (r: any): HTMLElement => {
    const tr = h(
      "tr",
      { test: "log-row" },
      h("td", { class: "mono", text: `${fmtDateTime(r.ts).slice(5)} ${fmtTime(r.ts).slice(9)}` }),
      h("td", { text: r.sn ?? "" }),
      h("td", {}, badge(r.dir, r.dir === "tx" ? "pri" : r.dir === "rx" || r.dir === "in" ? "ok" : "mut")),
      h("td", { class: "mono", text: r.topic }),
      h("td", { text: r.op ?? "" }),
      h("td", { text: r.msg_id ?? "" }),
      h("td", {}, r.code === null || r.code === undefined ? "" : badge(String(r.code), r.code === 0 ? "ok" : "err")),
      h("td", { class: "mono", text: String(r.payload ?? "").slice(0, 140) + (r.note ? `  ⟨${r.note}⟩` : "") }),
    );
    tr.onclick = () => {
      const next = tr.nextElementSibling;
      if (next?.classList.contains("detail")) return next.remove();
      const d = h("tr", { class: "detail" }, h("td", { colspan: "8" }, h("pre", { text: String(r.payload ?? "") })));
      tr.after(d);
    };
    return tr;
  };
  const render = (): void => {
    clear(body);
    for (const r of rows) body.appendChild(rowEl(r));
    count.textContent = `${rows.length} 条`;
  };
  const load = async (): Promise<void> => {
    const r = await api("GET", `/api/mqtt-log?${qs()}`);
    if (r.status === 200) {
      rows = r.body.rows;
      render();
    }
  };
  const field = (key: string, label: string, ph = ""): HTMLElement => {
    const i = h("input", { value: f[key], placeholder: ph, test: `flt-${key}`, oninput: (e: Event) => (f[key] = (e.target as HTMLInputElement).value) });
    inputs[key] = i;
    return h("label", {}, label, i);
  };
  const dir = h("select", { test: "flt-dir", onchange: (e: Event) => (f.dir = (e.target as HTMLSelectElement).value) }, ...[["", "全部"], ["tx", "发送 tx"], ["rx", "协议接收 rx"], ["in", "自定义接收 in"]].map(([v, t]) => h("option", { value: v, text: t })));
  const exp = (fmt: string, text: string): HTMLElement => h("button", { text, test: `export-${fmt}`, onclick: () => (location.href = `/api/mqtt-log/export?${qs({ format: fmt })}`) });
  root.append(
    h(
      "div",
      { class: "card" },
      h("h2", {}, "MQTT 流水 ", count),
      h("div", {}, field("sn", "SN"), h("label", {}, "方向", dir), field("op", "操作", "fence.put"), field("code", "应答码"), field("topic", "主题含"), field("q", "载荷含"), field("limit", "条数")),
      h("div", {}, h("button", { class: "primary", text: "查询", test: "flt-apply", onclick: () => void load() }), " ", exp("json", "导出 JSON"), " ", exp("ndjson", "导出 NDJSON"), " ", exp("csv", "导出 CSV")),
    ),
    h("div", { class: "card" }, h("table", {}, h("thead", {}, h("tr", {}, ...["时间", "SN", "方向", "主题", "操作", "id", "码", "载荷"].map((t) => h("th", { text: t })))), body)),
  );
  void load();
  return onWs((m) => {
    if (m.t !== "log" || !m.row) return;
    const r = m.row;
    if ((f.sn && r.sn !== f.sn) || (f.dir && r.dir !== f.dir) || (f.op && r.op !== f.op) || (f.code && String(r.code) !== f.code) || (f.topic && !String(r.topic).includes(f.topic)) || (f.q && !String(r.payload).includes(f.q))) return;
    rows.unshift(r);
    rows = rows.slice(0, Number(f.limit) || 200);
    render();
  });
}
