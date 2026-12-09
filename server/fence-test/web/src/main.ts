// 入口：哈希路由 + 登录态 + WebSocket 状态指示 + 日夜主题切换。
import "./style.css";
import { api, connectWs, disconnectWs, onWsState, setOnUnauthorized, wsState } from "./api.js";
import { append, clear, h } from "./dom.js";
import { loginPage } from "./pages/login.js";
import { devicesPage } from "./pages/devices.js";
import { detailPage } from "./pages/detail.js";
import { logPage } from "./pages/log.js";
import { eventsPage } from "./pages/events.js";
import { adminPage } from "./pages/admin.js";
import { mqttPage } from "./pages/mqtt.js";
import { ntripPage } from "./pages/ntrip.js";
import { httpLabPage } from "./pages/httpLab.js";

const app = document.getElementById("app")!;
let cleanup: (() => void) | undefined;
let cleanupShell: (() => void) | undefined;
let routeGeneration = 0;
let authed = false;

function initTheme(): void {
  const saved = localStorage.getItem("rtk_theme");
  if (saved === "light" || saved === "dark") {
    document.documentElement.setAttribute("data-theme", saved);
  }
}

function toggleTheme(btn: HTMLButtonElement): void {
  const cur = document.documentElement.getAttribute("data-theme");
  const darkNow = cur === "dark" || (!cur && matchMedia("(prefers-color-scheme: dark)").matches);
  const next = darkNow ? "light" : "dark";
  document.documentElement.setAttribute("data-theme", next);
  localStorage.setItem("rtk_theme", next);
  btn.textContent = next === "dark" ? "日间" : "夜间";
}

initTheme();

setOnUnauthorized(() => {
  authed = false;
  disconnectWs();
  if (location.hash !== "#/login") location.hash = "#/login";
  else void route();
});

function shell(active: string): HTMLElement {
  const dot = h("span", { class: "wsdot" + (wsState.connected ? " on" : ""), test: "ws-dot" });
  const wsText = h("span", { text: wsState.connected ? "实时已连" : "实时断开" });
  cleanupShell = onWsState(() => {
    dot.classList.toggle("on", wsState.connected);
    wsText.textContent = wsState.connected ? "实时已连" : "实时断开";
  });
  const link = (href: string, text: string, key: string) =>
    h("a", { href, text, class: active === key ? "active" : "", "aria-current": active === key ? "page" : undefined, test: `nav-${key}` });

  const curTheme = document.documentElement.getAttribute("data-theme");
  const isDark = curTheme === "dark" || (!curTheme && matchMedia("(prefers-color-scheme: dark)").matches);
  const themeBtn = h("button", {
    class: "sm",
    text: isDark ? "日间" : "夜间",
    onclick: () => toggleTheme(themeBtn),
  });
  const out = h("button", {
    class: "sm",
    text: "退出",
    test: "logout",
    onclick: async () => {
      await api("POST", "/api/logout", {});
      authed = false;
      disconnectWs();
      location.hash = "#/login";
    },
  });

  const view = h("main", { id: "view" });
  const top = h("header", { class: "top" },
    h("a", { href: "#/devices", class: "brand" }, h("span", { class: "brand-mark", "aria-hidden": "true" }), h("h1", { text: "RTK P2 控制台" })),
    h("div", { class: "top-actions" }, h("span", { class: "ws-pill", role: "status" }, dot, wsText), themeBtn, out));
  const nav = h("nav", { class: "console-nav", "aria-label": "主导航" },
    h("div", { class: "nav-group" }, h("span", { text: "设备监控" }),
      link("#/devices", "设备与围栏", "devices"),
      link("#/events", "事件", "events"),
      link("#/log", "MQTT 流水", "log")),
    h("div", { class: "nav-group" }, h("span", { text: "接入与诊断" }),
      link("#/mqtt", "MQTT 接入", "mqtt"),
      link("#/ntrip", "NTRIP 转接", "ntrip"),
      link("#/http-lab", "HTTP(S) 与证书", "http-lab"),
      link("#/admin", "管理员诊断", "admin")));
  clear(app);
  append(app, [top, h("div", { class: "console-layout" }, nav, view)]);
  return view;
}

async function route(): Promise<void> {
  const generation = ++routeGeneration;
  cleanup?.();
  cleanup = undefined;
  cleanupShell?.();
  cleanupShell = undefined;
  const hash = location.hash.replace(/^#/, "") || "/devices";
  if (!authed) {
    const me = await api("GET", "/api/me");
    if (generation !== routeGeneration) return;
    authed = me.status === 200;
  }
  if (!authed) {
    clear(app);
    cleanup = loginPage(app, () => {
      authed = true;
      location.hash = "#/devices";
    });
    if (hash !== "/login") history.replaceState(null, "", "#/login");
    return;
  }
  if (hash === "/login") {
    location.hash = "#/devices";
    return;
  }
  connectWs();
  let m: RegExpExecArray | null;
  if ((m = /^\/devices\/([^/?]+)(\?tab=fences)?$/.exec(hash))) cleanup = detailPage(shell("devices"), decodeURIComponent(m[1]), m[2] ? "fences" : "overview");
  else if (hash === "/mqtt") cleanup = mqttPage(shell("mqtt"));
  else if (hash === "/ntrip") cleanup = ntripPage(shell("ntrip"));
  else if (hash === "/http-lab") cleanup = httpLabPage(shell("http-lab"));
  else if (hash === "/log") cleanup = logPage(shell("log"));
  else if (hash === "/events") cleanup = eventsPage(shell("events"));
  else if (hash === "/admin") cleanup = adminPage(shell("admin"));
  else cleanup = devicesPage(shell("devices"));
}

window.addEventListener("hashchange", () => void route());
void route();
