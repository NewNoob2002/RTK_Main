// NTRIP 服务与上游基站转接配置页：2101 明文 / 2102 TLS 1.2 切换 + 公司 Caster 数据转接 + NTRIP CA 下载。
import { api } from "../api.js";
import { badge, clear, h, toast } from "../dom.js";

const MODES: Array<[string, string, boolean]> = [
  ["off", "关闭", false],
  ["plain", "明文 TCP", false],
  ["tls_valid", "TLS 正常 CA", false],
  ["tls_wrong_ca", "TLS 错 CA", true],
  ["tls_wrong_san", "TLS 错 SAN", true],
];

function fmtBytes(n: number): string {
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(2)} MB`;
}

function modeBadge(mode: string): HTMLElement {
  if (mode === "off") return badge("已关闭", "mut");
  if (mode === "plain") return badge("明文 TCP", "warn");
  if (mode === "tls_valid") return badge("TLS 1.2 · 正常 CA", "ok");
  if (mode === "tls_wrong_ca") return badge("TLS · 错链 CA", "err");
  return badge("TLS · 错 SAN", "err");
}

export function ntripPage(root: HTMLElement): () => void {
  const kpiWrap = h("div", { class: "kpi-strip" });
  const svcWrap = h("div", { class: "grid-2" });
  const caBody = h("tbody");
  const logBody = h("tbody");
  const probeBox = h("div", { class: "probe-box", text: "点击「测试上游连接」可直接用不重复随机账号探测公司 Caster 并校验实时 RTCM3 帧。" });
  const activeUsersSpan = h("span", { class: "muted mono", text: "当前在线上游会话：0" });

  const upEnabled = h("input", { type: "checkbox" });
  const upHost = h("input", { placeholder: "47.103.96.216" });
  const upPort = h("input", { type: "number", min: 1, max: 65535, value: "8080" });
  const upMp = h("input", { placeholder: "Office" });
  const upRandom = h("input", { type: "checkbox" });
  const upPrefix = h("input", { placeholder: "p2vps" });
  const upUser = h("input", { placeholder: "关闭自动随机时填写" });
  const upPass = h("input", { type: "password", placeholder: "留空保持已存密码" });
  const fixedRow = h("div", { class: "form-grid" });

  let formInit = false;
  let alive = true;

  const syncFixedVisibility = (): void => {
    fixedRow.style.display = upRandom.checked ? "none" : "grid";
  };
  upRandom.onchange = syncFixedVisibility;

  const setService = async (name: string, payload: Record<string, unknown>): Promise<void> => {
    const r = await api("POST", `/api/lab/service/${name}`, payload);
    if (r.status === 200) toast(`已更新 ${name}`, "ok");
    else toast(`切换失败：${r.body?.error ?? r.status}`, "err");
    await load();
  };

  const saveUpstream = async (): Promise<void> => {
    const port = Number(upPort.value);
    if (!upHost.value.trim() || !upMp.value.trim() || !Number.isInteger(port) || port < 1 || port > 65535) {
      return toast("请填写合法的上游主机、端口和挂载点", "err");
    }
    const r = await api("POST", "/api/lab/ntrip/upstream", {
      enabled: upEnabled.checked,
      host: upHost.value.trim(),
      port,
      mountpoint: upMp.value.trim(),
      random_auth: upRandom.checked,
      user_prefix: upPrefix.value.trim() || "p2vps",
      username: upUser.value.trim(),
      password: upPass.value,
    });
    if (r.status === 200) {
      upPass.value = "";
      toast("上游 NTRIP 转接配置已保存", "ok");
      await load();
    } else {
      toast(`保存失败：${r.body?.error ?? r.status}`, "err");
    }
  };

  const testUpstream = async (): Promise<void> => {
    probeBox.className = "probe-box";
    probeBox.textContent = "正在使用唯一随机账号探测上游 Caster 并接收实时 RTCM3 流...";
    const r = await api("POST", "/api/lab/ntrip/test-upstream", {});
    if (r.status !== 200) {
      probeBox.className = "probe-box err";
      probeBox.textContent = `探测请求失败：HTTP ${r.status}`;
      return;
    }
    const d = r.body;
    if (d.ok) {
      probeBox.className = "probe-box ok";
      probeBox.textContent = `连通成功：${d.host}:${d.port}/${d.mountpoint} → ${d.status_line} ｜ 本次随机账号 ${d.used_user} ｜ 实收 ${d.bytes_received} B ｜ RTCM3(0xD3)=${d.rtcm_detected ? "已检出" : "未检出"} ｜ 耗时 ${d.latency_ms} ms`;
      toast("上游真实基站数据转接探测通过", "ok");
    } else {
      probeBox.className = "probe-box err";
      probeBox.textContent = `探测失败：${d.host ?? ""}:${d.port ?? ""}/${d.mountpoint ?? ""} ｜ ${d.status_line ?? d.error ?? "未知错误"} (${d.latency_ms ?? 0} ms)`;
      toast("上游探测失败", "err");
    }
    await load();
  };

  const render = (data: any): void => {
    if (!data?.configured) {
      clear(kpiWrap);
      kpiWrap.appendChild(h("div", { class: "card", text: "当前实例未配置 CERT_LAB_URL，NTRIP 证书实验服务不可用。" }));
      return;
    }
    const svcs = data.services ?? {};
    const up = data.ntrip_upstream ?? {};
    const host = location.hostname || "34.150.68.236";

    if (!formInit) {
      formInit = true;
      upEnabled.checked = !!up.enabled;
      upHost.value = up.host ?? "47.103.96.216";
      upPort.value = String(up.port ?? 8080);
      upMp.value = up.mountpoint ?? "Office";
      upRandom.checked = up.random_auth !== false;
      upPrefix.value = up.user_prefix ?? "p2vps";
      upUser.value = up.username ?? "";
      syncFixedVisibility();
    }

    activeUsersSpan.textContent = up.active_sessions
      ? `活跃上游会话 ${up.active_sessions}（账号：${(up.active_users ?? []).join(", ")}）`
      : `活跃上游会话 0 · 累计会话 ${up.total_sessions ?? 0} · 累计转接 ${fmtBytes(up.total_bytes ?? 0)}`;

    clear(kpiWrap);
    const kpi = (label: string, val: string | HTMLElement, note: string) =>
      h("div", { class: "kpi" }, h("div", { class: "kpi-label", text: label }), h("div", { class: "kpi-value" }, val), h("div", { class: "kpi-note", text: note }));
    kpiWrap.append(
      kpi("NTRIP 明文 (2101)", modeBadge(svcs.ntrip_plain?.mode ?? "off"), `${host}:2101 · 累计 ${svcs.ntrip_plain?.total_conns ?? 0} 次`),
      kpi("NTRIP TLS (2102)", modeBadge(svcs.ntrip_tls?.mode ?? "off"), `${host}:2102 · TLS 成功 ${svcs.ntrip_tls?.tls_ok ?? 0} / 失败 ${svcs.ntrip_tls?.tls_fail ?? 0}`),
      kpi("公司基站上游转接", badge(up.enabled ? `已启用 · /${up.mountpoint}` : "仅内置模拟源", up.enabled ? "ok" : "mut"), `${up.host}:${up.port} (${up.random_auth ? "自动唯一随机账号" : "固定账号"})`),
      kpi("累计转接 RTCM3", fmtBytes(up.total_bytes ?? 0), up.last_error ? `最近错误：${up.last_error}` : "支持挂载点 Office + 内置 RTK_TEST/RTK_AUTH"),
    );

    clear(svcWrap);
    for (const key of ["ntrip_plain", "ntrip_tls"]) {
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
          h("div", { style: "margin-top:10px" }, h("label", { class: "inline" }, authCb, "强制设备端 Basic Auth（RTK_AUTH 始终鉴权）")),
        ),
      );
    }

    clear(caBody);
    const cas = data.cas ?? {};
    for (const k of ["ntrip", "rogue"]) {
      const c = cas[k];
      if (!c) continue;
      caBody.appendChild(
        h(
          "tr",
          {},
          h("td", {}, badge(k === "ntrip" ? "ca/ntrip 正常根" : "无关根（测拒连）", k === "ntrip" ? "ok" : "err")),
          h("td", { text: c.subject }),
          h("td", { class: "mono", text: c.sha256 }),
          h("td", { text: c.not_after }),
          h("td", {}, h("a", { class: "btn sm primary", href: `/api/lab/ca/${k}`, text: `下载 ${c.file}` })),
        ),
      );
    }

    clear(logBody);
    const evts = (data.events ?? []).filter((e: any) => String(e.service).startsWith("ntrip")).slice().reverse();
    if (!evts.length) {
      logBody.appendChild(h("tr", {}, h("td", { colspan: "6", class: "muted", text: "暂无 NTRIP 连接日志" })));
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
          h("td", {}, badge(e.event, String(e.event).includes("FAIL") || String(e.event).includes("ERR") ? "err" : String(e.event).includes("OK") ? "ok" : "pri")),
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

  fixedRow.append(h("label", {}, "固定上游用户名", upUser), h("label", {}, "固定上游密码", upPass));

  root.append(
    h(
      "div",
      { class: "page-head" },
      h("div", {}, h("h2", { text: "NTRIP 服务与公司基站数据转接" }), h("p", { text: "通过 2101（明文）或 2102（TLS 1.2）对外提供挂载点，可将公司 Caster 的真实基站差分流封装 TLS 转发给 P2 设备，每次建链自动分配不重复随机账号。" })),
      h(
        "div",
        { class: "btn-group" },
        h("button", { text: "清空日志", onclick: async () => { await api("POST", "/api/lab/events/clear", {}); void load(); } }),
        h("button", { class: "primary", text: "刷新", onclick: () => void load() }),
      ),
    ),
    kpiWrap,
    h(
      "div",
      { class: "card" },
      h("div", { class: "card-head" }, h("h3", { text: "上游真实 Caster 数据转接配置" }), activeUsersSpan),
      h("div", { style: "margin-bottom:10px" }, h("label", { class: "inline" }, upEnabled, "启用上游转接（设备连接对应挂载点时实时拉取真实 RTCM3 并透传 GGA；RTK_TEST / RTK_AUTH 仍保留内置模拟源）")),
      h(
        "div",
        { class: "form-grid" },
        h("label", {}, "上游 Caster 主机 / IP", upHost),
        h("label", {}, "上游端口", upPort),
        h("label", {}, "上游挂载点 (Mountpoint)", upMp),
        h("label", {}, "随机账号前缀", upPrefix),
      ),
      h("div", { style: "margin-bottom:8px" }, h("label", { class: "inline" }, upRandom, "自动生成不重复随机用户名和密码（推荐：避免与公司 Caster 已在线账号冲突）")),
      fixedRow,
      h(
        "div",
        { class: "btn-group" },
        h("button", { class: "primary", text: "保存转接配置", onclick: () => void saveUpstream() }),
        h("button", { text: "测试上游连接并验证 RTCM3 流", onclick: () => void testUpstream() }),
      ),
      probeBox,
    ),
    svcWrap,
    h(
      "div",
      { class: "card" },
      h("h3", { text: "NTRIP 测试 CA 证书（导入设备 ca/ntrip 槽）" }),
      h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, ...["用途", "Subject", "SHA-256", "有效期至", "操作"].map((t) => h("th", { text: t })))), caBody)),
    ),
    h(
      "div",
      { class: "card" },
      h("h3", { text: "NTRIP 实时握手、转接与 GGA 日志" }),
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
