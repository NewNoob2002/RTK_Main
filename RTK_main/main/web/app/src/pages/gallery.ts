// 仅开发与独立陈列构建加载，不发送设置或操作请求。
import type { Clock, Lifecycle } from "../core/lifecycle";
import type { Language, Store } from "../core/store";
import { t } from "../i18n";
import { enGallery, type GalleryKey, type MessageKey } from "../i18n/en";
import { zhGallery } from "../i18n/zh";
import { button, checkbox, input, segmentedControl, select, stepper, toggleSwitch } from "../ui/components/controls";
import { badge, card, emptyState, errorState, loadingState, offlineState, progress, saveState, statusDot, table } from "../ui/components/display";
import { alert, toast } from "../ui/components/feedback";
import { bottomTabs, sidebar, tabs, type NavItem } from "../ui/components/navigation";
import { dialog, drawer, tooltip } from "../ui/components/overlays";
import type { Component } from "../ui/components/shared";
import { h } from "../ui/dom";
import { icon, type IconName } from "../ui/icons";
import { fixBadge } from "../ui/receiver-status";
import type { ShellPage } from "../ui/shell";

const GLYPHS: readonly IconName[] = ["layout-dashboard", "satellite", "radio", "wifi", "settings", "wrench", "upload",
    "download", "bluetooth", "shield-check", "circle-question-mark", "menu", "x", "chevron-down", "refresh-cw", "check",
    "triangle-exclamation-point", "circle-exclamation-point", "sun", "moon", "monitor", "cpu", "list", "radio-tower",
    "activity", "sliders-horizontal", "signal", "crosshair", "map-pin", "rotate-ccw", "ellipsis",
    "fence"];

/** Translates gallery-only labels independently of the production dictionary. */
export function galleryTitle(lang: Language): string {
    return (lang === "zh" ? zhGallery : enGallery).demoTitle;
}

/** Exercises the real components and shell operation feedback with local state only. */
export function gallery(store: Store, lang: Language, scope: Lifecycle, clock: Clock): ShellPage {
    const demo = lang === "zh" ? zhGallery : enGallery;
    /** Resolves either a shared component label or a gallery-only caption. */
    function copy(key: MessageKey | GalleryKey): string {
        return Object.prototype.hasOwnProperty.call(demo, key) ? demo[key as GalleryKey] : t(lang, key as MessageKey);
    }
    /** Adopts a component and returns its DOM element for composition. */
    function use<E extends HTMLElement>(component: Component<E, unknown>): E {
        if (component.destroy) scope.add(component.destroy);
        return component.el;
    }
    /** Groups related examples under a consistent card heading. */
    function section(title: GalleryKey, children: readonly Node[], columns = false): HTMLElement {
        return use(card({ title: copy(title),
            body: h("div", { attrs: { class: columns ? "gallery-grid" : "gallery-stack" } }, children) }));
    }
    const examples = toast(clock);
    const toasts = use(examples);
    const sampleDialog = dialog({ title: copy("demoDialogTitle"), description: copy("demoDialogHelp"), cancel: copy("cancel"),
        confirm: copy("confirm"), danger: true, onConfirm: () => examples.update({ text: copy("saved") }) });
    const dialogEl = use(sampleDialog);
    const states = [
        { label: copy("demoDisabled"), disabled: true },
        { label: copy("demoReadOnly"), readonly: true },
        { label: copy("demoPending"), pending: true },
    ];
    const actions = [
        use(button({ label: copy("demoPrimary"), variant: "primary" })),
        use(button({ label: copy("demoSecondary") })),
        use(button({ label: copy("demoGhost"), variant: "ghost" })),
        use(button({ label: copy("demoDanger"), variant: "danger" })),
        ...states.map((state) => use(button(state))),
        use(button({ label: copy("loading"), loading: true, variant: "primary" })),
        use(button({ label: copy("retry"), iconOnly: true, icon: "refresh-cw" })),
    ];
    const eventActions = [
        use(button({ label: copy("demoToastSuccess"), onClick: () => examples.update({ text: copy("saved") }) })),
        use(button({ label: copy("demoToastError"), onClick: () => examples.update({ text: copy("saveFailed"), error: true }) })),
        use(button({ label: copy("demoOpenDialog"), onClick: () => sampleDialog.open(dialogTrigger) })),
    ];
    const dialogTrigger = eventActions[2];
    const choices = ["1", "5", "10"].map((value) => ({ value, label: value + " Hz", disabled: value === "10" }));
    const rate = { label: copy("demoChoice"), value: "5", choices, onChange: () => {} };
    const step = { value: 15, label: copy("demoElevation"), min: 0, max: 90, unit: "°",
        hint: copy("demoRange"), rangeError: copy("demoRange"), decrease: copy("decrease"), increase: copy("increase"),
        clock, onCommit: () => {} };
    const form = section("demoForm", [
        use(input({ label: copy("demoName"), value: "P2-A1B2" })),
        use(input({ label: copy("demoElevation"), value: "", error: copy("demoRange"), unit: "°" })),
        use(select(rate)), use(stepper(step)),
        ...([] as HTMLElement[]).concat(...states.map((state) => [
            use(input({ ...state, value: "P2-A1B2" })), use(select({ ...rate, ...state })),
            use(stepper({ ...step, ...state })),
        ])),
        use(toggleSwitch({ label: copy("ggaGate"), checked: false, onChange: () => {} })),
        use(checkbox({ label: copy("satellites"), checked: true, onChange: () => {} })),
        use(segmentedControl(rate)),
        ...([] as HTMLElement[]).concat(...states.map((state) => [
            use(toggleSwitch({ ...state, checked: true, onChange: () => {} })),
            use(checkbox({ ...state, checked: false, onChange: () => {} })),
            use(segmentedControl({ ...rate, ...state })),
        ])),
    ], true);
    const feedback = section("demoActions", [
        h("div", { attrs: { class: "gallery-actions" } }, [...actions, ...eventActions]),
        ...(["neutral", "primary", "info", "warn", "danger"] as const).map((tone) =>
            alert({ title: copy(tone === "danger" ? "saveFailed" : "statusDemo"), description: copy("demoStateHelp"), tone }).el),
    ]);
    const links: NavItem[] = [
        { path: "overview", label: copy("overview"), icon: "layout-dashboard" },
        { path: "gnss", label: copy("gnss"), icon: "cpu" },
        { path: "output", label: copy("outputShort"), icon: "list" },
        { path: "ntrip", label: copy("ntrip"), icon: "radio-tower" },
    ];
    const navLabel = copy("navigation");
    const sideNav = sidebar(navLabel, [{ label: copy("monitoring"), items: links }], "overview");
    const drawerNav = sidebar(navLabel, [{ label: copy("configuration"), items: links.slice(1) }], "gnss");
    const sampleDrawer = drawer({ title: copy("more"), close: copy("close"), body: drawerNav.el,
        onClose: () => drawerTrigger?.setAttribute("aria-expanded", "false") });
    const previewBar = bottomTabs({ label: navLabel, items: links, active: "overview", more: copy("more"),
        drawerId: sampleDrawer.id, onMore: () => {
            drawerTrigger?.setAttribute("aria-expanded", "true");
            sampleDrawer.open(drawerTrigger);
        } });
    const drawerTrigger = previewBar.el.querySelector("button") ?? undefined;
    const navigation = section("demoNavigation", [
        use(tabs({ label: copy("navigation"), value: "gnss", choices: (["gnss", "output", "diagnostics"] as const)
            .map((key, idx) => ({ value: key, label: copy(key), count: idx === 0 ? 5 : idx === 1 ? 0 : undefined,
                panel: h("p", { text: copy(key) }), disabled: key === "diagnostics" })) })),
        use(tooltip({ label: copy("demoTooltip"), description: copy("demoTooltipHelp") })),
        h("div", { attrs: { class: "gallery-grid" } }, [sideNav.el, use(previewBar)]),
    ]);
    const display = section("demoDisplay", [
        h("div", { attrs: { class: "gallery-actions" } }, ["none", "single", "dgps", "float", "fixed"]
            .map((type) => badge(fixBadge(lang, type)).el)),
        h("div", { attrs: { class: "gallery-actions" } }, [
            statusDot({ text: copy("applied"), tone: "primary" }).el,
            statusDot({ text: copy("outRun"), tone: "warn" }).el,
            statusDot({ text: copy("outFail"), tone: "danger" }).el,
            statusDot({ text: copy("outOff"), tone: "neutral" }).el,
        ]),
        h("div", { attrs: { class: "gallery-actions" } }, GLYPHS.map((glyph) => icon(glyph))),
        use(table({ label: copy("satellites"), columns: [copy("satellites"), copy("demoFrequency"), copy("demoValue")],
            rows: [["GPS 03", "L1", "42 dB-Hz"], ["BeiDou 16", "B1", "38 dB-Hz"]], empty: copy("demoEmpty") })),
        use(table({ label: copy("satellites"), columns: [copy("satellites")], rows: [], empty: copy("demoEmpty") })),
        progress({ text: copy("demoUpload"), value: 65 }).el, progress({ text: copy("demoWait") }).el,
        ...(["unsaved", "saving", "saved", "partial", "saveFailed"] as const).map((kind) => use(saveState({
            lang, kind, applied: ["net.apn"], failedUnknown: ["net.user"], notRun: ["net.enable"],
        }))),
    ]);
    const view = { lang, description: copy("demoStateHelp") };
    const pageStates = section("demoStates", [
        use(emptyState(view)), use(loadingState(view)), use(errorState({ ...view, retry: () => {} })), use(offlineState(view)),
        use(card({ title: copy("device"), body: h("p", { text: "P2-A1B2" }),
            memory: { store, id: "gallery", defaultOpen: false } })),
    ], true);
    let owner: symbol | undefined;
    /** Previews operation states using the same store transitions as the shell. */
    function previewOperation(value: string): void {
        if (value === "idle") {
            if (owner) store.setOperation(owner, "idle");
            owner = undefined;
        } else if (value === "ota.uploading" || value === "rebooting") {
            if (owner) store.setOperation(owner, value);
            else owner = store.beginOperation(value);
        }
    }
    const operation = use(select({ label: copy("demoOperation"), value: "idle", onChange: previewOperation, choices: [
        { value: "idle", label: copy("demoNormal") }, { value: "ota.uploading", label: copy("upgrading") },
        { value: "rebooting", label: copy("rebooting") },
    ] }));
    scope.add(() => previewOperation("idle"));
    const controls = h("fieldset", { attrs: { class: "device-controls page-stack", "aria-label": copy("demoTitle") } },
        [feedback, form, navigation, display, pageStates]);
    return { el: h("div", { attrs: { class: "page-stack" } }, [operation, controls, dialogEl, use(sampleDrawer), toasts]), controls };
}
