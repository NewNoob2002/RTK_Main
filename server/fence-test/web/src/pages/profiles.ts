import type { Profile } from "../../../protocol/client.js";
import { api, type ApiResult } from "../api.js";
import { h, toast } from "../dom.js";

export interface ProfileDraft {
  rev: number;
  mode: string;
  sound: string;
  blink: string;
  motor: boolean;
}
const MODES = ["关闭", "声光", "仅声", "仅光"];

export function profilesPanel(
  path: string,
  data: { profiles: Profile[]; profile_rev: number | null },
  options: { sounds: number; bulk: boolean; online: boolean },
  drafts: Map<number, ProfileDraft>,
  writeDone: (r: ApiResult, ok?: () => void) => void,
  refresh: () => Promise<void>,
): HTMLElement {
  const refreshBtn = h("button", { class: "primary", test: "profiles-refresh", text: "刷新全部档案", disabled: !options.online });
  refreshBtn.onclick = async () => {
    refreshBtn.disabled = true;
    refreshBtn.dataset.busy = "true";
    const r = await api("POST", `${path}/profiles/refresh`);
    if (r.status === 200) {
      toast(`已读取 ${r.body.profiles.length} 条档案`);
      await refresh();
    } else toast(`刷新失败：${r.body?.message ?? r.body?.msg ?? r.status}`, "err");
    delete refreshBtn.dataset.busy;
    refreshBtn.disabled = !options.online;
  };

  const rows = data.profiles.map((p) => {
    const kind = `p${p.type}`;
    const draft = drafts.get(p.type);
    const field = (title: string) => `档案 ${p.type} ${title}`;
    const mode = h("select", { "aria-label": field("输出模式"), test: `${kind}-mode` }, ...MODES.map((text, m) => h("option", { value: String(m), text })));
    mode.value = draft?.mode ?? String(p.mode);
    const sound = h("input", { type: "number", value: draft?.sound ?? String(p.sound), min: 0, max: options.sounds - 1, "aria-label": field("音型"), test: `${kind}-sound` });
    const blink = h("input", { type: "number", value: draft?.blink ?? (p.blink_ms === null ? "" : String(p.blink_ms)), placeholder: "默认", "aria-label": field("闪烁周期"), test: `${kind}-blink` });
    const motor = h("input", { type: "checkbox", checked: draft?.motor ?? p.motor === 1, "aria-label": field("振动"), test: `${kind}-motor` });
    const rev = draft?.rev ?? p.profile_rev;
    const snapshot = () => ({ rev, mode: mode.value, sound: sound.value, blink: blink.value, motor: motor.checked });
    const remember = () => drafts.set(p.type, snapshot());
    for (const input of [mode, sound, blink, motor]) input.addEventListener("input", remember);
    const save = h("button", { class: "sm", text: "保存", test: `${kind}-save` });
    save.onclick = async () => {
      const sent = snapshot();
      const b = sent.blink.trim() === "" ? null : Number(sent.blink);
      if (b !== null && !(Number.isInteger(b) && (b === 0 || (b >= 100 && b <= 2000)))) return toast("闪烁周期须留空、为 0 或 100–2000 ms", "err");
      if (sent.sound === "" || !sound.validity.valid) return toast(`音型须为 0–${options.sounds - 1} 的整数`, "err");
      const pendingDraft = drafts.get(p.type);
      save.disabled = true;
      const r = await api("PUT", `${path}/profiles/${p.type}`, {
        mode: Number(sent.mode), sound: Number(sent.sound), blink_ms: b, motor: sent.motor ? 1 : 0, if_profile_rev: rev,
      });
      save.disabled = false;
      writeDone(r, () => { if (drafts.get(p.type) === pendingDraft) drafts.delete(p.type); });
    };
    return h("tr", { test: `profile-${p.type}` },
      h("th", { scope: "row" }, p.type), h("td", { class: "mono" }, rev), h("td", {}, mode), h("td", {}, sound), h("td", {}, blink),
      h("td", {}, motor), h("td", {}, save));
  });

  const head = ["档案", "修订号", "输出模式", "音型", "闪烁周期 (ms)", "振动", ""];
  return h("section", { class: "card" },
    h("div", { class: "card-head" }, h("h3", { text: "报警档案" }), refreshBtn),
    h("p", { class: "muted", text: `修订号 ${data.profile_rev ?? "—"} · ${options.bulk ? "单次 MQTT 读取全表" : "逐项读取（兼容旧设备）"}。闪烁周期留空使用设备默认值。` }),
    rows.length ? h("div", { class: "table-wrap" }, h("table", { class: "profile-table" },
      h("thead", {}, h("tr", {}, ...head.map((text) => h("th", { text, scope: "col" })))), h("tbody", {}, ...rows)))
      : h("p", { class: "empty", text: "暂无已同步的报警档案" }));
}
