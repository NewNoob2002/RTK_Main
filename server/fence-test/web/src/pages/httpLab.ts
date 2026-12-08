// HTTP / HTTPS JSON 测试服务与证书管理页：28080 明文 / 28443 TLS 1.2 模式开关、HTTP CA 下载与日志。
import { api } from "../api.js";
import { badge, clear, h, toast } from "../dom.js";

const MODES: Array<[string, string, boolean]> = [
  ["off", "关闭", false],
  ["plain", "明文 HTTP", false],
  ["tls_valid", "TLS 正常 CA", false],
  ["tls_wrong_ca", "TLS 错 CA", true],
  ["tls_wrong_san", "TLS 错 SAN", true],
];

function modeBadge(mode: string): HTMLElement {
  if (mode === "off") return badge("已关闭", "mut");
  if (mode === "plain") return badge("明文 HTTP", "warn");
  if (mode === "tls_valid") return badge("HTTPS 1.2 · 正常 CA", "ok");
  if (mode === "tls_wrong_ca") return badge("HTTPS · 错链 CA", "err");
  return badge("HTTPS · 错 SAN", "err");
}

export function httpLabPage(root: HTMLElement): () => void {
  const kpiWrap = h("div", { class: "kpi-strip" });
  const svcWrap = h("div", { class: "grid-2" });
  const caBody = h("tbody");
  const logBody = h("tbody");
  let alive = true;

  const setService = async (name: string, payload: Record<string, unknown>): Promise<void> => {
    const r = await api("POST", `/api/lab/service/${name}`, payload);
    if (r.status === 200) toast(`已更新 ${name}`, "ok");
    else toast(`切换失败：${r.body?.error ?? r.status}`, "err");
    await load();
  };

  const render = (data: any): void => {
    if (!data?.configured) {
      clear(kpiWrap);
      kpiWrap.appendChild(h("div", { class: "card", text: "当前实例未配置 CERT_LAB_URL，HTTP(S) 证书实验服务不可用。" }));
      return;
    }
    const svcs = data.services ?? {};
    const host = location.hostname || "34.150.68.236";

    clear(kpiWrap);
    const kpi = (label: string, val: string | HTMLElement, note: string) =>
      h("div", { class: "kpi" }, h("div", { class: "kpi-label", text: label }), h("div", { class: "kpi-value" }, val), h("div", { class: "kpi-note", text: note }));
    kpiWrap.append(
      kpi("HTTP 明文 (28080)", modeBadge(svcs.http_plain?.mode ?? "off"), `http://${host}:28080/api/v1/report · 累计 ${svcs.http_plain?.total_conns ?? 0} 次`),
      kpi("HTTPS TLS (28443)", modeBadge(svcs.http_tls?.mode ?? "off"), `https://${host}:28443/api/v1/report · TLS 成功 ${svcs.http_tls?.tls_ok ?? 0} / 失败 ${svcs.http_tls?.tls_fail ?? 0}`),
      kpi("支持接口", "HTTP/1.1 + 裸 JSON", "GET /api/v1/status · POST /api/v1/report · 兼容旧版裸 TCP JSON"),
    );

    clear(svcWrap);
    for (const key of ["http_plain", "http_tls"]) {
      const s = svcs[key];
      if (!s) continue;
      const authCb = h("input", {
        type: "checkbox",
        onchange: () => void setService(key, { mode: s.mode, require_auth: authCb.checked }),
      });
      authCb.checked = !!s.require_auth;
      svcWrap.appendChild(
        h(
          "div",
          { class: "card" },
          h("div", { class: "card-head" }, h("h3", { text: s.label }), modeBadge(s.mode)),
          h("p", { class: "muted", text: `在线 ${s.active_conns} · 累计 ${s.total_conns} · TLS 成功 ${s.tls_ok} / 失败 ${s.tls_fail}` }),
          s.last_error ? h("p", { class: "coordinate-error mono", text: s.last_error }) : "",
          h(
            "div",
            { class: "btn-group" },
            ...MODES.map(([m, lbl, fault]) =>
              h("button", {
                class: `sm mode-btn${fault ? " fault" : ""}${s.mode === m ? " active" : ""}`,
                text: lbl,
                onclick: () => void setService(key, { mode: m }),
              }),
            ),
          ),
          h("div", { style: "margin-top:10px" }, h("label", { class: "inline" }, authCb, "强制 Basic Auth 鉴权")),
        ),
      );
    }

    clear(caBody);
    const cas = data.cas ?? {};
    for (const k of ["http", "rogue"]) {
      const c = cas[k];
      if (!c) continue;
      caBody.appendChild(
        h(
          "tr",
          {},
          h("td", {}, badge(k === "http" ? "ca/http 正常根" : "无关根（测拒连）", k === "http" ? "ok" : "err")),
          h("td", { text: c.subject }),
          h("td", { class: "mono", text: c.sha256 }),
          h("td", { text: c.not_after }),
          h("td", {}, h("a", { class: "btn sm primary", href: `/api/lab/ca/${k}`, text: `下载 ${c.file}` })),
        ),
      );
    }

    clear(logBody);
    const evts = (data.events ?? []).filter((e: any) => String(e.service).startsWith("http")).slice().reverse();
    if (!evts.length) {
      logBody.appendChild(h("tr", {}, h("td", { colspan: "6", class: "muted", text: "暂无 HTTP(S) 请求日志" })));
    }
    for (const e of evts.slice(0, 50)) {
      logBody.appendChild(
        h(
          "tr",
          {},
          h("td", { class: "mono", text: e.ts }),
          h("td", { class: "mono", text: e.service }),
          h("td", { class: "mono", text: e.peer }),
          h("td", { class: "mono", text: e.mode }),
          h("td", {}, badge(e.event, String(e.event).includes("FAIL") || String(e.event).includes("ERR") ? "err" : String(e.event).includes("200") ? "ok" : "pri")),
          h("td", { class: "mono", text: e.detail }),
        ),
      );
    }
  };

  const load = async (): Promise<void> => {
    const r = await api("GET", "/api/lab/status");
    if (!alive) return;
    if (r.status !== 200) return toast("无法连接证书实验后端", "err");
    render(r.body);
  };

  const host = location.hostname || "34.150.68.236";
  const curlSample =
    `# HTTPS 1.2 验证（需先下载上方 http-ca.pem）\n` +
    `curl --cacert http-ca.pem --tlsv1.2 --tls-max 1.2 \\\n` +
    `  -X POST -H 'Content-Type: application/json' \\\n` +
    `  -d '{"sn":"1826M0056","status":"ok"}' https://${host}:28443/api/v1/report`;

  root.append(
    h(
      "div",
      { class: "page-head" },
      h("div", {}, h("h2", { text: "HTTP / HTTPS JSON 服务与证书验证" }), h("p", { text: "用于后续验证设备 ca/http 槽位的 TLS 1.2 握手、正常/错链/错 SAN 证书切换与明文 JSON 兼容。" })),
      h(
        "div",
        { class: "btn-group" },
        h("button", { text: "清空日志", onclick: async () => { await api("POST", "/api/lab/events/clear", {}); void load(); } }),
        h("button", { class: "primary", text: "刷新", onclick: () => void load() }),
      ),
    ),
    kpiWrap,
    svcWrap,
    h(
      "div",
      { class: "card" },
      h("h3", { text: "HTTP 测试 CA 证书（导入设备 ca/http 槽）" }),
      h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, ...["用途", "Subject", "SHA-256", "有效期至", "操作"].map((t) => h("th", { text: t })))), caBody)),
    ),
    h(
      "div",
      { class: "card" },
      h("h3", { text: "快速联调命令" }),
      h("pre", { text: curlSample }),
    ),
    h(
      "div",
      { class: "card" },
      h("h3", { text: "HTTP(S) 实时请求与 TLS 握手日志" }),
      h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, ...["时间 (UTC)", "服务", "来源", "模式", "事件", "详情"].map((t) => h("th", { text: t })))), logBody)),
    ),
  );

  void load();
  const timer = setInterval(() => void load(), 3000);
  return () => {
    alive = false;
    clearInterval(timer);
  };
}
