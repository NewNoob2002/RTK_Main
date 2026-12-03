// code=9 冲突对比界面：左右对比字段差异，地图叠加「我的(红虚线) vs 设备(蓝实线)」，由用户选择采用设备版本或强制覆盖。
import { api } from "../api.js";
import { FenceMap, type Pt } from "../map.js";
import { badge, h, toast } from "../dom.js";

const FIELDS: Array<[string, string]> = [["name", "名称"], ["enable", "启用"], ["led_warn", "LED"], ["beep_warn", "蜂鸣"], ["motor_warn", "马达"], ["warn_type", "预警类型"], ["type", "Type / Alarm Profile"]];

function mineView(c: any, theirsView: any): any | null {
  const m = c.mine;
  if (!m) return null;
  if (m.op === "put") return m.view;
  if (m.op === "patch") return theirsView ? { ...theirsView, ...m.fields } : null;
  return null;
}

export function openConflict(c: any, onDone: () => void): void {
  const slotKind = c.kind === "slot";
  const theirsView = c.theirs?.view ?? null;
  const mv = slotKind ? mineView(c, theirsView) : null;
  const mapEl = h("div", { class: "map", test: "conflict-map" });
  mapEl.style.height = "300px";

  const rows: HTMLElement[] = [];
  if (slotKind) {
    for (const [k, label] of FIELDS) {
      const a = mv?.[k];
      const b = theirsView?.[k];
      const diff = JSON.stringify(a) !== JSON.stringify(b);
      rows.push(h("tr", { test: `diff-${k}`, class: diff ? "diff" : "" }, h("th", { text: label }), h("td", { class: diff ? "diff-mine" : "", text: a === undefined ? "—" : String(a) }), h("td", { class: diff ? "diff-theirs" : "", text: b === undefined ? "—" : String(b) })));
    }
    const na = mv?.points?.length ?? 0;
    const nb = theirsView?.points?.length ?? 0;
    rows.push(h("tr", { test: "diff-points" }, h("th", { text: "顶点数" }), h("td", { class: na !== nb ? "diff-mine" : "", text: String(na) }), h("td", { class: na !== nb ? "diff-theirs" : "", text: String(nb) })));
  }
  const other = !slotKind ? h("pre", { test: "conflict-json", text: JSON.stringify({ mine: c.mine, device: c.device, theirs: c.theirs }, null, 2) }) : null;

  const close = (): void => {
    map?.destroy();
    modal.remove();
  };
  const resolve = async (action: "use-device" | "overwrite"): Promise<void> => {
    const r = await api("POST", `/api/conflicts/${c.id}/resolve`, { action });
    if (r.status === 200 || r.status === 202) toast(action === "use-device" ? "已采用设备版本" : "已以设备最新版本为基线覆盖写入", "ok");
    else toast(`处理失败：${r.body?.message ?? r.body?.error ?? r.status}`, "err");
    close();
    onDone();
  };
  const modal = h(
    "div",
    { class: "modal", test: "conflict-modal" },
    h(
      "div",
      { class: "card" },
      h("h2", {}, "版本冲突 (code=9) ", badge(`#${c.id} ${c.kind}${c.slot !== null && c.slot !== undefined ? ` · 槽 ${c.slot}` : ""}`, "err")),
      h("p", { class: "muted", text: "设备端在你编辑期间已被改写（本地/蓝牙/其它来源）。服务器没有覆盖设备。请选择：" }),
      slotKind ? h("table", {}, h("thead", {}, h("tr", {}, h("th", { text: "字段" }), h("td", { class: "diff-mine", text: "我的修改" }), h("td", { class: "diff-theirs", text: "设备当前" }))), h("tbody", {}, ...rows)) : other,
      slotKind ? mapEl : null,
      h(
        "div",
        {},
        h("button", { class: "primary", text: "采用设备版本（放弃我的修改）", test: "resolve-use-device", onclick: () => void resolve("use-device") }),
        " ",
        h("button", { class: "danger", text: "以设备最新版本为基线强制覆盖", test: "resolve-overwrite", onclick: () => void resolve("overwrite") }),
        " ",
        h("button", { text: "稍后处理", test: "resolve-later", onclick: close }),
      ),
    ),
  );
  document.body.appendChild(modal);
  let map: FenceMap | undefined;
  if (slotKind) {
    map = new FenceMap(mapEl);
    const pts = (v: any): Pt[] | null => (v?.points?.length ? v.points : null);
    map.setCompare(pts(mv), pts(theirsView));
    map.invalidate();
  }
}
