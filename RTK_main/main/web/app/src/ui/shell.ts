// 全局状态、导航和路由出口。页面构造由启动层注入。
import { Lifecycle, type Clock } from "../core/lifecycle";
import { Router, type Route } from "../core/router";
import type { Language, Store } from "../core/store";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { badge, type BadgeState } from "./components/display";
import { alert } from "./components/feedback";
import { bottomTabs, sidebar, type NavGroup, type NavItem } from "./components/navigation";
import { drawer } from "./components/overlays";
import { listen } from "./components/shared";
import { h } from "./dom";
import type { IconName } from "./icons";
import { themePicker } from "./preferences";
import { fixBadge, gateState } from "./receiver-status";

const NAV = {
    overview: ["overview", "layout-dashboard"],
    satellites: ["satellites", "satellite"],
    position: ["position", "radio"],
    diagnostics: ["diagnostics", "wrench"],
    gnss: ["gnss", "satellite"],
    output: ["output", "radio"],
    network: ["network", "wifi"],
    ntrip: ["ntrip", "download"],
    bluetooth: ["bluetooth", "bluetooth"],
    firmware: ["firmware", "upload"],
    system: ["system", "settings"],
    "system/factory": ["factory", "shield-check"],
} satisfies Record<Route, [MessageKey, IconName]>;
const GROUPS = [
    ["monitoring", ["overview", "satellites", "position", "diagnostics"]],
    ["configuration", ["gnss", "output", "network", "ntrip", "bluetooth"]],
    ["maintenance", ["firmware", "system"]],
] as const;
const BOTTOM = ["overview", "gnss", "output"] as const;
const SVG_NS = "http://www.w3.org/2000/svg";

export interface ShellPage {
    el: HTMLElement;
    local?: boolean;
    controls?: HTMLFieldSetElement;
}
type MountPage<Extra extends string> = (route: Route | Extra, supported: boolean, lang: Language,
    scope: Lifecycle, announce: (result: string) => void) => ShellPage;

/** Creates the original instrument wordmark with the V1 SVG proportions. */
function wordmark(): HTMLElement {
    const mark = document.createElementNS(SVG_NS, "svg");
    mark.setAttribute("class", "brand-mark");
    mark.setAttribute("aria-hidden", "true");
    mark.setAttribute("viewBox", "0 0 24 24");
    const circle = document.createElementNS(SVG_NS, "circle");
    circle.setAttribute("cx", "12");
    circle.setAttribute("cy", "12");
    circle.setAttribute("r", "4");
    const path = document.createElementNS(SVG_NS, "path");
    path.setAttribute("d", "M12 2v5M12 17v5M2 12h5M17 12h5");
    mark.appendChild(circle);
    mark.appendChild(path);
    return h("a", { attrs: { class: "brand", href: "#/overview" } }, [mark, "Singular", h("b", { text: "XYZ" })]);
}

/** Describes the current connection or exclusive receiver operation. */
function connection(store: Store, lang: Language): { badge: BadgeState; description?: string } {
    const conn = store.get("conn");
    const op = store.get("op");
    if (op !== "idle" || (conn.state === "left" && (conn.reason === "reboot" || conn.reason === "freset"))) {
        const rebooting = op === "rebooting" || op === "resetting" || conn.reason === "reboot" || conn.reason === "freset";
        const description = conn.reason === "freset" || op === "resetting" ? "freset" :
            rebooting ? "reboot" : "operationHelp";
        return { badge: { text: t(lang, rebooting ? "rebooting" : "upgrading"), tone: "warn", shape: "ring" },
            description: t(lang, description) };
    }
    if (conn.state === "online") return { badge: { text: t(lang, "online"), tone: "primary", shape: "check" } };
    const reason = conn.reason;
    const help = conn.state === "left" ? reason === "exit" || reason === "idle" ? reason : "closedHelp" :
        conn.state === "offline" ? "offlineHelp" : "connectingHelp";
    return { badge: { text: t(lang, conn.state), tone: conn.state === "offline" ? "danger" : "warn",
        shape: conn.state === "connecting" ? "ring" : "dash" }, description: t(lang, help) };
}

/** Mounts a single receiver shell and owns all shell-level events and route lifecycles. */
export function shell<Extra extends string = never>(store: Store, clock: Clock, mountPage: MountPage<Extra>,
    extra?: { path: Extra; title: (language: Language) => string }) {
    const scope = new Lifecycle();
    const live = h("span", { attrs: { class: "visually-hidden", "aria-live": "polite", "aria-atomic": "true" } });
    const connBadge = badge({ text: "" });
    connBadge.el.id = "connection";
    const fix = badge({ text: "" });
    fix.el.id = "header-fix";
    const sats = h("span", { attrs: { class: "header-sats" } });
    const gate = badge({ text: "", tone: "warn", shape: "square" });
    gate.el.id = "gga-held";
    const device = h("span", { attrs: { class: "device-name", id: "device-name" } });
    const tools = h("div", { attrs: { class: "header-tools" } });
    const header = h("header", { attrs: { class: "header" } }, [
        wordmark(), device,
        h("div", { attrs: { class: "header-status" } }, [connBadge.el, fix.el, sats, gate.el]), tools,
    ]);
    const side = h("aside", { attrs: { class: "sidebar" } });
    const mobile = h("div", { attrs: { class: "mobile-navigation" } });
    const overlays = h("div");
    const notice = alert({ title: "" });
    const outlet = h("div");
    const main = h("main", { attrs: { id: "main-content", class: "content" } }, [notice.el, outlet]);
    const el = h("div", { attrs: { class: "shell" } }, [header, side, main, mobile, overlays, live]);
    let lang = store.get("ui").lang;
    let current: Route | Extra = "overview";
    let headerTheme: ReturnType<typeof themePicker> | undefined;
    let navigation: Lifecycle | undefined;
    let navigationKey = "";
    let controls: HTMLFieldSetElement | undefined;
    let previousConnection = "";
    let previousFix = "";
    let announcementTimer: number | undefined;
    let changedConnection = "";
    let changedFix = "";
    let result = "";

    /** Delivers pending announcements with a five-second minimum interval. */
    function flushAnnouncement(): void {
        if (announcementTimer !== undefined || !(changedConnection || changedFix || result)) return;
        live.textContent = [changedConnection, changedFix, result].filter(Boolean).join(". ");
        changedConnection = changedFix = result = "";
        announcementTimer = clock.set(5000, () => { announcementTimer = undefined; flushAnnouncement(); });
    }

    /** Queues a localized operation result for the global live region. */
    function announce(message: string): void {
        result = message;
        flushAnnouncement();
    }

    /** Applies the selected theme and updates the compact header picker. */
    function showTheme(): void {
        const { theme } = store.get("ui");
        if (theme === "system") document.documentElement.removeAttribute("data-theme");
        else document.documentElement.setAttribute("data-theme", theme);
        headerTheme?.update({ value: theme });
    }

    /** Updates DOM language and installs the localized header controls. */
    function showLanguage(): void {
        document.documentElement.lang = lang === "zh" ? "zh-CN" : "en";
        headerTheme?.destroy();
        headerTheme = themePicker(store, lang, true);
        tools.textContent = "";
        tools.appendChild(headerTheme.el);
        showTheme();
    }

    /** Shows or locks device controls using native fieldset semantics. */
    function showConnection(): void {
        const status = connection(store, lang);
        const conn = store.get("conn").state;
        const locked = conn !== "online" || store.get("op") !== "idle";
        connBadge.el.dataset.state = conn;
        connBadge.update(status.badge);
        notice.el.hidden = !status.description;
        notice.update({ title: status.badge.text, description: status.description, tone: status.badge.tone });
        main.dataset.readonly = String(locked);
        if (controls) controls.disabled = locked;
        if (status.badge.text !== previousConnection) {
            previousConnection = changedConnection = status.badge.text;
        }
    }

    /** Renders telemetry in place and queues only changes to fix quality. */
    function showStatus(): void {
        const gnss = store.get("status").gnss;
        const quality = fixBadge(lang, gnss?.fix);
        fix.update(quality);
        fix.el.setAttribute("aria-label", t(lang, "fix") + " " + quality.text);
        const count = gnss?.sats;
        const satLabel = t(lang, "satsShort") + " " + (count === undefined || count < 0 ? "--" : count);
        if (sats.textContent !== satLabel) sats.textContent = satLabel;
        gate.update({ text: t(lang, "ggaHeld"), tone: "warn", shape: "square" });
        gate.el.hidden = store.get("conn").state !== "online" || gateState(store.get("config"), gnss) !== "gateHolding";
        const name = store.get("hello")?.bt_name || "--";
        if (device.textContent !== name) device.textContent = name;
        if (quality.text !== previousFix) {
            previousFix = quality.text;
            changedFix = gnss?.fix ? t(lang, "fix") + " " + quality.text : "";
        }
    }

    /** Updates related status atomically before publishing accessible feedback. */
    function showReadouts(): void {
        showConnection();
        showStatus();
        flushAnnouncement();
    }

    /** Rebuilds navigation when its language, active route or available pages change. */
    function showNavigation(): void {
        const available = router.available();
        const key = [lang, current, ...available].join("|");
        if (key === navigationKey) return;
        navigationKey = key;
        navigation?.dispose();
        navigation = new Lifecycle();
        /** Maps a known route to its localized link and icon. */
        function item(path: Route): NavItem {
            const [label, icon] = NAV[path];
            return { path, label: t(lang, label), icon };
        }
        const groups: NavGroup[] = GROUPS.map(([label, paths]) => ({
            label: t(lang, label), items: paths.filter((path) => available.includes(path)).map(item),
        }));
        const route = current === "system/factory" ? "system" : current;
        const label = t(lang, "navigation");
        const drawerNav = sidebar(label, groups.map((group) => ({ ...group,
            items: group.items.filter((entry) => !BOTTOM.some((path) => path === entry.path)) })), route);
        const panel = drawer({ title: t(lang, "more"), close: t(lang, "close"), body: drawerNav.el,
            onClose: () => trigger?.setAttribute("aria-expanded", "false") });
        const bar = bottomTabs({ label, active: route, items: BOTTOM.map((path) =>
            path === "output" ? { ...item(path), label: t(lang, "outputShort") } : item(path)), more: t(lang, "more"),
            drawerId: panel.id, onMore: () => {
                trigger?.setAttribute("aria-expanded", "true");
                panel.open(trigger);
            } });
        const trigger = bar.el.querySelector("button") ?? undefined;
        listen(navigation, drawerNav.el, "click", (event) => {
            if (event.target instanceof Element && event.target.closest("a[href]")?.getAttribute("href") === location.hash) {
                panel.close();
            }
        });
        const wide = window.matchMedia("(min-width: 640px)");
        /** Closes the drawer when changing to a sidebar layout. */
        function handleWide(event: MediaQueryListEvent): void {
            if (event.matches) panel.close();
        }
        wide.addListener(handleWide);
        navigation.add(() => wide.removeListener(handleWide));
        if (bar.destroy) navigation.add(bar.destroy);
        if (panel.destroy) navigation.add(panel.destroy);
        side.textContent = mobile.textContent = overlays.textContent = "";
        side.appendChild(sidebar(label, groups, route).el);
        mobile.appendChild(bar.el);
        overlays.appendChild(panel.el);
    }

    const router = new Router<Extra>({
        read: () => location.hash,
        write: (hash) => { location.hash = hash; },
        subscribe: (callback) => {
            window.addEventListener("hashchange", callback);
            return () => window.removeEventListener("hashchange", callback);
        },
    }, store, (route, supported, pageScope) => {
        current = route;
        const title = route === extra?.path ? extra.title(lang) : t(lang, NAV[route as Route][0]);
        const heading = h("h1", { text: title, attrs: { tabindex: -1, id: "page-title" } });
        document.title = title + " | " + t(lang, "title");
        const page = mountPage(route, supported, lang, pageScope, announce);
        controls = page.controls;
        let content = page.el;
        if (!page.local && !controls) {
            controls = h("fieldset", { attrs: { class: "device-controls", "aria-labelledby": heading.id } }, [content]);
            content = controls;
        }
        outlet.textContent = "";
        outlet.appendChild(heading);
        outlet.appendChild(content);
        showConnection();
        showNavigation();
        return { focusHeading: () => heading.focus() };
    }, extra?.path);

    /** Attaches routing and shell observers after the shell joins the document. */
    function start(): void {
        showLanguage();
        showReadouts();
        router.setVisible(document.visibilityState !== "hidden");
        router.start();
        scope.add(() => router.stop());
        scope.add(() => headerTheme?.destroy());
        scope.add(() => navigation?.dispose());
        scope.add(() => { if (announcementTimer !== undefined) clock.clear(announcementTimer); });
        listen(scope, document, "visibilitychange", () => router.setVisible(document.visibilityState !== "hidden"));
        scope.add(store.subscribe("caps", showNavigation));
        for (const slice of ["conn", "op", "status", "hello", "config"] as const) scope.add(store.subscribe(slice, showReadouts));
        scope.add(store.subscribe("ui", (ui) => {
            if (ui.lang !== lang) {
                lang = ui.lang;
                showLanguage();
                router.refresh();
                showReadouts();
            } else showTheme();
        }));
    }
    return { el, start, destroy: () => scope.dispose() };
}
