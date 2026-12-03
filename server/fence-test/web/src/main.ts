// 入口：哈希路由 + 登录态 + WebSocket 状态指示。
import "./style.css";
import { api, connectWs, disconnectWs, onWsState, setOnUnauthorized, wsState } from "./api.js";
import { append, clear, h } from "./dom.js";
import { loginPage } from "./pages/login.js";
import { devicesPage } from "./pages/devices.js";
import { detailPage } from "./pages/detail.js";
import { logPage } from "./pages/log.js";
import { eventsPage } from "./pages/events.js";
import { adminPage } from "./pages/admin.js";

const app = document.getElementById("app")!;
let cleanup: (() => void) | undefined;
let authed = false;

setOnUnauthorized(() => {
  authed = false;
  disconnectWs();
  if (location.hash !== "#/login") location.hash = "#/login";
  else void route();
});

function shell(active: string): HTMLElement {
  const dot = h("span", { class: "wsdot" + (wsState.connected ? " on" : ""), test: "ws-dot" });
  onWsState(() => dot.classList.toggle("on", wsState.connected));
  const link = (href: string, text: string, key: string) => h("a", { href, text, class: active === key ? "active" : "", test: `nav-${key}` });
  const out = h("button", {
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
  const top = h("header", { class: "top" }, h("h1", { text: "围栏测试服务器" }), h("nav", {}, link("#/devices", "设备", "devices"), link("#/log", "MQTT 流水", "log"), link("#/events", "事件", "events"), link("#/admin", "管理员诊断", "admin")), dot, out);
  clear(app);
  append(app, [top, view]);
  return view;
}

async function route(): Promise<void> {
  cleanup?.();
  cleanup = undefined;
  const hash = location.hash.replace(/^#/, "") || "/devices";
  if (!authed) {
    const me = await api("GET", "/api/me");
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
  if ((m = /^\/devices\/([^/]+)$/.exec(hash))) cleanup = detailPage(shell("devices"), decodeURIComponent(m[1]));
  else if (hash === "/log") cleanup = logPage(shell("log"));
  else if (hash === "/events") cleanup = eventsPage(shell("events"));
  else if (hash === "/admin") cleanup = adminPage(shell("admin"));
  else cleanup = devicesPage(shell("devices"));
}

window.addEventListener("hashchange", () => void route());
void route();
