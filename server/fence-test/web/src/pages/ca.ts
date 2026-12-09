// 设备详情页的 CA3 远程证书联调面板：查询三目标、本地预检、768 B 分片下发（支持负向测试）、删除与 dev.ca 事件跟踪。
import { api } from "../api.js";
import { badge, fmtDateTime, h, toast } from "../dom.js";

const TARGETS = ["mqtt", "ntrip", "http"] as const;

export interface CaPanelState {
  targets: Record<string, any> | null;
  target: string;
  pem: string;
  skipPrecheck: boolean;
  shaOverride: string;
  output: string;
  caEvents: Array<{ ts: number; data: Record<string, unknown> }>;
}

export function createCaState(): CaPanelState {
  return {
    targets: null,
    target: "mqtt",
    pem: "",
    skipPrecheck: false,
    shaOverride: "",
    output: "（尚未执行查询或下发）",
    caEvents: [],
  };
}

function stateBadge(state: string | undefined): HTMLElement {
  if (state === "valid") return badge("valid", "ok");
  if (state === "time_unknown") return badge("time_unknown", "warn");
  if (state === "expired") return badge("expired", "err");
  if (state === "none") return badge("none", "mut");
  return badge(state ?? "—", "mut");
}

export function renderCaPanel(sn: string, supported: boolean, online: boolean, st: CaPanelState, rerender: () => void): HTMLElement {
  const encSn = encodeURIComponent(sn);
  const box = h("div", { test: "ca-panel" });
  const action = { "data-ca-action": "", disabled: !supported || !online };

  const refreshAll = async (): Promise<void> => {
    const r = await api("GET", `/api/devices/${encSn}/ca`);
    if (r.status === 200 && r.body?.targets) {
      st.targets = r.body.targets;
      st.output = JSON.stringify(r.body, null, 2);
      toast("已查询三类 CA 元数据", "ok");
    } else {
      st.output = `HTTP ${r.status}\n` + JSON.stringify(r.body, null, 2);
      toast(`查询失败：${r.body?.message ?? r.body?.msg ?? r.body?.error ?? r.status}`, "err");
    }
    rerender();
  };

  const resetTarget = async (t: string): Promise<void> => {
    const msg =
      t === "mqtt"
        ? "确认删除设备 MQTT 自定义 CA？若固件未预装 CA，下次 TLS 连接将失败，需经 Web/蓝牙本地恢复。"
        : `确认删除目标 ${t} 的 CA 证书？`;
    if (!confirm(msg)) return;
    const r = await api("DELETE", `/api/devices/${encSn}/ca/${encodeURIComponent(t)}`);
    st.output = `HTTP ${r.status}\n` + JSON.stringify(r.body, null, 2);
    toast(r.status === 200 ? `已删除 ${t} CA` : `删除失败：${r.body?.msg ?? r.body?.message ?? r.status}`, r.status === 200 ? "ok" : "err");
    if (r.status === 200) await refreshAll();
    else rerender();
  };

  const inspectPem = async (): Promise<void> => {
    if (!st.pem.trim()) return toast("请先选择文件或粘贴 PEM", "warn");
    const r = await api("POST", "/api/ca/inspect", { pem: st.pem });
    st.output = `本地预检 HTTP ${r.status}\n` + JSON.stringify(r.body, null, 2);
    toast(r.body?.ok ? `预检通过：${r.body.cert_count} 张 CA，${r.body.pages} 页` : `预检未通过：code=${r.body?.code} ${r.body?.reason ?? ""}`, r.body?.ok ? "ok" : "warn");
    rerender();
  };

  const uploadPem = async (): Promise<void> => {
    if (!st.pem) return toast("请先选择文件或粘贴 PEM", "warn");
    if (st.target === "mqtt" && !confirm("确认向设备下发 MQTT 候选 CA？设备将在旧链路应答后进入 60 s 试连，失败自动回滚。")) return;
    const payload: Record<string, unknown> = { pem: st.pem, skip_precheck: st.skipPrecheck };
    if (st.shaOverride.trim()) payload.sha256_override = st.shaOverride.trim();
    const r = await api("POST", `/api/devices/${encSn}/ca/${encodeURIComponent(st.target)}`, payload);
    st.output = `HTTP ${r.status}\n` + JSON.stringify(r.body, null, 2);
    if (r.status === 200) {
      const staged = r.body?.result?.staged;
      const applied = r.body?.result?.applied;
      toast(staged ? "MQTT 候选已暂存，等待 dev.ca 事件或上线对账" : applied ? `已写入 ${st.target} CA` : "下发完成", "ok");
      if (applied) await refreshAll();
      else rerender();
    } else {
      toast(`下发失败：${r.body?.msg ?? r.body?.message ?? r.body?.error ?? r.status}`, "err");
      rerender();
    }
  };

  // 顶部状态与查询按钮
  box.append(
    h(
      "div",
      { class: "row" },
      h("div", { class: "grow" }, badge(supported ? "已宣告 CA3 (cfg.ca.*)" : "未宣告 CA3", supported ? "ok" : "mut"), " ", h("span", { class: "muted", text: online ? "活动会话在线，可按需查询/下发" : "设备离线（CA3 不支持离线排队）" })),
      h("button", { class: "primary", text: "查询三目标 (cfg.ca.get)", ...action, test: "ca-refresh", onclick: () => void refreshAll() }),
    ),
  );

  // 三目标状态表
  const tbody = h("tbody", { test: "ca-rows" });
  for (const t of TARGETS) {
    const entry = st.targets?.[t];
    const data = entry?.ok ? entry.data : null;
    const errText = entry && !entry.ok ? `ERR ${entry.code ?? ""} ${entry.msg ?? entry.reason ?? ""}`.trim() : "";
    const sha = data?.sha256 ? `${String(data.sha256).slice(0, 16)}…` : "—";
    tbody.appendChild(
      h(
        "tr",
        { test: `ca-row-${t}` },
        h("td", { class: "mono", text: t }),
        h("td", {}, data ? stateBadge(data.state) : badge(errText || "未查询", errText ? "err" : "mut")),
        h("td", { text: data?.cn ?? "—" }),
        h("td", { class: "mono", text: data?.not_after ?? "—" }),
        h("td", { class: "mono", text: data?.size !== undefined ? `${data.size} B` : "—" }),
        h("td", { class: "mono", text: sha, title: data?.sha256 ?? "" }),
        h("td", {}, h("button", { class: "danger", text: "删除", ...action, test: `ca-reset-${t}`, onclick: () => void resetTarget(t) })),
      ),
    );
  }
  box.append(h("table", {}, h("thead", {}, h("tr", {}, ...["目标", "状态", "CN", "最早到期", "大小", "SHA-256", "操作"].map((c) => h("th", { text: c })))), tbody));

  // 上传与预检表单
  const targetSel = h(
    "select",
    { test: "ca-target", onchange: (e: Event) => (st.target = (e.target as HTMLSelectElement).value) },
    ...TARGETS.map((t) => h("option", { value: t, text: t, ...(st.target === t ? { selected: "" } : {}) })),
  );
  const pemArea = h("textarea", {
    test: "ca-pem",
    rows: 5,
    class: "mono",
    placeholder: "粘贴 -----BEGIN CERTIFICATE----- ... 或通过上方选择 PEM/CRT 文件",
    oninput: (e: Event) => (st.pem = (e.target as HTMLTextAreaElement).value),
  }) as HTMLTextAreaElement;
  pemArea.value = st.pem;
  pemArea.style.width = "100%";
  const fileIn = h("input", {
    type: "file",
    accept: ".pem,.crt,.cer,.txt",
    test: "ca-file",
    onchange: async (e: Event) => {
      const f = (e.target as HTMLInputElement).files?.[0];
      if (!f) return;
      st.pem = await f.text();
      pemArea.value = st.pem;
      toast(`已载入 ${f.name}（${new TextEncoder().encode(st.pem).length} B）`, "ok");
    },
  });
  const skipBox = h("input", {
    type: "checkbox",
    checked: st.skipPrecheck,
    test: "ca-skip-precheck",
    onchange: (e: Event) => (st.skipPrecheck = (e.target as HTMLInputElement).checked),
  });
  const shaIn = h("input", {
    class: "mono",
    value: st.shaOverride,
    placeholder: "留空自动计算；填 64 位小写 hex 测码 4",
    test: "ca-sha-override",
    oninput: (e: Event) => (st.shaOverride = (e.target as HTMLInputElement).value),
  });

  box.append(
    h(
      "div",
      { class: "card" },
      h("h3", { text: "CA3 分片上传 / 远程轮换（768 B/页）" }),
      h("div", { class: "row" }, h("label", {}, "目标", targetSel), h("label", {}, "载入 PEM 文件", fileIn)),
      h("label", { class: "grow" }, "PEM 原文（不会写入平台事件日志）", pemArea),
      h("div", { class: "row" }, h("label", { class: "inline" }, skipBox, "跳过本地预检（负向联调）"), h("label", { class: "grow" }, "SHA-256 覆盖（可选）", shaIn)),
      h(
        "div",
        {},
        h("button", { text: "本地预检", test: "ca-inspect", onclick: () => void inspectPem() }),
        " ",
        h("button", { class: "primary", text: "分片下发 (cfg.ca.set)", ...action, test: "ca-upload", onclick: () => void uploadPem() }),
      ),
    ),
  );

  const evBody = h("tbody", { test: "ca-events" });
  updateCaEvents(evBody, st.caEvents);
  box.append(h("section", { class: "card" }, h("h3", { text: "最近 dev.ca 事件" }),
    h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, h("th", { text: "时间" }), h("th", { text: "结果" }), h("th", { text: "载荷" }))), evBody))));

  box.append(h("div", { class: "card" }, h("h3", { text: "联调输出" }), h("pre", { class: "mono", test: "ca-output", text: st.output })));
  return box;
}

export function updateCaEvents(body: HTMLElement, events: CaPanelState["caEvents"]): void {
  body.replaceChildren(...events.slice(0, 10).map((e) => h("tr", {},
    h("td", { text: fmtDateTime(e.ts) }),
    h("td", {}, badge(e.data.applied ? "applied" : `rollback:${String(e.data.reason ?? "")}`, e.data.applied ? "ok" : "err")),
    h("td", { class: "mono", text: JSON.stringify(e.data) }))));
}
