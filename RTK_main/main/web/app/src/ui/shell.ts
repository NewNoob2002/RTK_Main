// 全局状态、常暗侧栏、顶栏胶囊、移动底栏和路由出口。页面构造由启动层注入。
import { Lifecycle, type Clock } from "../core/lifecycle";
import { Router, type Route } from "../core/router";
import type { Language, Store, Theme } from "../core/store";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { badge, type BadgeState } from "./components/display";
import { alert, toast } from "./components/feedback";
import { bottomTabs, sidebar, type NavGroup, type NavItem } from "./components/navigation";
import { dialog, drawer } from "./components/overlays";
import { listen } from "./components/shared";
import { h } from "./dom";
import { icon, type IconName } from "./icons";
import { correctionView, fixBadge, gateState } from "./receiver-status";

const NAV = {
    overview: ["overview", "layout-dashboard"],
    satellites: ["satellites", "crosshair"],
    position: ["position", "map-pin"],
    gnss: ["gnss", "cpu"],
    output: ["output", "list"],
    network: ["network", "wifi"],
    ntrip: ["ntrip", "radio-tower"],
    bluetooth: ["bluetooth", "bluetooth"],
    fence: ["fence", "shield-check"],
    diagnostics: ["diagnostics", "activity"],
    firmware: ["firmware", "download"],
    system: ["system", "sliders-horizontal"],
    "system/certs": ["caNav", "shield-check"],
    "system/factory": ["factory", "shield-check"],
} satisfies Record<Route, [MessageKey, IconName]>;
const GROUPS = [
    ["monitoring", ["overview", "satellites", "position"]],
    ["configuration", ["gnss", "output", "network", "ntrip", "bluetooth", "fence"]],
    ["system", ["diagnostics", "firmware", "system", "system/certs"]],
] as const;
const BOTTOM = ["overview", "gnss", "output", "ntrip"] as const;
const THEME_CYCLE: readonly Theme[] = ["system", "light", "dark"];
const THEME_ICON: Record<Theme, IconName> = { light: "sun", dark: "moon", system: "monitor" };
const THEME_KEY: Record<Theme, MessageKey> = { light: "light", dark: "dark", system: "systemTheme" };
const SVG_NS = "http://www.w3.org/2000/svg";

export interface ShellPage {
    el: HTMLElement;
    local?: boolean;
    controls?: HTMLFieldSetElement;
    headerExtra?: HTMLElement;
    setVisible?(visible: boolean): void;
}
type MountPage<Extra extends string> = (route: Route | Extra, supported: boolean, lang: Language,
    scope: Lifecycle, announce: (result: string) => void) => ShellPage;

/** Creates the original instrument wordmark with the V1 SVG proportions. */
function wordmark(className = "brand"): HTMLElement {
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
    return h("a", { attrs: { class: className, href: "#/overview" } }, [mark, "Singular", h("b", { text: "XYZ" })]);
}

/** Formats uptime compactly for the sidebar footer without fabricating missing data. */
function shortUptime(seconds?: number): string {
    if (seconds === undefined || seconds < 0) return "";
    const d = Math.floor(seconds / 86400);
    const hrs = Math.floor(seconds / 3600) % 24;
    const min = Math.floor(seconds / 60) % 60;
    if (d > 0) return d + " d " + hrs + " h";
    if (hrs > 0) return hrs + " h " + min + " m";
    return min + " m";
}

/** Formats horizontal accuracy for header pill consistent with FM-12 thresholds. */
function formatHacc(mm?: number): string {
    if (mm === undefined || mm < 0) return "";
    return mm >= 1000 ? (mm / 1000).toFixed(2) + " m" : mm + " mm";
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

/** Builds a header telemetry pill with muted label and tabular value. */
function headerPill(id: string) {
    const label = h("span", { attrs: { class: "header-pill-k" } });
    const value = h("span", { attrs: { class: "header-pill-v" } });
    const el = h("span", { attrs: { class: "header-pill", id, hidden: true } }, [label, value]);
    return {
        el,
        update(k: string, v: string): void {
            el.hidden = !v;
            if (!v) return;
            if (label.textContent !== k) label.textContent = k;
            if (value.textContent !== v) value.textContent = v;
        },
    };
}

/** Mounts a single receiver shell and owns all shell-level events and route lifecycles. */
export function shell<Extra extends string = never>(store: Store, clock: Clock, mountPage: MountPage<Extra>,
    extra?: { path: Extra; title: (language: Language) => string },
    onExit?: () => Promise<string | void>, onLogout?: () => Promise<string | void>) {
    const scope = new Lifecycle();
    const live = h("span", { attrs: { class: "visually-hidden", "aria-live": "polite", "aria-atomic": "true" } });

    const connDot = h("span", { attrs: { class: "status-dot", "aria-hidden": "true" } });
    const connText = h("span", { attrs: { class: "conn-text" } });
    const connChip = h("span", { attrs: { id: "connection", class: "conn-chip" } }, [connDot, connText]);
    const headerIp = h("span", { attrs: { class: "header-ip", hidden: true } });

    const fix = badge({ text: "" });
    fix.el.id = "header-fix";
    const satsPill = headerPill("header-sats");
    const haccPill = headerPill("header-hacc");
    const corrPill = headerPill("header-corr");
    const gate = badge({ text: "", tone: "warn", shape: "square" });
    gate.el.id = "gga-held";

    const themeBtn = h("button", { attrs: { type: "button", class: "header-btn header-theme" } });
    const langBtn = h("button", { attrs: { type: "button", class: "header-btn header-lang" } });
    const logoutBtn = h("button", { attrs: { type: "button", class: "header-btn header-logout", hidden: !onLogout } });
    const headerSep = h("span", { attrs: { class: "header-sep", "aria-hidden": "true" } });

    const header = h("header", { attrs: { class: "header" } }, [
        wordmark("brand header-brand"),
        h("div", { attrs: { class: "header-conn" } }, [connChip, headerIp]),
        h("div", { attrs: { class: "header-right" } }, [
            fix.el, satsPill.el, haccPill.el, corrPill.el, gate.el, headerSep, themeBtn, langBtn, logoutBtn,
        ]),
    ]);

    const sideBoard = h("span", { attrs: { class: "side-board", hidden: true } });
    const sideNavSlot = h("div", { attrs: { class: "side-nav-slot" } });
    const device = h("span", { attrs: { class: "device-name", id: "device-name" } });
    const sideSub = h("span", { attrs: { class: "side-sub", hidden: true } });
    const sideExitLabel = h("span");
    const sideExit = h("button", { attrs: { type: "button", class: "side-exit" } }, [icon("bluetooth"), sideExitLabel]);
    const side = h("aside", { attrs: { class: "sidebar" } }, [
        h("div", { attrs: { class: "side-top" } }, [wordmark("brand side-brand"), sideBoard]),
        sideNavSlot,
        h("div", { attrs: { class: "side-footer" } }, [
            h("div", { attrs: { class: "side-meta" } }, [device, sideSub]),
            sideExit,
        ]),
    ]);

    const mobile = h("div", { attrs: { class: "mobile-navigation" } });
    const overlays = h("div");
    const exitOverlay = h("div");
    const notice = alert({ title: "" });
    const outlet = h("div", { attrs: { class: "page-outlet" } });
    const main = h("main", { attrs: { id: "main-content", class: "content" } }, [notice.el, outlet]);
    const workspace = h("div", { attrs: { class: "workspace" } }, [header, main, mobile]);
    // 侧栏/抽屉“退出到蓝牙”失败或结果未知时的可见反馈；弹窗已关闭，只写 live region 用户看不到（审查 R1C #3）。
    const actionToast = toast(clock);
    scope.add(actionToast.destroy);
    const el = h("div", { attrs: { class: "shell" } }, [side, workspace, overlays, exitOverlay, actionToast.el, live]);

    let lang = store.get("ui").lang;
    let current: Route | Extra = "overview";
    let navigation: Lifecycle | undefined;
    let exitScope: Lifecycle | undefined;
    let exitDialog: ReturnType<typeof dialog> | undefined;
    let exitSession = store.get("hello");
    let exiting = false;
    let navigationKey = "";
    let controls: HTMLFieldSetElement | undefined;
    let previousConnection = "";
    let previousFix = "";
    let announcementTimer: number | undefined;
    let changedConnection = "";
    let changedFix = "";
    let result = "";
    let drawerExitBtn: HTMLButtonElement | undefined;
    let drawerThemeBtn: HTMLButtonElement | undefined;
    let drawerLangBtn: HTMLButtonElement | undefined;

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

    /** Cycles through System -> Light -> Dark theme modes. */
    function cycleTheme(): void {
        const cur = store.get("ui").theme;
        const next = THEME_CYCLE[(THEME_CYCLE.indexOf(cur) + 1) % THEME_CYCLE.length] ?? "light";
        store.setTheme(next);
    }

    /** Toggles between English and Chinese interface locales. */
    function toggleLanguage(): void {
        store.setLanguage(lang === "en" ? "zh" : "en");
    }

    /** Invokes the injected Bluetooth exit command after session verification. */
    async function confirmExit(): Promise<void> {
        if (!onExit || exiting || store.get("conn").state !== "online" || store.get("op") !== "idle" ||
            exitSession !== store.get("hello")) return;
        exiting = true;
        showConnection();
        const message = await onExit();
        exiting = false;
        showConnection();
        if (typeof message === "string" && message) {
            // toast 自带 role=alert 播报，不再写 live region，避免重复朗读。
            actionToast.update({ text: message, error: true });
        }
    }

    /** Ends the Web login using the injected HTTP action. */
    async function signOut(): Promise<void> {
        if (!onLogout || logoutBtn.disabled) return;
        logoutBtn.disabled = true;
        try {
            const message = await onLogout();
            if (message) actionToast.update({ text: message, error: true });
        } finally {
            logoutBtn.disabled = false;
        }
    }

    /** Opens the Bluetooth exit confirmation dialog bound to the current session. */
    function requestExit(opener?: HTMLElement): void {
        if (!onExit || exiting || store.get("conn").state !== "online" || store.get("op") !== "idle") return;
        exitSession = store.get("hello");
        exitDialog?.open(opener);
    }

    /** Applies the selected theme and updates header and drawer theme toggles. */
    function showTheme(): void {
        const { theme } = store.get("ui");
        if (theme === "system") document.documentElement.removeAttribute("data-theme");
        else document.documentElement.setAttribute("data-theme", theme);
        const label = t(lang, "theme") + ": " + t(lang, THEME_KEY[theme]);
        themeBtn.textContent = "";
        themeBtn.appendChild(icon(THEME_ICON[theme]));
        themeBtn.setAttribute("aria-label", label);
        themeBtn.title = label;
        themeBtn.dataset.themeMode = theme;
        if (drawerThemeBtn) {
            drawerThemeBtn.textContent = "";
            drawerThemeBtn.appendChild(icon(THEME_ICON[theme]));
            drawerThemeBtn.appendChild(document.createTextNode(t(lang, THEME_KEY[theme])));
            drawerThemeBtn.setAttribute("aria-label", label);
        }
    }

    /** Rebuilds the exit dialog and updates localized header/sidebar labels. */
    function showLanguage(): void {
        document.documentElement.lang = lang === "zh" ? "zh-CN" : "en";
        langBtn.textContent = t(lang, "langShort");
        langBtn.setAttribute("aria-label", t(lang, "language"));
        langBtn.title = t(lang, "language");
        logoutBtn.textContent = t(lang, "authLogout");
        sideExitLabel.textContent = t(lang, "exitBt");
        exitScope?.dispose();
        exitScope = new Lifecycle();
        exitDialog = dialog({
            title: t(lang, "sysExit"),
            description: t(lang, "sysExitHelp"),
            cancel: t(lang, "cancel"),
            confirm: t(lang, "confirm"),
            onConfirm: () => { void confirmExit(); },
        });
        if (exitDialog.destroy) exitScope.add(exitDialog.destroy);
        exitOverlay.textContent = "";
        exitOverlay.appendChild(exitDialog.el);
        showTheme();
    }

    /** Shows or locks device controls using native fieldset semantics. */
    function showConnection(): void {
        const status = connection(store, lang);
        const conn = store.get("conn").state;
        const locked = conn !== "online" || store.get("op") !== "idle";
        connChip.dataset.state = conn;
        connChip.dataset.tone = status.badge.tone ?? "neutral";
        if (connText.textContent !== status.badge.text) connText.textContent = status.badge.text;
        connChip.title = status.badge.text;
        notice.el.hidden = !status.description;
        notice.update({ title: status.badge.text, description: status.description, tone: status.badge.tone });
        main.dataset.readonly = String(locked);
        if (controls) controls.disabled = locked;
        const exitDisabled = locked || exiting || !onExit;
        sideExit.disabled = exitDisabled;
        if (drawerExitBtn) drawerExitBtn.disabled = exitDisabled;
        if (locked || store.get("hello") !== exitSession) exitDialog?.close();
        if (status.badge.text !== previousConnection) {
            previousConnection = changedConnection = status.badge.text;
        }
    }

    /** Renders telemetry in place and omits header pills whose fields are absent. */
    function showStatus(): void {
        const st = store.get("status");
        const gnss = st.gnss;
        const cell = st.cellular;
        const hello = store.get("hello");
        const quality = fixBadge(lang, gnss?.fix);
        fix.update(quality);
        fix.el.setAttribute("aria-label", t(lang, "fix") + " " + quality.text);

        const count = gnss?.sats;
        satsPill.update(t(lang, "satsShort"), count !== undefined && count >= 0 ? String(count) : "");
        haccPill.update(t(lang, "haccShort"), formatHacc(gnss?.hacc_mm));
        const corrView = correctionView(lang, st.corr);
        if (corrView) corrPill.update("RTCM", corrView.age ? corrView.label + " · " + corrView.age : corrView.label);
        else corrPill.update("4G NTRIP", cell?.ntrip || "");

        // 固件在 4G 未取得地址时发 "--" 占位，与空地址同样省略。
        const ip = cell?.ip && cell.ip !== "--" ? cell.ip : "";
        headerIp.hidden = !ip;
        if (headerIp.textContent !== ip) headerIp.textContent = ip;

        gate.update({ text: t(lang, "ggaHeld"), tone: "warn", shape: "square" });
        gate.el.hidden = store.get("conn").state !== "online" || gateState(store.get("config"), gnss) !== "gateHolding";

        const board = hello?.board || "";
        sideBoard.hidden = !board;
        if (sideBoard.textContent !== board) sideBoard.textContent = board;

        const name = hello?.bt_name || "";
        if (device.textContent !== name) device.textContent = name;
        const subParts = [
            hello?.fw ? "FW " + hello.fw : "",
            st.dev?.uptime_s !== undefined && st.dev.uptime_s >= 0 ? "up " + shortUptime(st.dev.uptime_s) : "",
        ].filter(Boolean);
        const subText = subParts.join(" · ");
        sideSub.hidden = !subText;
        if (sideSub.textContent !== subText) sideSub.textContent = subText;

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
            const [label, glyph] = NAV[path];
            return { path, label: t(lang, label), icon: glyph };
        }
        const groups: NavGroup[] = GROUPS.map(([label, paths]) => ({
            label: t(lang, label), items: paths.filter((path) => available.includes(path)).map(item),
        }));
        const bottomPaths = BOTTOM.filter((path) => available.includes(path));
        const route = current === "system/factory" ? "system" : current;
        const label = t(lang, "navigation");
        const drawerNav = sidebar(label, groups.map((group) => ({ ...group,
            items: group.items.filter((entry) => !bottomPaths.includes(entry.path as typeof bottomPaths[number])) })), route);

        drawerThemeBtn = h("button", { attrs: { type: "button", class: "button button-secondary drawer-pref" } });
        drawerLangBtn = h("button", {
            text: t(lang, "langShort"),
            attrs: { type: "button", class: "button button-secondary drawer-pref", "aria-label": t(lang, "language") },
        });
        drawerExitBtn = h("button", { attrs: { type: "button", class: "button button-secondary drawer-exit" } }, [
            icon("bluetooth"), t(lang, "exitBt"),
        ]);
        const drawerTools = h("div", { attrs: { class: "drawer-tools" } }, [
            h("div", { attrs: { class: "drawer-prefs" } }, [drawerThemeBtn, drawerLangBtn]),
            drawerExitBtn,
        ]);
        const drawerBody = h("div", { attrs: { class: "drawer-body" } }, [drawerNav.el, drawerTools]);

        const panel = drawer({ title: t(lang, "more"), close: t(lang, "close"), body: drawerBody,
            onClose: () => trigger?.setAttribute("aria-expanded", "false") });
        const bar = bottomTabs({ label, active: route, items: bottomPaths.map((path) =>
            path === "output" ? { ...item(path), label: t(lang, "outputShort") } : item(path)), more: t(lang, "more"),
            drawerId: panel.id, onMore: () => {
                trigger?.setAttribute("aria-expanded", "true");
                panel.open(trigger);
            } });
        const trigger = bar.el.querySelector("button") ?? undefined;
        listen(navigation, drawerThemeBtn, "click", cycleTheme);
        listen(navigation, drawerLangBtn, "click", toggleLanguage);
        listen(navigation, drawerExitBtn, "click", () => {
            panel.close();
            requestExit();
        });
        listen(navigation, drawerNav.el, "click", (event) => {
            if (event.target instanceof Element && event.target.closest("a[href]")?.getAttribute("href") === location.hash) {
                panel.close();
            }
        });
        const wide = window.matchMedia("(min-width: 768px)");
        /** Closes the drawer when changing to a sidebar layout. */
        function handleWide(event: MediaQueryListEvent): void {
            if (event.matches) panel.close();
        }
        wide.addListener(handleWide);
        navigation.add(() => wide.removeListener(handleWide));
        if (bar.destroy) navigation.add(bar.destroy);
        if (panel.destroy) navigation.add(panel.destroy);
        sideNavSlot.textContent = mobile.textContent = overlays.textContent = "";
        sideNavSlot.appendChild(sidebar(label, groups, route).el);
        mobile.appendChild(bar.el);
        overlays.appendChild(panel.el);
        showTheme();
        showConnection();
    }

    const router = new Router<Extra>({
        read: () => location.hash === "#/correction" ? "#/ntrip" : location.hash,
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
        const head = h("div", { attrs: { class: "page-head" } }, [heading, page.headerExtra]);
        outlet.textContent = "";
        outlet.appendChild(head);
        outlet.appendChild(content);
        showConnection();
        showNavigation();
        return { focusHeading: () => heading.focus(), setVisible: page.setVisible };
    }, extra?.path);

    /** Attaches routing and shell observers after the shell joins the document. */
    function start(): void {
        showLanguage();
        showReadouts();
        router.setVisible(document.visibilityState !== "hidden");
        router.start();
        scope.add(() => router.stop());
        scope.add(() => navigation?.dispose());
        scope.add(() => exitScope?.dispose());
        scope.add(() => { if (announcementTimer !== undefined) clock.clear(announcementTimer); });
        listen(scope, themeBtn, "click", cycleTheme);
        listen(scope, langBtn, "click", toggleLanguage);
        listen(scope, logoutBtn, "click", () => { void signOut(); });
        listen(scope, sideExit, "click", () => requestExit(sideExit));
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
