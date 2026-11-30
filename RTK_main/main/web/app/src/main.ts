// P2a 调试壳，展示核心层真实握手和组快照。
import { HttpClient } from "./core/http";
import { createClock } from "./core/lifecycle";
import { isTheme, Store } from "./core/store";
import { socketUrl, Transport, type OpenSocket } from "./core/transport";
import { preferredLanguage, t } from "./i18n";
import { h } from "./ui/dom";
import "./styles/tokens.css";
import "./styles/base.css";

const store = new Store({
    get: (key) => window.localStorage.getItem(key),
    set: (key, value) => window.localStorage.setItem(key, value),
    remove: (key) => window.localStorage.removeItem(key),
}, preferredLanguage(navigator.language));
const clock = createClock((callback, ms) => window.setTimeout(callback, ms), (id) => window.clearTimeout(id));

/** Adapts the browser socket to the transport's three event callbacks. */
const openSocket: OpenSocket = (url, events) => {
    const socket = new WebSocket(url);
    socket.addEventListener("message", (event) => events.message(event.data as unknown));
    socket.addEventListener("close", events.close);
    socket.addEventListener("error", events.error);
    return {
        send(raw) {
            if (socket.readyState !== WebSocket.OPEN) return false;
            socket.send(raw);
            return true;
        },
        close: () => socket.close(),
    };
};
const transport = new Transport(socketUrl(location.protocol, location.host), openSocket, clock, store);
const http = new HttpClient<Blob>(() => new XMLHttpRequest(), clock);
const connLine = h("p", { attrs: { id: "connection" } });
const live = h("span", { attrs: { class: "visually-hidden", role: "status" } });
const deviceName = h("dd", { attrs: { id: "device-name" } });
const capsCount = h("dd", { attrs: { id: "caps-count" } });
const configCount = h("dd", { attrs: { id: "config-count" } });
const groups = ["dev", "gnss", "bt", "cellular"] as const;
const rawGroups = groups.map((key) => ({ key, label: h("dt", { text: key }), value: h("dd") }));

const themeChoice = h("select", {
    attrs: { id: "theme" },
    on: { change: () => { if (isTheme(themeChoice.value)) store.setTheme(themeChoice.value); } },
}, (["light", "dark", "system"] as const).map((theme) => h("option", {
    attrs: { value: theme }, text: t(store.get("ui").lang, theme),
})));

const lang = store.get("ui").lang;
document.documentElement.lang = lang === "zh" ? "zh-CN" : "en";
const heading = t(lang, "title");
document.title = heading;
document.body.appendChild(h("main", {}, [
    h("h1", { text: heading }), connLine, live,
    h("label", { text: t(lang, "theme") }, [themeChoice]),
    h("dl", {}, [
        h("dt", { text: t(lang, "device") }), deviceName,
        h("dt", { text: t(lang, "capabilities") }), capsCount,
        h("dt", { text: t(lang, "configuration") }), configCount,
        ...rawGroups.reduce<HTMLElement[]>((all, group) => all.concat(group.label, group.value), []),
    ]),
]));

/** Coalesces status changes for assistive technology to at most one announcement per five seconds. */
function announce(text: string, immediately: boolean): void {
    nextAnnouncement = text;
    if (immediately || announcementTimer === undefined) {
        live.textContent = text;
        if (announcementTimer === undefined) {
            announcementTimer = clock.set(5000, () => {
                announcementTimer = undefined;
                if (live.textContent !== nextAnnouncement) announce(nextAnnouncement, false);
            });
        }
    }
}

let announcementTimer: number | undefined;
let nextAnnouncement = "";

/** Displays the current connection state and departure reason. */
function showConnection(): void {
    const conn = store.get("conn");
    const reason = conn.reason;
    const message = conn.state === "left" && (reason === "exit" || reason === "idle" ||
        reason === "reboot" || reason === "freset") ? reason : conn.state;
    const label = t(lang, message);
    connLine.dataset.state = conn.state;
    connLine.textContent = label;
    announce(label, live.textContent === "");
}

/** Synchronizes the theme selector and the document theme. */
function showTheme(): void {
    const { theme } = store.get("ui");
    themeChoice.value = theme;
    if (theme === "system") document.documentElement.removeAttribute("data-theme");
    else document.documentElement.setAttribute("data-theme", theme);
}

/** Renders only validated device state as text. */
function showDevice(): void {
    deviceName.textContent = store.get("hello")?.bt_name ?? t(lang, "unavailable");
    capsCount.textContent = String(Object.keys(store.get("caps")).length);
    configCount.textContent = String(Object.keys(store.get("config")).length);
    const status = store.get("status");
    for (const { key, value } of rawGroups) {
        value.textContent = status[key] ? JSON.stringify(status[key]) : t(lang, "unavailable");
    }
}

store.subscribe("conn", showConnection);
store.subscribe("ui", showTheme);
for (const slice of ["hello", "caps", "config", "status"] as const) store.subscribe(slice, showDevice);
showTheme();
showConnection();
showDevice();
void http.getOtaInfo();
transport.start();

if (import.meta.env.MODE !== "production") {
    Object.assign(window, {
        __rtkDebug: {
            get subs() { return store.subscriptionCount; },
            get timers() { return clock.count; },
            get sockets() { return transport.stats.sockets; },
            toasts: 0,
        },
    });
}
