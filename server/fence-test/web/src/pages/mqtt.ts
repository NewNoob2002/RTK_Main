// MQTT 接入总览页：Broker 连接状态、按设备连接诊断、端口探测、接入参数与已连设备/近期报文。
import { api, onWs, onWsState, wsState } from "../api.js";
import { badge, clear, fmtDateTime, h, toast } from "../dom.js";
import { syncBadge } from "./devices.js";
import { createDiagPanel } from "./labClients.js";

interface Subscriptions {
  mode: "auto" | "allowlist";
  active: Array<{ topic: string; qos: 0 | 1; source: "auto" | "device" | "custom"; sn?: string }>;
}

const SUBSCRIPTIONS = "/api/mqtt/subscriptions";
const SOURCE_LABEL = { auto: "自动发现", device: "设备", custom: "自定义" };

function copyText(text: string, label: string): void {
  if (navigator.clipboard?.writeText) {
    navigator.clipboard.writeText(text).then(
      () => toast(`已复制 ${label}`, "ok"),
      () => toast("浏览器拒绝复制，请手动选择", "warn"),
    );
  } else {
    toast("请手动复制文本", "warn");
  }
}

export function mqttPage(root: HTMLElement): () => void {
  const kpiWrap = h("div", { class: "kpi-strip" });
  const guideWrap = h("div", { class: "kv-grid" });
  const devBody = h("tbody");
  const logBody = h("tbody", { test: "mqtt-recent-logs" });
  const portWrap = h("div", { class: "btn-group" });
  let cachedLogs: any[] = [];
  const logFilterInput = h("input", {
    type: "search",
    placeholder: "按设备 SN 筛选报文",
    "aria-label": "按设备 SN 筛选近期 MQTT 通信",
    test: "mqtt-log-device-filter",
    oninput: () => drawRecentLogs(),
  });
  const logClearBtn = h("button", {
    class: "sm",
    text: "清除",
    hidden: true,
    test: "mqtt-log-filter-clear",
    onclick: () => {
      logFilterInput.value = "";
      drawRecentLogs();
    },
  });
  const recentLogCard = h(
    "div",
    { class: "card" },
    h("div", { class: "card-head" }, h("h3", { text: "近期 MQTT 通信" }), h("a", { class: "btn sm", href: "#/log", text: "筛选与导出" })),
    h("div", { class: "event-toolbar" }, logFilterInput, logClearBtn),
    h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, ...["时间", "方向", "SN", "操作/主题", "结果码", "字节"].map((t) => h("th", { text: t })))), logBody)),
  );
  const diagPanel = createDiagPanel("mqtt", {
    filterButtonLabel: "筛选报文",
    onFilterDevice: (dev) => {
      logFilterInput.value = dev;
      drawRecentLogs();
      recentLogCard.scrollIntoView?.({ behavior: "smooth", block: "nearest" });
    },
  });

  function drawRecentLogs(): void {
    const q = logFilterInput.value.trim().toLowerCase();
    logClearBtn.hidden = !q;
    clear(logBody);
    const filtered = q
      ? cachedLogs.filter((r) => String(r.sn ?? "").toLowerCase().includes(q) || String(r.op ?? r.topic ?? "").toLowerCase().includes(q))
      : cachedLogs;
    const logs = filtered.slice(0, 20);
    if (!logs.length) {
      logBody.appendChild(h("tr", {}, h("td", { colspan: "6", class: "muted", text: q ? "没有符合当前筛选条件的 MQTT 报文" : "暂无 MQTT 流水" })));
      return;
    }
    for (const r of logs) {
      logBody.appendChild(
        h(
          "tr",
          {},
          h("td", { class: "mono timestamp", text: fmtDateTime(r.ts) }),
          h("td", {}, badge(r.dir === "tx" ? "下行" : r.dir === "note" ? "状态" : "上行", r.dir === "in" || r.dir === "rx" ? "pri" : "mut")),
          h("td", { class: "mono", text: r.sn ?? "—" }),
          h("td", { class: "mono", text: r.op ?? r.topic ?? "—" }),
          h("td", {}, r.code !== null && r.code !== undefined ? badge(String(r.code), r.code === 0 ? "ok" : "err") : "—"),
          h("td", { class: "mono", text: `${r.bytes ?? 0} B` }),
        ),
      );
    }
  }
  const subRows = h("tbody", { test: "subscription-rows" });
  const mode = h("select", { disabled: true, test: "discovery-mode", onchange: () => void saveMode() },
    h("option", { value: "auto", text: "自动发现模式" }), h("option", { value: "allowlist", text: "白名单订阅模式" }));
  const topic = h("input", { class: "mono", required: "", maxLength: 256, placeholder: "lab/+/status", test: "custom-topic" });
  const qos = h("select", { test: "custom-qos" }, h("option", { value: "0", text: "0" }), h("option", { value: "1", text: "1" }));
  const add = h("button", { class: "primary", text: "添加自定义观察主题", test: "custom-add" });
  const subForm = h("form", { class: "subscription-form", onsubmit: async (e) => {
    e.preventDefault();
    add.disabled = true;
    const r = await api("POST", SUBSCRIPTIONS, { topic: topic.value, qos: Number(qos.value) });
    add.disabled = false;
    if (!alive) return;
    if (r.status !== 201) return toast(r.body?.message ?? "添加订阅失败", "err");
    topic.value = "";
    void loadSubscriptions();
  } },
  h("div", { class: "form-grid" }, h("label", {}, "Topic Filter", topic), h("label", {}, "QoS", qos)),
  h("div", { class: "btn-group" }, add, h("a", { class: "btn sm", href: "#/log", text: "查看 MQTT 流水" })));

  let alive = true;
  let subscriptionGeneration = 0;
  let currentMode: Subscriptions["mode"] | undefined;
  let savingMode = false;

  function renderSubscriptions(state: Subscriptions): void {
    ++subscriptionGeneration;
    currentMode = state.mode;
    mode.value = state.mode;
    mode.disabled = savingMode;
    const rows = state.active.map((s) => h("tr", {},
      h("td", { class: "mono subscription-topic", text: s.topic }),
      h("td", { text: String(s.qos) }),
      h("td", {}, badge(SOURCE_LABEL[s.source], s.source === "custom" ? "pri" : "mut"),
        s.sn && h("span", { class: "muted", text: ` ${s.sn}` })),
      h("td", {}, s.source === "custom" && h("button", { class: "sm danger", text: "取消订阅", onclick: async (e) => {
        const action = e.currentTarget as HTMLButtonElement;
        action.disabled = true;
        const r = await api("DELETE", SUBSCRIPTIONS, { topic: s.topic });
        action.disabled = false;
        if (!alive) return;
        if (r.status !== 200) return toast(r.body?.message ?? "取消订阅失败", "err");
        void loadSubscriptions();
      } }))));
    subRows.replaceChildren(...(rows.length ? rows : [h("tr", {}, h("td", { colspan: "4", class: "empty", text: "暂无生效订阅" }))]));
  }

  async function loadSubscriptions(): Promise<void> {
    const generation = ++subscriptionGeneration;
    const r = await api<Subscriptions>("GET", SUBSCRIPTIONS);
    if (!alive || generation !== subscriptionGeneration) return;
    if (r.status !== 200) return toast("读取订阅列表失败", "err");
    renderSubscriptions(r.body);
  }

  async function saveMode(): Promise<void> {
    savingMode = mode.disabled = true;
    const r = await api("PUT", `${SUBSCRIPTIONS}/mode`, { mode: mode.value });
    savingMode = mode.disabled = false;
    if (!alive) return;
    if (r.status !== 200) {
      if (currentMode) mode.value = currentMode;
      return toast(r.body?.message ?? "切换设备发现模式失败", "err");
    }
    void loadSubscriptions();
  }

  const render = (ov: any, lab: any): void => {
    const cfg = ov.config ?? {};
    const devices: any[] = ov.devices ?? [];
    const onlineCnt = devices.filter((d) => d.online).length;
    const tlsInfo = cfg.mqttTls ?? {};
    const host = location.hostname || "34.150.68.236";

    clear(kpiWrap);
    const kpi = (label: string, val: string | HTMLElement, note: string) =>
      h("div", { class: "kpi" }, h("div", { class: "kpi-label", text: label }), h("div", { class: "kpi-value" }, val), h("div", { class: "kpi-note", text: note }));
    kpiWrap.append(
      kpi("Broker 连接", badge(ov.mqttConnected ? "已连接" : "已断开", ov.mqttConnected ? "ok" : "err"), String(cfg.mqttUrl ?? "—")),
      kpi("在线设备", `${onlineCnt} / ${devices.length}`, "实时跟踪 p2/<SN>/online"),
      kpi("TLS 传输", badge(tlsInfo.enabled ? `TLS 1.2 (${tlsInfo.rejectUnauthorized ? "严验 CA" : "跳过验链"})` : "明文 TCP", tlsInfo.enabled ? "ok" : "warn"), tlsInfo.servername ? `SNI: ${tlsInfo.servername}` : "IP / 默认 SNI"),
      kpi("最近报文", `${(ov.recentLogs ?? []).length} 条`, "协议 v1.0.1 / v1.1 · CA3"),
    );

    clear(portWrap);
    const mp = lab?.mqtt_ports ?? {};
    const pBadge = (port: string, label: string) => {
      const up = mp[port];
      return badge(`${port} ${label}: ${up === undefined ? "—" : up ? "监听中" : "未开启"}`, up ? "ok" : "mut");
    };
    portWrap.append(pBadge("8883", "TLS 1.2"), pBadge("1883", "明文调试"), pBadge("28883", "CA3 隔离中继"));

    clear(guideWrap);
    const items: Array<[string, string]> = [
      ["设备连接地址（TLS）", `${host}:8883`],
      ["明文调试端口（仅隔离）", `${host}:1883`],
      ["协议与心跳", "MQTT 3.1.1 · Clean Session=true · Keep Alive 60 s"],
      ["主题规范", "p2/<SN>/req · p2/<SN>/resp · p2/<SN>/evt · p2/<SN>/online · p2/<SN>/telemetry"],
      ["身份规则", "Client ID 和 Username 缺省使用 SN。网页或控制台支持 0–63 B 可见 ASCII。蓝牙 0x33 支持 15 B 加 NUL 或完整 16 B SN。"],
      ["CA 策略（V3.1.2）", "设备不内置 CA，首次启用 TLS 须经网页 /ca 或蓝牙 0x34 导入 CA"],
    ];
    for (const [k, v] of items) {
      guideWrap.appendChild(h("div", { class: "kv-item" }, h("div", { class: "kv-k", text: k }), h("div", { class: "kv-v mono", text: v })));
    }

    clear(devBody);
    const sorted = [...devices].sort((a, b) => Number(b.online) - Number(a.online) || a.sn.localeCompare(b.sn));
    if (!sorted.length) {
      devBody.appendChild(h("tr", {}, h("td", { colspan: "7", class: "muted", text: "暂无接入设备" })));
    }
    for (const d of sorted) {
      devBody.appendChild(
        h(
          "tr",
          {},
          h("td", { class: "mono" }, h("a", { href: `#/devices/${encodeURIComponent(d.sn)}`, text: d.sn })),
          h("td", {}, badge(d.online ? "在线" : "离线", d.online ? "ok" : "mut")),
          h("td", {}, syncBadge(d.sync_state)),
          h("td", { text: d.fw ?? "—" }),
          h("td", { class: "mono", text: d.set_ver ?? "—" }),
          h("td", { text: fmtDateTime(d.last_seen) }),
          h("td", {}, h("a", { class: "btn sm", href: `#/devices/${encodeURIComponent(d.sn)}`, text: "围栏与 CA" })),
        ),
      );
    }

    diagPanel.update(lab);

    cachedLogs = Array.isArray(ov.recentLogs) ? ov.recentLogs : [];
    drawRecentLogs();
  };

  const load = async (): Promise<void> => {
    const [ov, lab] = await Promise.all([api("GET", "/api/mqtt/overview"), api("GET", "/api/lab/status")]);
    if (!alive) return;
    if (ov.status !== 200) return toast("读取 MQTT 概览失败", "err");
    render(ov.body, lab.status === 200 ? lab.body : null);
  };

  root.append(
    h(
      "div",
      { class: "page-head" },
      h("div", {}, h("h2", { text: "MQTT 平台接入与运行状态" }), h("p", { text: "查看测试 Broker 端口状态、设备接入参数、在线终端与最新报文，支持直接进入设备远程轮换 CA。" })),
      h(
        "div",
        { class: "btn-group" },
        h("button", { text: "复制 TLS 地址", onclick: () => copyText(`${location.hostname || "34.150.68.236"}:8883`, "MQTT TLS 地址") }),
        h("a", { class: "btn", href: "#/log", text: "完整 MQTT 流水" }),
        h("button", { class: "primary", text: "刷新状态", onclick: () => void load() }),
      ),
    ),
    kpiWrap,
    diagPanel.el,
    h("section", { class: "card" },
      h("div", { class: "card-head" }, h("h3", { text: "订阅与设备发现管理" })),
      h("label", {}, "设备发现模式", mode),
      h("p", { class: "muted", text: "自动发现模式使用 p2/+/… 等通配主题发现设备。白名单模式仅同步已登记且启用监听的设备。自定义观察主题在两种模式下均生效。" }),
      h("div", { class: "table-wrap" }, h("table", {},
        h("thead", {}, h("tr", {}, ...["主题", "QoS", "来源", "操作"].map((text) => h("th", { text })))), subRows)),
      subForm),
    h(
      "div",
      { class: "card" },
      h("div", { class: "card-head" }, h("h3", { text: "Broker 端口与接入参数" }), portWrap),
      guideWrap,
    ),
    h(
      "div",
      { class: "grid-2" },
      h(
        "div",
        { class: "card" },
        h("div", { class: "card-head" }, h("h3", { text: "已接入设备" }), h("a", { class: "btn sm", href: "#/devices", text: "全部设备" })),
        h("div", { class: "table-wrap" }, h("table", {}, h("thead", {}, h("tr", {}, ...["SN", "状态", "同步", "固件", "set_ver", "最近通信", "操作"].map((t) => h("th", { text: t })))), devBody)),
      ),
      recentLogCard,
    ),
  );

  void load();
  void loadSubscriptions();
  const off = onWs((m) => {
    if (m.t === "broker" || m.t === "device" || m.t === "device_deleted") void load();
    if (m.t === "subscriptions") renderSubscriptions(m as unknown as Subscriptions);
  });
  const offState = onWsState(() => { if (wsState.connected) void loadSubscriptions(); });
  const timer = setInterval(() => void load(), 8000);
  return () => {
    alive = false;
    off();
    offState();
    clearInterval(timer);
  };
}
