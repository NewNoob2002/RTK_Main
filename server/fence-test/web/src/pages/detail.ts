import { api, onWs, onWsState, wsState } from "../api.js";
import { coordinateEditor } from "../coordinateEditor.js";
import { badge, debounce, fmtDateTime, h, toast } from "../dom.js";
import { FenceMap, slotColor, type FenceShape, type Pt } from "../map.js";
import { createCaState, renderCaPanel, updateCaEvents } from "./ca.js";
import { openConflict } from "./conflict.js";
import { syncBadge } from "./devices.js";
import { capabilityBadges, type DeviceSummary } from "./deviceStatus.js";
import { deviceOverview } from "./overview.js";
import { profilesPanel, type ProfileDraft } from "./profiles.js";
import { deviceActivity } from "./deviceActivity.js";
import { PROTO } from "../../../protocol/codes.js";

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

export function detailPage(root: HTMLElement, sn: string, initialTab = "overview"): () => void {
  let d: any;
  let tab = initialTab;
  let alive = true;
  let loadGeneration = 0;
  let latestSummary: DeviceSummary | undefined;
  let batchDraft: { version: number; text: string } | undefined;
  let activity: ReturnType<typeof deviceActivity> | undefined;
  let lastMapPosition = "";
  let loadedSetVer: number | null;
  let loadedProfileRev: number | null;
  const profileDrafts = new Map<number, ProfileDraft>();
  let selected: number | null = null;
  let form: Form | null = null;
  let coordinates: ReturnType<typeof coordinateEditor> | null = null;
  let formEditor: HTMLElement | null = null;
  let map: FenceMap | undefined;
  const caState = createCaState();
  const enc_sn = encodeURIComponent(sn);
  const path = `/api/devices/${enc_sn}`;

  const online = h("span", { class: "badge-row" });
  const info = h("span", { class: "muted" });
  const setVersion = h("span", { class: "mono", test: "set-ver" });
  const head = h("header", { class: "device-header", test: "detail-head" },
    h("div", {},
      h("a", { href: "#/devices", class: "back-link", text: "‹ 设备总览" }),
      h("div", { class: "device-title" }, h("h2", { text: sn }), online),
      h("div", { class: "device-meta" }, info, setVersion)),
    h("button", { text: "立即对账", test: "btn-reconcile", onclick: async (e) => {
      const button = e.currentTarget as HTMLButtonElement;
      button.disabled = true;
      const r = await api("POST", `${path}/reconcile`);
      button.disabled = false;
      toast(r.body?.ok ? "设备已对账" : `对账失败：${r.body?.sync_note ?? r.body?.message ?? r.status}`, r.body?.ok ? "ok" : "err");
      void load();
    } }));
  const conflicts = h("div");
  const tabs = h("nav", { class: "tabs detail-tabs", "aria-label": "设备详情导航" });
  const side = h("div", { class: "detail-panel" });
  const mapEl = h("div", { class: "map", test: "fence-map" });
  const mapTitle = h("h3", { text: "实时位置与围栏" });
  const mapCard = h("section", { class: "card fence-map-card" }, h("div", { class: "card-head" }, mapTitle,
    h("button", { class: "sm", text: "定位到设备与围栏", onclick: () => map?.fit(shapes(), d?.position) })), mapEl);
  const overview = deviceOverview(path, () => void load(), () => alive);
  const workspace = h("div", { class: "device-workspace with-map" }, mapCard, side);
  root.append(head, conflicts, tabs, workspace);
  map = new FenceMap(mapEl);

  const shapes = (): FenceShape[] => (d?.slots ?? []).filter((s: any) => s.occupied && s.view).map((s: any) => ({ slot: s.slot, name: s.view.name, points: s.view.points, enable: s.view.enable }));

  async function load(fit = false, forcePanel = false): Promise<void> {
    const generation = ++loadGeneration;
    const summaryAtStart = latestSummary;
    const r = await api("GET", path);
    if (!alive || generation !== loadGeneration) return;
    if (r.status !== 200) {
      if (!d) side.replaceChildren(h("p", { class: "badge err", text: `加载失败：${r.body?.message ?? r.body?.error ?? r.status}` }));
      else toast(`刷新设备失败：${r.body?.message ?? r.status}`, "err");
      return;
    }
    const initial = !d;
    const needsPanel = !d || loadedSetVer !== r.body.set_ver || loadedProfileRev !== r.body.profile_rev ||
      d.caps?.limits.slots !== r.body.caps?.limits.slots ||
      JSON.stringify(d.queue) !== JSON.stringify(r.body.queue);
    d = r.body;
    loadedSetVer = d.set_ver;
    loadedProfileRev = d.profile_rev;
    if (latestSummary && latestSummary !== summaryAtStart && latestSummary.last_seen >= d.last_seen) Object.assign(d, latestSummary);
    renderLive();
    renderConflicts();
    if (fit || needsPanel || forcePanel) renderMap(fit);
    const showChanges = tab === "queue" || (tab === "fences" && !form && !batchDraft) || (tab === "profiles" && !profileDrafts.size);
    if (initial || forcePanel || (needsPanel && showChanges)) renderSide();
    if (!tabs.firstChild) renderTabs();
  }

  function renderLive(): void {
    if (!d) return;
    online.replaceChildren(d.enabled ? badge(d.online ? "在线" : "离线", d.online ? "ok" : "mut") : badge("已暂停", "warn"), syncBadge(d.sync_state), ...capabilityBadges(d));
    info.textContent = [d.alias, d.fw, d.sync_note, fmtDateTime(d.last_seen)].filter(Boolean).join(" · ");
    setVersion.textContent = `set ${d.set_ver ?? "—"} · profile ${d.profile_rev ?? "—"}`;
    if (tab === "overview") overview.update(d);
    const posKey = JSON.stringify(d.position);
    if (lastMapPosition !== posKey) {
      map?.setDevicePos(d.position ?? null, sn);
      lastMapPosition = posKey;
    }
    const refresh = side.querySelector<HTMLButtonElement>('[data-test="profiles-refresh"]');
    if (refresh) refresh.disabled = !d.online || refresh.dataset.busy === "true";
    for (const action of side.querySelectorAll<HTMLButtonElement>("[data-ca-action]")) {
      action.disabled = !d.online || !d.capabilities.supportsCa3;
    }
  }

  function renderConflicts(): void {
    const open = d.conflicts ?? [];
    conflicts.hidden = !open.length;
    conflicts.className = "conflict-strip";
    conflicts.replaceChildren(h("div", { class: "btn-group", test: "conflict-banner" }, badge(`${open.length} 个未处理冲突`, "err"),
      ...open.map((c: any) => h("button", { class: "sm", text: `查看 #${c.id}（${c.kind}${c.slot ?? ""}）`, onclick: () => openConflict(c, () => void load(false, true)) }))));
  }

  function renderMap(fit: boolean): void {
    map?.setFences(shapes().filter((shape) => shape.slot !== form?.slot || tab === "overview"), selected,
      tab === "fences" && !form ? selectSlot : undefined);
    if (fit) map?.fit(shapes(), d.position);
  }

  function selectSlot(slot: number): void {
    selected = slot;
    renderMap(false);
    renderSide();
  }

  function startEdit(slot: number): void {
    const s = d.slots.find((s: { slot: number }) => s.slot === slot);
    const v = s?.view;
    form = { slot, ver: s?.ver ?? 0, name: v?.name ?? "", enable: v?.enable ?? 1, led_warn: v?.led_warn ?? 1, beep_warn: v?.beep_warn ?? 1, motor_warn: v?.motor_warn ?? 1, warn_type: v?.warn_type ?? 1, type: v?.type ?? 0, points: v ? v.points.map((p: Pt) => ({ ...p })) : [] };
    const draft = form;
    coordinates = coordinateEditor(draft.points, d.caps?.limits.max_points ?? PROTO.MAX_WIRE_POINTS, (points) => {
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
    const maxPoints = d.caps?.limits.max_points ?? PROTO.MAX_WIRE_POINTS;
    if (f.points.length > maxPoints) return toast(`最多允许 ${maxPoints} 个顶点`, "err");
    if (!Number.isInteger(f.type) || f.type < 0 || f.type >= (d.caps?.limits.types ?? 256)) return toast("请选择设备支持的 Alarm Profile", "err");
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
      if (alive && r.body.conflict) openConflict(r.body.conflict, () => void load(false, true));
      else void api("GET", `/api/conflicts?sn=${enc_sn}&status=open`).then((cr) => {
        const c = cr.body?.conflicts?.find((x: any) => x.id === r.body.conflict_id);
        if (alive && c) openConflict(c, () => void load(false, true));
      });
    } else {
      toast(`写入失败：${r.body?.message ?? r.body?.msg ?? r.body?.error ?? r.status}`, "err");
    }
    void load(false, r.status === 200 || r.status === 202 || !!r.body?.conflict_id);
  }

  async function del(slot: number): Promise<void> {
    if (!confirm(`删除槽 ${slot}？`)) return;
    const item = (d?.slots ?? []).find((s: { slot: number }) => s.slot === slot);
    if (!item) return toast("槽信息未同步", "err");
    const r = await api("DELETE", `/api/devices/${enc_sn}/fences/${slot}?if_ver=${item.ver}`);
    handleWrite(r);
  }

  function fencesTab(): HTMLElement {
    const box = h("section", { class: "card" }, h("h3", { text: "围栏槽位" }));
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
    if (!d.caps && !d.online && !formEditor) {
      const slot = h("input", { type: "number", min: 0, max: 255, value: "0", required: "", test: "provision-slot" });
      box.append(h("p", { class: "muted", text: "上线同步后，仅当目标槽版本仍为 0 时才会下发预配围栏。" }),
        h("form", { onsubmit: (e) => { e.preventDefault(); startEdit(slot.valueAsNumber); } },
          h("label", {}, "目标槽号", slot),
          h("button", { text: "离线预配围栏", test: "provision-start" })));
    } else if (!d.slots.length && !formEditor) box.append(h("p", { class: "empty", text: "暂无已同步的围栏槽位" }));
    if (formEditor) box.append(formEditor);
    if (["fence.sync.begin", "fence.sync.commit", "fence.sync.abort"].every((op) => d.caps?.ops[op] === 1)) {
      if (!batchDraft) {
        box.append(h("button", { class: "sm", text: "编辑整套围栏", test: "batch-open", onclick: () => {
          batchDraft = { version: loadedSetVer!, text: JSON.stringify(d.slots.filter((s: any) => s.occupied).map((s: any) => ({ slot: s.slot, ...s.view })), null, 2) };
          renderSide();
        } }));
      } else {
        const draft = batchDraft;
        const input = h("textarea", { class: "mono batch-input", rows: 10, value: draft.text, test: "batch-json", oninput: () => { draft.text = input.value; } });
        const save = h("button", { class: "primary", text: "同步整套", test: "batch-save", onclick: async () => {
          let fences: unknown;
          try { fences = JSON.parse(draft.text); } catch { return toast("围栏编辑内容不是有效 JSON", "err"); }
          if (!Array.isArray(fences)) return toast("整套围栏必须为 JSON 数组", "err");
          if (!confirm(`以此处 ${fences.length} 条记录替换设备整套围栏？数组中省略的槽将清空。`)) return;
          save.disabled = true;
          const r = await api("POST", `${path}/batch`, { fences, if_set_ver: draft.version });
          save.disabled = false;
          handleWrite(r, () => { if (r.status === 200 && batchDraft === draft) batchDraft = undefined; });
        } });
        box.append(h("div", { class: "batch-editor" },
          h("label", {}, `整套围栏 JSON（基于 set_ver ${draft.version}）`, input),
          h("div", { class: "btn-group" }, save, h("button", { text: "关闭草稿", onclick: () => { batchDraft = undefined; renderSide(); } }))));
      }
    }
    return box;
  }

  function editor(f: Form, pointEditor: HTMLElement): HTMLElement {
    const bool = (k: "enable" | "led_warn" | "beep_warn" | "motor_warn", label: string): HTMLElement => h("label", { class: "inline" }, h("input", { type: "checkbox", checked: f[k] === 1, test: `f-${k}`, onchange: (e: Event) => (f[k] = (e.target as HTMLInputElement).checked ? 1 : 0) }), label);
    const nameBytes = h("span", { class: "muted", text: `${enc.encode(f.name).length}/16 B` });
    const types = d.caps?.limits.types as number | undefined;
    const typeInput = types === undefined
      ? h("input", { type: "number", min: 0, max: 255, test: "f-type", oninput: (e) => (f.type = (e.target as HTMLInputElement).valueAsNumber) })
      : h("select", { test: "f-type", onchange: (e) => (f.type = Number((e.target as HTMLSelectElement).value)) },
        ...Array.from({ length: types }, (_, type) => h("option", { value: String(type), text: profileLabel(type) })),
        f.type >= types ? h("option", { value: String(f.type), text: `${profileLabel(f.type)}（设备不支持）`, disabled: true }) : null);
    typeInput.value = String(f.type);
    return h(
      "div",
      { class: "card", test: "fence-editor" },
      h("h3", { text: `编辑槽 ${f.slot}（基于 v${f.ver}）` }),
      h("label", {}, "名称（≤16 字节）", h("input", { value: f.name, test: "f-name", oninput: (e: Event) => { f.name = (e.target as HTMLInputElement).value; nameBytes.textContent = `${enc.encode(f.name).length}/16 B`; } }), nameBytes),
      h("label", {}, "预警类型", h("select", { test: "f-warn_type", onchange: (e: Event) => (f.warn_type = Number((e.target as HTMLSelectElement).value)) }, ...WARN_TYPES.map(([v, t]) => h("option", { value: String(v), text: t, ...(f.warn_type === v ? { selected: "" } : {}) })))),
      h("label", {}, "围栏 Type", typeInput),
      h("div", {}, bool("enable", "启用"), bool("led_warn", "LED"), bool("beep_warn", "蜂鸣"), bool("motor_warn", "马达")),
      pointEditor,
      h("div", {}, h("button", { class: "primary", text: d.online ? "保存到设备" : "保存到离线队列", test: "f-save", onclick: () => void save() }), " ", h("button", { text: "取消", test: "f-cancel", onclick: stopEdit })),
    );
  }

  function queueTab(): HTMLElement {
    const q = (d.queue ?? []) as any[];
    const box = h("div");
    box.appendChild(h("h3", { text: "离线队列" }));
    if (!q.length) box.appendChild(h("p", { class: "muted", text: "无记录。" }));
    else
      box.appendChild(
        h("table", {}, h("thead", {}, h("tr", {}, ...["#", "操作", "状态", "到期", ""].map((t) => h("th", { text: t })))), h("tbody", { test: "queue-rows" }, ...q.map((it) => h("tr", {}, h("td", { text: it.qid }), h("td", { text: [it.intent.op, it.intent.args.slot === undefined ? "" : `槽 ${it.intent.args.slot}`].filter(Boolean).join(" ") }), h("td", {}, badge(it.status, it.status === "pending" ? "warn" : it.status === "done" ? "ok" : "mut")), h("td", { text: fmtDateTime(it.expires_at) }), h("td", {}, it.status === "pending" ? h("button", { text: "丢弃", onclick: async () => { await api("DELETE", `/api/queue/${it.qid}`); void load(); } }) : null))))),
      );
    return box;
  }

  function renderTabs(): void {
    const items = [["overview", "总览与遥测"], ["fences", "围栏管理"], ["profiles", "报警档案"], ["ca", "CA 证书"], ["events", "实时日志 / 事件"], ["queue", "离线队列"]];
    tabs.replaceChildren(...items.map(([key, text]) => h("button", {
      text, class: tab === key ? "active" : "", test: `tab-${key}`, "aria-pressed": String(tab === key),
      onclick: (e) => {
        if (tab === key) return;
        activity?.dispose();
        activity = undefined;
        tab = key;
        if (tab === "fences" && form && coordinates) map?.startEdit(form.points, slotColor(form.slot), coordinates.apply);
        else if (form) map?.stopEdit();
        for (const button of tabs.querySelectorAll("button")) {
          const selected = button === e.currentTarget;
          button.classList.toggle("active", selected);
          button.setAttribute("aria-pressed", String(selected));
        }
        renderSide();
        renderMap(false);
      },
    })));
  }

  function renderSide(): void {
    if (!alive || !d) return;
    const withMap = tab === "overview" || tab === "fences";
    workspace.classList.toggle("with-map", withMap);
    mapCard.hidden = !withMap;
    mapTitle.textContent = tab === "fences" ? "围栏绘制与定位" : "实时位置与围栏";
    if (withMap) map?.invalidate();

    if (tab === "events") {
      if (!activity) {
        activity = deviceActivity(sn);
        side.replaceChildren(activity.element);
      }
    } else if (tab === "overview") {
      overview.update(d);
      side.replaceChildren(overview.element);
    } else if (tab === "fences") side.replaceChildren(fencesTab());
    else if (tab === "profiles") side.replaceChildren(profilesPanel(path, d, {
      sounds: d.caps?.limits.sounds ?? 256, bulk: d.capabilities.supportsProfileList, online: d.online,
    }, profileDrafts, handleWrite, load));
    else if (tab === "ca") side.replaceChildren(h("section", { class: "card" },
      renderCaPanel(sn, d.capabilities.supportsCa3, d.online, caState, renderSide)));
    else side.replaceChildren(h("section", { class: "card" }, queueTab()));
  }

  const refreshData = debounce(() => { void load(); }, 180);
  const renderSummary = debounce(renderLive);
  const off = onWs((m) => {
    if (m.t === "device" && m.device?.sn === sn) {
      const next = m.device as DeviceSummary;
      latestSummary = next;
      if (!d) return;
      if (d.set_ver !== next.set_ver || d.profile_rev !== next.profile_rev || d.conflicts_open !== next.conflicts_open ||
        d.queue_pending !== next.queue_pending || d.online !== next.online ||
        d.capabilities.supportsProfileList !== next.capabilities.supportsProfileList ||
        d.capabilities.supportsCa3 !== next.capabilities.supportsCa3) refreshData();
      Object.assign(d, next);
      renderSummary();
    } else if (m.t === "device_deleted" && m.sn === sn) location.hash = "#/devices";
    else if ((m.t === "queue" && m.item?.sn === sn) || (m.t === "batch" && m.sn === sn)) refreshData();
    else if (m.t === "ca" && m.sn === sn && m.event) {
      caState.caEvents.unshift({ ts: Date.now(), data: m.event });
      caState.caEvents = caState.caEvents.slice(0, 20);
      const rows = side.querySelector<HTMLElement>('[data-test="ca-events"]');
      if (rows) updateCaEvents(rows, caState.caEvents);
    }
  });
  const offState = onWsState(() => { if (wsState.connected) refreshData(); });
  void load(true);
  return () => {
    alive = false;
    off();
    offState();
    refreshData.cancel();
    renderSummary.cancel();
    activity?.dispose();
    map?.destroy();
  };
}
