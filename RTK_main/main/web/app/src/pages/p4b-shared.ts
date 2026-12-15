// P4b 共用界面设施：紧凑 DOM 辅助、生命周期守卫、错误映射、步进器与带保存条的五态表单。
import { hasCap, settingError } from "../core/caps";
import { Lifecycle } from "../core/lifecycle";
import type { Caps } from "../core/protocol";
import type { RequestResult } from "../core/request-queue";
import type { Language } from "../core/store";
import { t } from "../i18n";
import { enB } from "../i18n/en-b";
import type { MessageKey } from "../i18n/en";
import {
    beginFormSave, capRange, configBool, configInt, configString, discardMatchingDraft, isFormSaving,
    isSecretSet, orderEnableLast, runSerialBatch, subscribeFormSave,
    type SerialBatchItem, type SerialBatchReport,
} from "../services/config-service";
import { deleteProfile, loadProfiles, PROFILE_KEYS, saveProfile, type ProfileKind } from "../services/profiles";
import { button, checkbox, input, select, stepper, toggleSwitch, type Choice } from "../ui/components/controls";
import { badge, card, saveState, type BadgeState, type Tone } from "../ui/components/display";
import { alert, toast } from "../ui/components/feedback";
import { listen, type Component } from "../ui/components/shared";
import { copyText, h } from "../ui/dom";
import type { IconName } from "../ui/icons";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";

/** Checks whether a capability key is present and not explicitly false. */
export const capOn = (caps: Caps, key: string): boolean => hasCap(caps, key) && caps[key] !== false;
/** Builds a vertical grid stack container. */
export const stack = (kids: readonly (Node | false | null | undefined)[], hidden?: boolean): HTMLDivElement =>
    h("div", { attrs: { class: "pb-s", hidden } }, kids);
/** Builds a muted caption paragraph. */
export const muted = (text: string, hidden?: boolean): HTMLParagraphElement =>
    h("p", { text, attrs: { class: "muted", hidden } });
/** Builds a monospace inline span. */
export const mono = (text: string): HTMLSpanElement => h("span", { text, attrs: { class: "pb-m" } });
/** Builds a tabular-number inline span. */
export const num = (text: string): HTMLSpanElement => h("span", { text, attrs: { class: "pb-n" } });
/** Builds a horizontal button action row. */
export const actions = (kids: readonly (Node | false | null | undefined)[]): HTMLDivElement =>
    h("div", { attrs: { class: "pb-a" } }, kids);

/** Subscribes one callback to multiple store slices under the page lifecycle. */
export function watch(
    ctx: PageContext,
    slices: readonly ("status" | "config" | "pending" | "caps" | "conn" | "hello" | "drafts" | "catalog")[],
    fn: () => void,
): void {
    for (const s of slices) ctx.scope.add(ctx.store.subscribe(s, fn));
}

/** Builds a compact ghost copy button with temporary visual confirmation. */
export function copyButton(ctx: PageContext, read: () => string, disabled = true) {
    let timer: number | undefined;
    const label = t(ctx.lang, "caCopy");
    const done = t(ctx.lang, "copied");
    const btn = button({ label, variant: "ghost", disabled, onClick: () => copyText(read(), () => {
        ctx.announce(done);
        btn.el.textContent = done;
        if (timer !== undefined) ctx.clock.clear(timer);
        timer = ctx.clock.set(1500, () => { timer = undefined; btn.el.textContent = label; });
    }) });
    ctx.scope.add(() => { if (timer !== undefined) ctx.clock.clear(timer); btn.destroy(); });
    return btn;
}

/** Builds a collapsible card with memory and mounts it into the target container. */
export function addCard(
    ctx: PageContext, target: HTMLElement, id: string, title: string, icon: IconName, body: Node,
    extra: { status?: Node; actions?: Node; meta?: string | Node; footer?: Node; flush?: boolean } = {},
) {
    const c = card({ title, icon, body, memory: { store: ctx.store, id }, ...extra });
    if (c.destroy) ctx.scope.add(c.destroy);
    target.appendChild(c.el);
    return c;
}

/** Replaces a container's child component only while the parent page is alive. */
export function swapPanel(
    parent: HTMLElement, prev: Lifecycle | undefined, panel: Component, alive?: () => boolean,
): Lifecycle | undefined {
    prev?.dispose();
    if (alive && !alive()) {
        panel.destroy?.();
        return undefined;
    }
    const next = new Lifecycle();
    if (panel.destroy) next.add(panel.destroy);
    parent.textContent = "";
    parent.appendChild(panel.el);
    return next;
}

/** Maps a protocol or queue error code to localized copy with the raw code preserved. */
export function errorText(lang: Language, err: string): string {
    const k = err === "unsupported" ? "notSupported"
        : ("cfg_" + err) in enB ? ("cfg_" + err) as MessageKey : "cfg_failed";
    return t(lang, k) + " (" + err + ")";
}
/** Formats a catalog period in ms as Off or seconds text. */
export const formatPeriodMs = (lang: Language, ms: number): string => ms === 0 ? t(lang, "outOff") : (ms / 1000) + " s";
/** Formats bytes as KB or missing placeholder. */
export const formatKb = (b: number | undefined): string => typeof b === "number" && b >= 0 ? (b / 1024).toFixed(1) + " KB" : "--";

/** Formats uptime seconds as d/h/m/s or missing placeholder. */
export function formatUptime(s: number | undefined): string {
    if (typeof s !== "number" || s < 0) return "--";
    const d = Math.floor(s / 86400);
    return (d ? d + "d " : "") + (Math.floor(s / 3600) % 24) + "h " + (Math.floor(s / 60) % 60) + "m " + (s % 60) + "s";
}

/** Updates a list of text elements from corresponding optional values. */
export function setTexts(els: readonly Element[], values: readonly (string | number | undefined)[], missing = "--"): void {
    values.forEach((v, i) => {
        const text = v === undefined || v === "" ? missing : String(v);
        if (els[i]!.textContent !== text) els[i]!.textContent = text;
    });
}

/** Builds a semantic readouts definition list. */
export function readoutList(labels: readonly string[]) {
    const values = labels.map(() => h("dd"));
    const rows = labels.map((l, i) => h("div", {}, [h("dt", { text: l }), values[i]!]));
    return {
        el: h("dl", { attrs: { class: "readouts" } }, rows),
        values,
        rows,
    };
}

/** Maps a link or module state to a semantic badge while keeping the raw string. */
export function stateBadge(lang: Language, value: string | undefined, readyValue: string): BadgeState {
    if (!value || value === "off" || value === "idle") return { text: value || t(lang, "unavailable"), shape: "dash" };
    if (value === readyValue) return { text: value, tone: "primary", shape: "check" };
    if (value === "error" || value === "failed" || value === "power-fault") return { text: value, tone: "danger", shape: "dash" };
    return { text: value, tone: "warn", shape: "ring" };
}

/** Creates an initial neutral header badge. */
export const headerBadge = () => badge({ text: "--", shape: "dash" });

/** Builds a hidden-by-default alert paired with a single action button. */
function actionBanner(scope: Lifecycle, title: string, description: string | undefined, tone: Tone, btnLabel: string, onClick: () => void) {
    const notice = alert({ title, description, tone });
    const btn = button({ label: btnLabel, onClick });
    scope.add(btn.destroy);
    return { notice, el: stack([notice.el, actions([btn.el])], true) };
}

export interface PageHost {
    readonly el: HTMLDivElement;
    readonly controls: HTMLFieldSetElement;
    readonly overlays: HTMLDivElement;
    alive(): boolean;
    unknown(label?: string | false): void;
    notify(msg: string, error?: boolean): void;
    setKey(key: string, label: string, value: string, onUnsupported?: () => void): Promise<RequestResult>;
    finish(headerExtra?: HTMLElement): ShellPage;
}

/** Creates the page shell with unmount guards, offline controls and reconnect/toast feedback. */
export function createPageHost(ctx: PageContext): PageHost {
    const { lang, scope, store, clock, transport, announce } = ctx;
    let disposed = false;
    scope.add(() => { disposed = true; });
    const alive = () => !disposed;
    const toaster = toast(clock);
    scope.add(toaster.destroy);
    const unk = actionBanner(scope, t(lang, "cfgUnk"), t(lang, "cfgUnkD"), "warn", t(lang, "cfgReconn"), () => {
        unk.el.hidden = true;
        transport.reconnect();
    });
    let wasOnline = store.get("conn").state === "online";
    scope.add(store.subscribe("conn", (c) => {
        if (c.state === "online" && !wasOnline) unk.el.hidden = true;
        wasOnline = c.state === "online";
    }));
    const controls = h("fieldset", { attrs: { class: "device-controls pb-s" } });
    const overlays = h("div");
    const el = h("div", { attrs: { class: "page-stack" } }, [unk.el, controls, overlays, toaster.el]);

    const unknown = (label?: string | false) => {
        if (disposed) return;
        if (label === false) { unk.el.hidden = true; return; }
        unk.notice.update({ title: t(lang, "cfgUnk"), description: (label ? label + ": " : "") + t(lang, "cfgUnkD"), tone: "warn" });
        unk.el.hidden = false;
        announce(t(lang, "cfgUnk"));
    };
    const notify = (msg: string, error?: boolean) => {
        if (disposed) return;
        toaster.update({ text: msg, error });
        announce(msg);
    };
    const setKey = async (key: string, label: string, value: string, onUnsupported?: () => void) => {
        const res = await transport.requests.request({ t: "set", key, value });
        if (disposed) return res;
        if (res.kind === "ok") { unk.el.hidden = true; notify(label + ": " + t(lang, "saved")); }
        else if (res.kind === "unknown") unknown(label);
        else if (res.kind === "error" || res.kind === "rejected") {
            if (res.err === "unsupported") onUnsupported?.();
            notify(label + ": " + errorText(lang, res.err), true);
        }
        return res;
    };
    return { el, controls, overlays, alive, unknown, notify, setKey, finish: (headerExtra) => ({ el, controls, headerExtra }) };
}

/** Manages a caps-driven Stepper without clobbering user input on unrelated status ticks. */
export function createCapStepper(ctx: PageContext, opts: {
    readonly key: string; readonly label: string; readonly min: number; readonly max: number;
    readonly unit?: string; readonly hideWhenUnsupported?: boolean; readonly alive?: () => boolean;
    readonly onCommit: (v: number) => void;
}) {
    const { lang, scope, store, clock } = ctx;
    const el = h("div");
    let cs: Lifecycle | undefined;
    let sig = "";
    let last = "";
    let ctl: ReturnType<typeof stepper> | undefined;
    scope.add(() => cs?.dispose());

    /** Reconciles capability bounds, value and pending state. */
    function sync(disabled = false): void {
        if (opts.alive && !opts.alive()) return;
        const caps = store.get("caps");
        const ok = capOn(caps, opts.key);
        const r = capRange(caps, opts.key, opts.min, opts.max);
        const next = ok ? r.min + ":" + r.max : "none";
        if (next !== sig) {
            sig = next; last = "";
            if (!ok) { cs?.dispose(); cs = undefined; ctl = undefined; el.textContent = ""; if (!opts.hideWhenUnsupported) el.appendChild(muted(t(lang, "notSupported"))); }
            else {
                ctl = stepper({
                    label: opts.label, unit: opts.unit, hint: r.min + "–" + r.max + (opts.unit ?? ""),
                    min: r.min, max: r.max, value: configInt(store.displayValue(opts.key)),
                    decrease: t(lang, "decrease"), increase: t(lang, "increase"),
                    rangeError: t(lang, "cfgBad"), clock, onCommit: opts.onCommit,
                });
                cs = swapPanel(el, cs, ctl, opts.alive);
            }
        }
        if (ctl) {
            const v = configInt(store.displayValue(opts.key));
            const p = Boolean(store.get("pending")[opts.key]);
            const st = String(v) + "|" + p + "|" + disabled;
            if (st !== last) { last = st; ctl.update({ value: v, pending: p, disabled }); }
        }
    }
    return { el, sync };
}

/** Builds reactive banners for device-changed and caps-invalidated drafts. */
export function createDraftBanners(ctx: PageContext, keys: readonly string[]): HTMLElement {
    const { lang, scope, store } = ctx;
    const chg = actionBanner(scope, t(lang, "cfgChg"), undefined, "info", t(lang, "cfgDisc"), () => {
        for (const k of keys) store.discardDraft(k);
    });
    const inv = actionBanner(scope, t(lang, "cfgInv"), undefined, "warn", t(lang, "close"), () => {
        const d = store.get("drafts");
        for (const k of keys) if (d[k]?.invalidated) store.discardDraft(k);
    });
    const sync = () => {
        const d = store.get("drafts");
        chg.el.hidden = !keys.some((k) => Boolean(d[k] && !d[k]!.invalidated && d[k]!.deviceChanged));
        inv.el.hidden = !keys.some((k) => Boolean(d[k]?.invalidated));
    };
    scope.add(store.subscribe("drafts", sync));
    sync();
    return stack([inv.el, chg.el]);
}

export interface DraftMaskBit {
    readonly bit: number;
    readonly label: string;
}

export type DraftFieldTuple = readonly [
    key: string, label: string, kind: "switch" | "text" | "password" | "number" | "select" | "mask",
    extra?: {
        readonly unit?: string;
        readonly hint?: string;
        readonly full?: boolean;
        readonly inlineAction?: Node;
        readonly after?: Node;
        readonly choices?: (caps: Caps) => readonly Choice[];
        readonly bits?: readonly DraftMaskBit[];
        readonly requiredMessage?: string;
    },
];

export interface BatchStatusData {
    readonly kind: "unsaved" | "saving" | "saved" | "partial" | "saveFailed";
    readonly applied?: readonly string[];
    readonly failedUnknown?: readonly string[];
    readonly notRun?: readonly string[];
}

export interface BatchStatusView {
    readonly el: HTMLDivElement;
    update(data: BatchStatusData): void;
}

/** Wraps SaveState so saveFailed also displays failed and not-executed item lists. */
export function createBatchStatus(lang: Language): BatchStatusView {
    const base = saveState({ lang, kind: "saved" });
    const failDetails = h("div", { attrs: { class: "save-details", hidden: true } });
    const el = stack([base.el, failDetails], true);
    return {
        el,
        update(data) {
            base.update({ lang, ...data });
            const showFail = data.kind === "saveFailed" && Boolean(data.failedUnknown?.length || data.notRun?.length);
            failDetails.hidden = !showFail;
            failDetails.textContent = "";
            if (!showFail) return;
            for (const key of ["failedUnknown", "notRun"] as const) {
                const list = data[key] ?? [];
                if (!list.length) continue;
                failDetails.appendChild(h("section", {}, [
                    h("h3", { text: t(lang, key) }),
                    h("ul", {}, list.map((item) => h("li", { text: item }))),
                ]));
            }
        },
    };
}

/** Reports batch outcome via BatchStatusView, unknown banner and toast. */
export function reportBatch(
    lang: Language, host: PageHost, view: BatchStatusView, report: SerialBatchReport,
    okMsg?: string, unknownLabel?: string,
): BatchStatusData {
    const applied = report.applied.map(({ item }) => item.label);
    const failedUnknown = report.failedOrUnknown.map(({ item, result }) => item.label + " — " + (
        result.kind === "unknown" ? t(lang, "cfgUnk")
            : result.kind === "error" || result.kind === "rejected" ? errorText(lang, result.err) : t(lang, "cfg_failed")
    ));
    const notRun = report.notExecuted.map((item) => item.label);
    // 无任何成功且无 unknown 时判为明确失败（即使存在未执行项），同时保留失败项与未执行项列表。
    const kind: "saved" | "partial" | "saveFailed" = !failedUnknown.length && !notRun.length ? "saved"
        : !applied.length && !report.hasUnknown ? "saveFailed" : "partial";
    const st: BatchStatusData = { kind, applied, failedUnknown, notRun };
    if (!host.alive()) return st;
    view.el.hidden = false;
    view.update(st);
    if (report.hasUnknown) host.unknown(unknownLabel);
    if (kind === "saved") { host.unknown(false); host.notify(okMsg ?? t(lang, "saved")); }
    else host.notify(kind === "saveFailed" ? (failedUnknown[0] ?? t(lang, "saveFailed")) : t(lang, "partial"), true);
    return st;
}

/** Builds a draft-backed form with shared save locking, bottom save bar and strictly serial saving. */
export function buildDraftForm(
    ctx: PageContext, host: PageHost, specs: readonly DraftFieldTuple[],
    opts: {
        readonly enableLastKey?: string;
        readonly enableOkMessage?: string;
        /** Renders missing config snapshots as unavailable instead of coercing to control defaults. */
        readonly unavailableWhenMissing?: boolean;
        /**
         * Draft keys rendered outside the form (e.g. a page-header selector). They share the
         * form's dirty count, Save/Discard and save lock, but the caller renders their widget.
         */
        readonly externalKeys?: readonly { readonly key: string; readonly label: string }[];
    } = {},
) {
    const { lang, scope, store, transport } = ctx;
    const ext = opts.externalKeys ?? [];
    const keys = [...specs.map(([k]) => k), ...ext.map((e) => e.key)];
    const grid = h("div", { attrs: { class: "pb-s pb-fg" } });
    const statusView = createBatchStatus(lang);
    const dirtyDot = h("span", { attrs: { class: "status-dot", "aria-hidden": "true" } });
    const dirtyText = h("span");
    const dirtyLabel = h("span", { attrs: { class: "save-bar-dirty", hidden: true } }, [dirtyDot, dirtyText]);
    const saveBtn = button({ label: t(lang, "cfgSave"), variant: "primary", onClick: () => { void submit(); } });
    const discBtn = button({ label: t(lang, "cfgDisc"), onClick: () => {
        if (isFormSaving(store, keys)) return;
        for (const k of keys) store.discardDraft(k);
        for (const b of bound) b.e = undefined;
        lastReport = undefined;
        sync();
    } });
    scope.add(saveBtn.destroy);
    scope.add(discBtn.destroy);

    const bound = specs.map(([k, l, d, x]) => {
        const w = h("div", { attrs: { class: x?.full ? "pb-ff" : undefined } });
        const m = h("div", { attrs: { class: "field field-unavailable", hidden: true } }, [
            h("span", { text: l, attrs: { class: "field-label" } }),
            h("span", { text: t(lang, "unavailable"), attrs: { class: "muted" } }),
        ]);
        const slot = h("div");
        let row: HTMLElement;
        if (x?.inlineAction) {
            row = h("div", { attrs: { class: "pb-mount-row" } }, [slot, x.inlineAction]);
        } else {
            row = slot;
        }
        w.appendChild(m);
        w.appendChild(row);
        if (x?.after) w.appendChild(h("div", { attrs: { class: "pb-mount-extra" } }, [x.after]));
        grid.appendChild(w);
        return { k, l, d, x, w, m, row, slot, s: "", e: undefined as string | undefined, c: undefined as Lifecycle | undefined,
            u: undefined as ((v: string, dis: boolean, ps: boolean, e?: string) => void) | undefined };
    });
    scope.add(() => { for (const b of bound) b.c?.dispose(); });

    let lastReport: BatchStatusData | undefined;

    /** Mounts one field widget matching its live capability domain. */
    function mountField(b: typeof bound[number]): void {
        const onEdit = (val: string) => {
            if (isFormSaving(store, keys)) return;
            b.e = undefined; lastReport = undefined; store.editDraft(b.k, val);
        };
        if (b.d === "switch") {
            const sw = toggleSwitch({ label: b.l, checked: false, onChange: (c) => onEdit(c ? "1" : "0") });
            b.c = swapPanel(b.slot, b.c, sw, host.alive);
            b.u = (v, disabled) => sw.update({ checked: v === "1", disabled });
            return;
        }
        if (b.d === "select") {
            const choices = b.x?.choices ? b.x.choices(store.get("caps")) : [];
            const sel = select({ label: b.l, unit: b.x?.unit, hint: b.x?.hint, value: choices[0]?.value ?? "", choices, onChange: onEdit });
            b.c = swapPanel(b.slot, b.c, sel, host.alive);
            b.u = (v, disabled, _ps, error) => sel.update({ value: v, disabled, error });
            return;
        }
        if (b.d === "mask") {
            b.c?.dispose();
            const cs = new Lifecycle();
            const bits = b.x?.bits ?? [];
            const boxes = bits.map(({ bit, label }) => checkbox({
                label, checked: false, onChange: (checked) => {
                    if (isFormSaving(store, keys)) return;
                    const draft = store.get("drafts")[b.k];
                    const current = configInt(draft && !draft.invalidated ? draft.value : store.displayValue(b.k)) ?? 0;
                    const next = checked ? current | (1 << bit) : current & ~(1 << bit);
                    if (next === 0) {
                        b.e = b.x?.requiredMessage ?? t(lang, "cfgBad");
                        lastReport = undefined;
                        sync();
                        return;
                    }
                    b.e = undefined;
                    lastReport = undefined;
                    store.editDraft(b.k, String(next));
                },
            }));
            for (const box of boxes) cs.add(box.destroy);
            const error = h("small", { attrs: { class: "field-error", role: "alert", hidden: true } });
            const el = h("fieldset", { attrs: { class: "field field-mask" } }, [
                h("legend", { text: b.l }),
                h("div", { attrs: { class: "mask-options" } }, boxes.map((box) => box.el)),
                error,
            ]);
            b.slot.textContent = "";
            b.slot.appendChild(el);
            b.c = cs;
            b.u = (v, disabled, _ps, message) => {
                const mask = configInt(v) ?? 0;
                bits.forEach(({ bit }, index) => boxes[index]!.update({
                    checked: Boolean(mask & (1 << bit)), disabled,
                }));
                error.textContent = message ?? "";
                error.hidden = !message;
            };
            return;
        }
        const fld = input({ label: b.l, unit: b.x?.unit, hint: b.x?.hint, type: b.d, value: "", onChange: onEdit });
        b.c = swapPanel(b.slot, b.c, fld, host.alive);
        const raw = fld.el.querySelector("input");
        if (raw && b.c) { raw.autocomplete = "off"; listen(b.c, raw, "input", () => onEdit(raw.value)); }
        b.u = (v, disabled, ps, error) => {
            if (raw && b.d === "password") raw.placeholder = ps ? t(lang, "cfgPass") : "";
            fld.update({ value: v, disabled, error });
        };
    }

    /** Validates dirty drafts and submits them serially while locking conflicting edits. */
    async function submit(): Promise<void> {
        if (isFormSaving(store, keys)) return;
        const caps = store.get("caps");
        const drafts = store.get("drafts");
        const dirty = bound.filter((b) => Boolean(drafts[b.k] && !drafts[b.k]!.invalidated && hasCap(caps, b.k)));
        const extDirty = ext.filter((e) => Boolean(drafts[e.key] && !drafts[e.key]!.invalidated && hasCap(caps, e.key)));
        if (!dirty.length && !extDirty.length) return;
        let bad = false;
        for (const b of bound) b.e = undefined;
        for (const b of dirty) {
            const e = settingError(caps, undefined, b.k, drafts[b.k]!.value);
            if (e) { b.e = errorText(lang, e); bad = true; }
        }
        for (const e of extDirty) if (settingError(caps, undefined, e.key, drafts[e.key]!.value)) bad = true;
        if (bad) { host.notify(t(lang, "cfgBad"), true); sync(); return; }
        const submitted = new Map<string, string>();
        // 外部键（如差分模式）放在表单字段之前提交，失败时表单字段仍按原顺序报告“未执行”。
        let items: SerialBatchItem[] = [...ext.map((e) => ({ k: e.key, l: e.label })), ...bound]
            .filter((b) => extDirty.some((e) => e.key === b.k) || dirty.includes(b as typeof bound[number]))
            .map((b) => {
                const val = drafts[b.k]!.value;
                submitted.set(b.k, val);
                return { key: b.k, label: b.l, request: { t: "set" as const, key: b.k, value: val } };
            });
        if (opts.enableLastKey) items = orderEnableLast(items, opts.enableLastKey);
        const enabling = Boolean(opts.enableLastKey && items.some(
            (x) => x.request.t === "set" && x.request.key === opts.enableLastKey && x.request.value === "1",
        ));
        lastReport = undefined;
        const release = beginFormSave(store, keys);
        let report: SerialBatchReport;
        try {
            report = await runSerialBatch(transport.requests, items, undefined, (item) => {
                // 只丢弃仍等于本次提交值的草稿，避免旧 ACK 误删后续新编辑。
                if (item.key) discardMatchingDraft(store, item.key, submitted.get(item.key)!);
            });
        } finally {
            release();
        }
        if (!host.alive()) return;
        lastReport = reportBatch(lang, host, statusView, report, enabling ? opts.enableOkMessage : undefined);
        sync();
    }

    /** Synchronizes field values, capability revocations, drafts and the bottom save bar. */
    function sync(): void {
        if (!host.alive()) return;
        const caps = store.get("caps");
        const config = store.get("config");
        const drafts = store.get("drafts");
        const pending = store.get("pending");
        const saving = isFormSaving(store, keys);
        let dirtyCount = 0;
        for (const b of bound) {
            const ok = capOn(caps, b.k);
            b.w.hidden = !ok;
            if (!ok) {
                // 撤销单键能力时立即清空输入值（含密码）并释放控件监听。
                if (b.c) {
                    const raw = b.slot.querySelector("input");
                    if (raw) raw.value = "";
                    b.c.dispose();
                    b.c = undefined;
                    b.u = undefined;
                    b.s = "";
                    b.slot.textContent = "";
                }
                b.m.hidden = true;
                b.row.hidden = false;
                continue;
            }
            const sig = JSON.stringify(caps[b.k]);
            if (sig !== b.s) { b.s = sig; mountField(b); }
            const d = drafts[b.k];
            const hasSnapshot = !opts.unavailableWhenMissing ||
                Object.prototype.hasOwnProperty.call(config, b.k) || Boolean(d) || Boolean(pending[b.k]);
            b.m.hidden = hasSnapshot;
            b.row.hidden = !hasSnapshot;
            if (!hasSnapshot) continue;
            const isDirty = Boolean(d && !d.invalidated);
            if (isDirty) dirtyCount++;
            const c = store.displayValue(b.k);
            const v = isDirty ? d!.value : b.d === "password" ? ""
                : b.d === "switch" ? (configBool(c) ? "1" : "0") : (configString(c) ?? "");
            b.u?.(v, saving, isSecretSet(config[b.k]), b.e);
        }
        for (const e of ext) {
            const d = drafts[e.key];
            if (d && !d.invalidated && capOn(caps, e.key)) dirtyCount++;
        }
        saveBtn.update({ loading: saving, disabled: saving || dirtyCount === 0 });
        discBtn.update({ disabled: saving || dirtyCount === 0 });
        const showDirtyOnly = !saving && !lastReport && dirtyCount > 0;
        dirtyLabel.hidden = !showDirtyOnly;
        dirtyText.textContent = showDirtyOnly
            ? (dirtyCount === 1 ? t(lang, "unsavedOne") : dirtyCount + " " + t(lang, "unsavedMany"))
            : "";
        const kind = saving ? "saving" : lastReport?.kind;
        statusView.el.hidden = !kind;
        if (kind) statusView.update(lastReport && !saving ? lastReport : { kind });
    }

    const saveBar = h("div", { attrs: { class: "save-bar" } }, [
        h("div", { attrs: { class: "save-bar-status" } }, [dirtyLabel, statusView.el]),
        h("div", { attrs: { class: "save-bar-actions" } }, [discBtn.el, saveBtn.el]),
    ]);
    const body = h("div", { attrs: { class: "pb-s pb-form-pad" } }, [
        createDraftBanners(ctx, keys), grid,
    ]);
    scope.add(subscribeFormSave(store, sync));
    watch(ctx, ["caps", "config", "drafts", "pending", "conn"], sync);
    sync();
    return {
        el: h("div", {}, [body, saveBar]),
        sync,
    };
}

/** Builds a localStorage-backed server template toolbar (never saving passwords). */
export function buildProfileBar(ctx: PageContext, host: PageHost, kind: ProfileKind): HTMLElement {
    const { lang, scope, store } = ctx;
    const keys = PROFILE_KEYS[kind];
    let profiles = loadProfiles(kind);
    let selected = "";

    const picker = h("select", { attrs: { class: "control pb-tpl-pick", "aria-label": t(lang, "tplPick") } });
    const nameInput = h("input", { attrs: {
        type: "text", class: "control pb-tpl-name", maxlength: "32",
        placeholder: t(lang, "tplName"), "aria-label": t(lang, "tplName"),
    } });
    const saveBtn = button({ label: t(lang, "tplSave"), onClick: () => {
        const name = nameInput.value.trim();
        if (!name) return;
        const cfg = store.get("config");
        const drafts = store.get("drafts");
        const snap: Record<string, string> = {};
        for (const k of keys) {
            const d = drafts[k];
            if (d && !d.invalidated) { snap[k] = d.value; continue; }
            const c = cfg[k];
            if (typeof c === "boolean") snap[k] = c ? "1" : "0";
            else if (typeof c === "number" || typeof c === "string") snap[k] = String(c);
        }
        profiles = saveProfile(kind, name, snap);
        selected = name.slice(0, 32);
        render();
        host.notify(t(lang, "tplSaved"));
    } });
    const delBtn = button({ label: t(lang, "tplDel"), variant: "danger", disabled: true, onClick: () => {
        if (!selected) return;
        profiles = deleteProfile(kind, selected);
        selected = "";
        nameInput.value = "";
        render();
        host.notify(t(lang, "tplDeleted"));
    } });
    scope.add(saveBtn.destroy);
    scope.add(delBtn.destroy);

    /** Refreshes the template dropdown and action availability. */
    function render(): void {
        picker.textContent = "";
        const head = t(lang, "tplPick") + (profiles.length ? " (" + profiles.length + ")" : "");
        picker.appendChild(h("option", { text: head, attrs: { value: "" } }));
        for (const p of profiles) picker.appendChild(h("option", { text: p.name, attrs: { value: p.name } }));
        picker.value = selected;
        delBtn.update({ disabled: !selected });
        saveBtn.update({ disabled: !nameInput.value.trim() });
    }

    listen(scope, picker, "change", () => {
        selected = picker.value;
        const hit = profiles.find((p) => p.name === selected);
        if (hit) {
            nameInput.value = hit.name;
            const cfg = store.get("config");
            for (const [k, v] of Object.entries(hit.values)) {
                const c = cfg[k];
                const cur = typeof c === "boolean" ? (c ? "1" : "0") : c !== undefined && typeof c !== "object" ? String(c) : "";
                if (v === cur) store.discardDraft(k);
                else store.editDraft(k, v);
            }
            host.notify(t(lang, "tplApplied"));
        }
        render();
    });
    listen(scope, nameInput, "input", () => { saveBtn.update({ disabled: !nameInput.value.trim() }); });
    render();
    return h("div", { attrs: { class: "pb-toolbar" } }, [picker, nameInput, saveBtn.el, delBtn.el]);
}
