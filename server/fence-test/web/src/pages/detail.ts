import { api, onWs } from "../api.js";
import { coordinateEditor } from "../coordinateEditor.js";
import { badge, clear, fmtDateTime, h, toast } from "../dom.js";
import { FenceMap, slotColor, type FenceShape, type Pt } from "../map.js";
import { createCaState, renderCaPanel } from "./ca.js";
import { openConflict } from "./conflict.js";
import { syncBadge } from "./devices.js";

const enc = new TextEncoder();
const WARN_TYPES: Array<[number, string]> = [[1, "1 · 围栏内报警"], [2, "2 · 围栏外报警"]];
const profileLabel = (type: number): string => `Alarm Profile ${type}`;

interface Form {
  slot: number;
  ver: number;
  name: string;
  enable: number;
  led_warn: number;
  beep_warn: number;
  motor_warn: number;
  warn_type: number;
  type: number;
  points: Pt[];
}

export function detailPage(root: HTMLElement, sn: string): () => void {
  let d: any;
  let tab = "fences";
  let selected: number | null = null;
  let form: Form | null = null;
  let coordinates: ReturnType<typeof coordinateEditor> | null = null;
  let formEditor: HTMLElement | null = null;
  let map: FenceMap | undefined;
  const caState = createCaState();
  const enc_sn = encodeURIComponent(sn);

  const head = h("div", { class: "card", test: "detail-head" });
  const side = h("div", { class: "grow" });
  const mapEl = h("div", { class: "map", test: "fence-map" });
  const mapCard = h("div", { class: "grow card fence-map-card" }, h("h3", { text: "地图（OSM）" }), mapEl);
  root.appendChild(h("div", {}, h("a", { href: "#/devices", text: "← 设备列表" })));
  root.appendChild(head);
  root.appendChild(h("div", { class: "row fence-detail" }, mapCard, side));
  map = new FenceMap(mapEl);

  const shapes = (): FenceShape[] => (d?.slots ?? []).filter((s: any) => s.occupied && s.view).map((s: any) => ({ slot: s.slot, name: s.view.name, points: s.view.points, enable: s.view.enable }));

  const load = async (fit = false): Promise<void> => {
    const r = await api("GET", `/api/devices/${enc_sn}`);
    if (r.status !== 200) {
      clear(head);
      head.appendChild(h("p", { text: `加载失败：${r.body?.message ?? r.body?.error ?? r.status}`, class: "badge err" }));
      return;
    }
    d = r.body;
    renderHead();
    renderMap(fit);
    renderSide();
  };

  function renderHead(): void {
    clear(head);
    const pos = d.position ? `${d.position.lat.toFixed(7)}, ${d.position.lon.toFixed(7)}` : "—";
    head.append(
      h("h2", {}, d.sn, " ", badge(d.online ? "在线" : "离线", d.online ? "ok" : "mut"), " ", syncBadge(d.sync_state), " ", h("span", { class: "muted", text: d.sync_note ?? "" })),
      h("table", {}, h("tbody", {}, h("tr", {}, h("th", { text: "GGA 位置" }), h("td", { class: "mono", test: "gga-pos", text: pos }), h("th", { text: "定位状态" }), h("td", { text: d.fix ?? "—" }), h("th", { text: "报警" }), h("td", { text: ["无", "围栏内", "围栏外"][d.alarm] ?? String(d.alarm ?? "—") })), h("tr", {}, h("th", { text: "固件" }), h("td", { text: d.fw ?? "—" }), h("th", { text: "set_ver" }), h("td", { test: "set-ver", text: d.set_ver ?? "—" }), h("th", { text: "profile_rev" }), h("td", { text: d.profile_rev ?? "—" })), h("tr", {}, h("th", { text: "最近 GGA" }), h("td", { class: "mono", colspan: "5", text: d.gga ?? "—" })))),
      h("div", {}, h("button", { text: "立即对账", test: "btn-reconcile", onclick: async () => { const r = await api("POST", `/api/devices/${enc_sn}/reconcile`, {}); toast(`对账：${r.body?.sync_state ?? r.status}`, r.status === 200 ? "ok" : "err"); void load(); } })),
    );
    const open = d.conflicts ?? [];
    if (open.length) {
      head.append(h("div", { test: "conflict-banner" }, badge(`${open.length} 个未处理冲突`, "err"), " ", ...open.map((c: any) => h("button", { text: `查看 #${c.id} (${c.kind}${c.slot ?? ""})`, onclick: () => openConflict(c, () => void load()) }))));
    }
  }

  function renderMap(fit: boolean): void {
    map?.setFences(shapes().filter((shape) => shape.slot !== form?.slot), selected, form ? undefined : selectSlot);
    map?.setDevicePos(d.position ?? null, d.sn);
    if (fit) map?.fit(shapes(), d.position);
  }

  function selectSlot(slot: number): void {
    selected = slot;
    renderMap(false);
    renderSide();
  }

  function startEdit(slot: number): void {
    const s = d.slots[slot];
    const v = s?.view;
    form = { slot, ver: s?.ver ?? 0, name: v?.name ?? "", enable: v?.enable ?? 1, led_warn: v?.led_warn ?? 1, beep_warn: v?.beep_warn ?? 1, motor_warn: v?.motor_warn ?? 1, warn_type: v?.warn_type ?? 1, type: v?.type ?? 0, points: v ? v.points.map((p: Pt) => ({ ...p })) : [] };
    const draft = form;
    coordinates = coordinateEditor(draft.points, d.caps.limits.max_points, (points) => {
      draft.points = points;
      map?.setEditPoints(points);
    }, (points) => map?.fitPoints(points));
    formEditor = editor(draft, coordinates.element);
    selected = slot;
    renderMap(false);
    map?.startEdit(draft.points, slotColor(slot), coordinates.apply);
    if (draft.points.length) map?.fitPoints(draft.points);
    tab = "fences";
    renderSide();
  }
  function stopEdit(): void {
    form = null;
    coordinates = null;
    formEditor = null;
    map?.stopEdit();
    renderMap(false);
    renderSide();
  }

  async function save(): Promise<void> {
    if (!form) return;
    const f = form;
    if (enc.encode(f.name).length === 0 || enc.encode(f.name).length > 16) return toast("名称需 1–16 字节（UTF-8）", "err");
    const pointError = coordinates?.saveError();
    if (pointError) return toast(pointError, "err");
    if (f.points.length < 3) return toast("至少需要 3 个顶点", "err");
    if (f.points.length > d.caps.limits.max_points) return toast(`最多允许 ${d.caps.limits.max_points} 个顶点`, "err");
    if (f.type >= d.caps.limits.types) return toast("请选择设备支持的 Alarm Profile", "err");
    const { slot, ver, ...view } = f;
    const r = await api("PUT", `/api/devices/${enc_sn}/fences/${slot}`, { ...view, if_ver: ver });
    handleWrite(r, () => { if (form === f) stopEdit(); });
  }

  function handleWrite(r: { status: number; body: any }, ok?: () => void): void {
    if (r.status === 200) {
      toast("已写入设备并确认", "ok");
      ok?.();
    } else if (r.status === 202) {
      toast(`设备离线：已排队，${Math.round((r.body.ttl_ms ?? 0) / 1000)} s 内上线将下发`, "warn");
      ok?.();
    } else if (r.status === 409 && r.body?.conflict_id) {
      ok?.();
      void api("GET", `/api/conflicts?sn=${enc_sn}&status=open`).then((cr) => {
        const c = (cr.body.conflicts as any[]).find((x) => x.id === r.body.conflict_id);
        if (c) openConflict(c, () => void load());
      });
    } else {
      toast(`写入失败：${r.body?.message ?? r.body?.msg ?? r.body?.error ?? r.status}`, "err");
    }
    void load();
  }

  async function del(slot: number): Promise<void> {
    if (!confirm(`删除槽 ${slot}？`)) return;
    const r = await api("DELETE", `/api/devices/${enc_sn}/fences/${slot}?if_ver=${d.slots[slot].ver}`);
    handleWrite(r);
  }

  function fencesTab(): HTMLElement {
    const box = h("div");
    const tb = h("tbody", { test: "slot-rows" });
    for (const s of d.slots as any[]) {
      tb.appendChild(
        h(
          "tr",
          { class: "slot-row" + (selected === s.slot ? " sel" : ""), test: `slot-${s.slot}` },
          h("td", {}, h("span", { class: "sw" }), `${s.slot}`),
          h("td", { text: s.occupied ? s.view?.name ?? "?" : "（空）" }),
          h("td", { text: `v${s.ver}` }),
          h("td", { text: s.occupied && s.view ? `${s.view.points.length} 点` : "" }),
          h("td", { text: s.occupied && s.view ? profileLabel(s.view.type) : "" }),
          h("td", {}, h("button", { text: s.occupied ? "编辑" : "新建", test: `edit-${s.slot}`, onclick: () => startEdit(s.slot) }), " ", s.occupied ? h("button", { class: "danger", text: "删除", test: `del-${s.slot}`, onclick: () => void del(s.slot) }) : null, " ", s.occupied ? h("button", { text: "定位", onclick: () => { selectSlot(s.slot); map?.fitPoints(s.view.points); } }) : null),
        ),
      );
      (tb.lastChild as HTMLElement).querySelector(".sw")!.setAttribute("style", `background:${slotColor(s.slot)}`);
    }
    box.append(h("div", { class: "slot-table" }, h("table", {}, h("thead", {}, h("tr", {}, ...["槽", "名称", "版本", "顶点", "Type", "操作"].map((t) => h("th", { text: t })))), tb)));
    if (formEditor) box.append(formEditor);
    return box;
  }

  function editor(f: Form, pointEditor: HTMLElement): HTMLElement {
    const bool = (k: "enable" | "led_warn" | "beep_warn" | "motor_warn", label: string): HTMLElement => h("label", { class: "inline" }, h("input", { type: "checkbox", checked: f[k] === 1, test: `f-${k}`, onchange: (e: Event) => (f[k] = (e.target as HTMLInputElement).checked ? 1 : 0) }), label);
    const nameBytes = h("span", { class: "muted", text: `${enc.encode(f.name).length}/16 B` });
    const types = d.caps.limits.types as number;
    const typeSelect = h("select", { test: "f-type", onchange: (e: Event) => (f.type = Number((e.target as HTMLSelectElement).value)) },
      ...Array.from({ length: types }, (_, type) => h("option", { value: String(type), text: profileLabel(type) })),
      f.type >= types ? h("option", { value: String(f.type), text: `${profileLabel(f.type)}（设备不支持）`, disabled: true }) : null);
    typeSelect.value = String(f.type);
    return h(
      "div",
      { class: "card", test: "fence-editor" },
      h("h3", { text: `编辑槽 ${f.slot}（基于 v${f.ver}）` }),
      h("label", {}, "名称（≤16 字节）", h("input", { value: f.name, test: "f-name", oninput: (e: Event) => { f.name = (e.target as HTMLInputElement).value; nameBytes.textContent = `${enc.encode(f.name).length}/16 B`; } }), nameBytes),
      h("label", {}, "预警类型", h("select", { test: "f-warn_type", onchange: (e: Event) => (f.warn_type = Number((e.target as HTMLSelectElement).value)) }, ...WARN_TYPES.map(([v, t]) => h("option", { value: String(v), text: t, ...(f.warn_type === v ? { selected: "" } : {}) })))),
      h("label", {}, "围栏 Type", typeSelect),
      h("div", {}, bool("enable", "启用"), bool("led_warn", "LED"), bool("beep_warn", "蜂鸣"), bool("motor_warn", "马达")),
      pointEditor,
      h("div", {}, h("button", { class: "primary", text: "保存到设备", test: "f-save", onclick: () => void save() }), " ", h("button", { text: "取消", test: "f-cancel", onclick: stopEdit })),
    );
  }

  function profilesTab(): HTMLElement {
    const box = h("div", {}, h("p", { class: "muted", text: `profile_rev = ${d.profile_rev ?? "—"}；保存时携带 if_profile_rev 做乐观并发。` }));
    const profiles = (d.profiles ?? []) as any[];
    if (!profiles.length) box.appendChild(h("p", { class: "muted", text: "设备未提供报警档案（或尚未同步）。" }));
    for (const p of profiles) {
      const mode = h("select", { test: `p${p.type}-mode` }, ...[0, 1, 2, 3].map((m) => h("option", { value: String(m), text: String(m), ...(p.mode === m ? { selected: "" } : {}) })));
      const sound = h("input", { type: "number", value: String(p.sound), min: 0, max: Math.max(0, (d.caps?.limits?.sounds ?? 256) - 1), test: `p${p.type}-sound` });
      const blink = h("input", { value: p.blink_ms === null ? "" : String(p.blink_ms), placeholder: "留空=null；0 或 100–2000", test: `p${p.type}-blink` });
      const motor = h("input", { type: "checkbox", checked: !!p.motor, test: `p${p.type}-motor` });
      box.appendChild(
        h(
          "div",
          { class: "card", test: `profile-${p.type}` },
          h("h3", { text: `${profileLabel(p.type)}（rev ${p.profile_rev}）` }),
          h("label", {}, "mode", mode),
          h("label", {}, "sound", sound),
          h("label", {}, "blink_ms", blink),
          h("label", { class: "inline" }, motor, "motor"),
          h("button", { class: "primary", text: "保存", test: `p${p.type}-save`, onclick: async () => {
            const t = blink.value.trim();
            const b = t === "" ? null : Number(t);
            if (b !== null && !(Number.isInteger(b) && (b === 0 || (b >= 100 && b <= 2000)))) return toast("blink_ms 必须为空、0 或 100–2000", "err");
            const r = await api("PUT", `/api/devices/${enc_sn}/profiles/${p.type}`, { mode: Number(mode.value), sound: Number(sound.value), blink_ms: b, motor: motor.checked ? 1 : 0, if_profile_rev: d.profile_rev });
            handleWrite(r);
          } }),
        ),
      );
    }
    return box;
  }

  function queueTab(): HTMLElement {
    const q = (d.queue ?? []) as any[];
    const box = h("div");
    box.appendChild(h("h3", { text: "离线队列" }));
    if (!q.length) box.appendChild(h("p", { class: "muted", text: "无记录。" }));
    else
      box.appendChild(
        h("table", {}, h("thead", {}, h("tr", {}, ...["#", "操作", "状态", "到期", ""].map((t) => h("th", { text: t })))), h("tbody", { test: "queue-rows" }, ...q.map((it) => h("tr", {}, h("td", { text: it.id ?? it.qid }), h("td", { text: `${it.op}${it.slot !== null && it.slot !== undefined ? ` 槽${it.slot}` : ""}` }), h("td", {}, badge(it.status, it.status === "pending" ? "warn" : it.status === "done" ? "ok" : "mut")), h("td", { text: fmtDateTime(it.expires_at) }), h("td", {}, it.status === "pending" ? h("button", { text: "丢弃", onclick: async () => { await api("DELETE", `/api/queue/${it.id ?? it.qid}`); void load(); } }) : null))))),
      );
    return box;
  }

  function eventsTab(): HTMLElement {
    const tb = h("tbody", { test: "dev-events" });
    const box = h("div", {}, h("table", {}, h("thead", {}, h("tr", {}, ...["时间", "类型", "数据"].map((t) => h("th", { text: t })))), tb));
    void api("GET", `/api/events?sn=${enc_sn}&limit=100`).then((r) => {
      for (const e of r.body?.events ?? []) tb.appendChild(h("tr", {}, h("td", { text: fmtDateTime(e.ts) }), h("td", { text: e.kind }), h("td", { class: "mono", text: JSON.stringify(e.data) })));
    });
    return box;
  }

  function renderSide(): void {
    clear(side);
    if (!d) return;
    const tabs = h("div", { class: "tabs" }, ...[["fences", "围栏（10 槽）"], ["profiles", "报警档案"], ["ca", "CA 证书 (CA3)"], ["queue", "队列"], ["events", "事件"]].map(([k, t]) => h("button", { text: t, class: tab === k ? "active" : "", test: `tab-${k}`, onclick: () => { tab = k; renderSide(); } })));
    const content =
      tab === "fences"
        ? fencesTab()
        : tab === "profiles"
          ? profilesTab()
          : tab === "ca"
            ? renderCaPanel(sn, !!d.ca3_supported, !!d.online, caState, renderSide)
            : tab === "queue"
              ? queueTab()
              : eventsTab();
    side.append(h("div", { class: "card" }, tabs, content));
  }

  void load(true);
  const off = onWs((m) => {
    if (m.t === "device" && m.device?.sn === sn && !form) void load();
    else if (m.t === "queue" || m.t === "batch") void load();
    else if (m.t === "ca" && m.sn === sn && m.event) {
      caState.caEvents.unshift({ ts: Date.now(), data: m.event });
      caState.caEvents = caState.caEvents.slice(0, 20);
      if (tab === "ca") renderSide();
    }
  });
  return () => {
    off();
    map?.destroy();
  };
}
