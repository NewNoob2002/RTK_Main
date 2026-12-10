import { api } from "../api.js";
import { h, toast } from "../dom.js";

const OPS = ["dev.caps", "dev.status", "fence.list", "fence.get", "fence.put", "fence.patch", "fence.del", "fence.sync.begin", "fence.sync.commit", "fence.sync.abort", "alarm.profile.get", "alarm.profile.set", "alarm.profile.list", "alarm.remote", "cfg.ca.get", "cfg.ca.set", "cfg.ca.reset"];

export function adminPage(root: HTMLElement): () => void {
  const sn = h("input", { test: "op-sn", placeholder: "设备 SN" });
  const op = h("input", { test: "op-name", value: "dev.status", list: "ops" });
  const args = h("textarea", { test: "op-args", rows: 4, value: "{}", class: "mono" });
  args.style.width = "100%";
  const out = h("pre", { test: "op-result", text: "（尚无结果）" });
  const run = async (): Promise<void> => {
    let a: unknown;
    try {
      a = JSON.parse(args.value || "{}");
    } catch {
      return toast("args 不是合法 JSON", "err");
    }
    const r = await api("POST", `/api/devices/${encodeURIComponent(sn.value.trim())}/op`, { op: op.value.trim(), args: a });
    out.textContent = `HTTP ${r.status}\n` + JSON.stringify(r.body, null, 2);
  };
  const act = async (path: string, label: string): Promise<void> => {
    if (!sn.value.trim()) return toast("请先填写 SN", "warn");
    if (path === "reset" && !confirm("重置将清除该设备的基线与离线队列，继续？")) return;
    const r = await api("POST", `/api/devices/${encodeURIComponent(sn.value.trim())}/${path}`, {});
    toast(`${label}：HTTP ${r.status}`, r.status < 300 ? "ok" : "err");
    out.textContent = JSON.stringify(r.body, null, 2);
  };
  root.append(
    h(
      "div",
      { class: "card" },
      h("h2", { text: "管理员手动操作（诊断）" }),
      h("p", { class: "muted", text: "直接向设备发送 S0 请求（经 DeviceSession：分配 id、10 s 重试、应答 Schema 校验）。写类操作成功后会自动对账。" }),
      h("datalist", { id: "ops" }, ...OPS.map((o) => h("option", { value: o }))),
      h("label", {}, "SN", sn),
      h("label", {}, "op", op),
      h("label", { class: "grow" }, "args(JSON)", args),
      h("div", {}, h("button", { class: "primary", text: "发送", test: "op-send", onclick: () => void run() }), " ", h("button", { text: "立即对账", test: "op-reconcile", onclick: () => void act("reconcile", "对账") }), " ", h("button", { class: "danger", text: "重置基线", test: "op-reset", onclick: () => void act("reset", "重置") })),
    ),
    h("div", { class: "card" }, h("h3", { text: "结果" }), out),
  );
  return () => undefined;
}
