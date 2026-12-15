// 初始化浏览器端口、页面路由和单个接收机会话。
import { HttpClient } from "./core/http";
import { createClock } from "./core/lifecycle";
import { Store } from "./core/store";
import type { Route } from "./core/router";
import { socketUrl, Transport, type OpenSocket } from "./core/transport";
import { preferredLanguage, t } from "./i18n";
import { gallery, galleryTitle } from "./pages/gallery";
import { overviewPage } from "./pages/overview";
import { mountA } from "./pages/routes-a";
import { mountB } from "./pages/routes-b";
import { requestMessage } from "./pages/system";
import { positionPage } from "./pages/position";
import { satellitesPage } from "./pages/satellites";
import { TelemetryService } from "./services/telemetry-service";
import { shell } from "./ui/shell";
import "./styles/tokens.css";
import "./styles/base.css";
import "./styles/layout.css";
import "./styles/components.css";
import "./styles/pages-a.css";
import "./styles/pages-b.css";
import "./styles/telemetry.css";
import "./styles/fence.css";

const store = new Store({
    get: (key) => window.localStorage.getItem(key),
    set: (key, value) => window.localStorage.setItem(key, value),
    remove: (key) => window.localStorage.removeItem(key),
}, preferredLanguage(navigator.language));
const clock = createClock((callback, ms) => window.setTimeout(callback, ms), (id) => window.clearTimeout(id));

/** Adapts the browser socket and preserves the protocol close code. */
const openSocket: OpenSocket = (url, events) => {
    const socket = new WebSocket(url);
    socket.addEventListener("message", (event) => events.message(event.data as unknown));
    // 浏览器的 error 后会派发 close，等待关闭码再决定是否重连。
    socket.addEventListener("close", (event) => events.close(event.code));
    return {
        send(raw) {
            if (socket.readyState !== WebSocket.OPEN) return false;
            socket.send(raw);
            return true;
        },
        close: () => socket.close(),
    };
};
let loginRedirectPending = false;
/** Routes expired or explicitly closed sessions to the login form once. */
const onUnauthorized = () => {
    if (loginRedirectPending) return;
    loginRedirectPending = true;
    location.replace("/login");
};
const transport = new Transport(socketUrl(location.protocol, location.host), openSocket, clock, store, onUnauthorized);
const telemetry = new TelemetryService(store, transport.requests, clock);
const http = new HttpClient<Blob>(() => new XMLHttpRequest(), clock, onUnauthorized);
const extra = import.meta.env.DEV ? { path: "dev/components", title: galleryTitle } as const : undefined;
const view = shell(store, clock, (route, supported, lang, scope, announce) => {
    if (import.meta.env.DEV && route === extra?.path) return gallery(store, lang, scope, clock);
    if (route === "overview") return overviewPage(store, lang, scope);
    const ctx = { route: route as Route, supported, lang, scope, announce, store, clock, transport, http };
    if (route === "satellites") return satellitesPage(ctx, telemetry);
    if (route === "position") return positionPage(ctx, telemetry);
    return (mountA(ctx) ?? mountB(ctx)) ?? overviewPage(store, lang, scope);
}, extra, async () => {
    const reply = await transport.requests.request({ t: "cmd", name: "exit" });
    return requestMessage(store.get("ui").lang, reply);
}, async () => {
    const reply = await http.logout();
    if (reply.kind === "ok") onUnauthorized();
    else if (reply.status !== 401) return t(store.get("ui").lang, "authLogoutError");
});
document.body.appendChild(view.el);
view.start();
void http.getOtaInfo();
transport.start();

if (import.meta.env.DEV) {
    Object.assign(window, {
        __rtkDebug: {
            get subs() { return store.subscriptionCount; },
            get timers() { return clock.count; },
            get sockets() { return transport.stats.sockets; },
            get toasts() { return document.querySelectorAll(".toast").length; },
        },
    });
}
