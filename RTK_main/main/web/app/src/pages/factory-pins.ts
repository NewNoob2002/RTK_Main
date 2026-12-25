// 工厂页的引脚覆盖卡片；写入后重新读取以设备回读为准，启动绑定脚须二次确认。
import { hasCap } from "../core/caps";
import { Lifecycle } from "../core/lifecycle";
import type { FactoryPinsReply, PinItem, PinState } from "../core/protocol";
import type { RequestResult } from "../core/request-queue";
import type { Language } from "../core/store";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { decimalInteger } from "../schema/settings";
import { button, type ButtonControl } from "../ui/components/controls";
import { badge, card, table, type BadgeState, type Tone } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";
import { deviceReady, readouts, requestMessage } from "./system";

const CAP = "factory.pins";
const MAX_GPIO = 39;

/** 契约 §2 功能编号表（持久化，只追加，不改号）。 */
export const PIN_FUNCTIONS: Readonly<Record<number, string>> = {
    1: "gnss.rx", 2: "gnss.tx", 3: "gnss.power",
    4: "cell.rx", 5: "cell.tx", 6: "cell.power",
    7: "oled.sda", 8: "oled.scl", 9: "oled.power",
    10: "can.tx", 11: "can.rx",
    12: "led", 13: "motor", 14: "beeper",
};

const PIN_ERRORS = {
    pin_flash: "pinsErrFlash",
    pin_psram: "pinsErrPsram",
    pin_input_only: "pinsErrInputOnly",
    pin_conflict: "pinsErrConflict",
    pin_strapping: "pinsErrStrapping",
    pin_unsupported: "pinsErrUnsupported",
} satisfies Record<string, MessageKey>;

const STATE_BADGES: Record<PinState, { key: MessageKey; tone: Tone; shape: BadgeState["shape"] }> = {
    none: { key: "pinsStNone", tone: "neutral", shape: "dash" },
    pending: { key: "pinsStPending", tone: "warn", shape: "diamond" },
    active: { key: "pinsStActive", tone: "primary", shape: "check" },
    disabled: { key: "pinsStDisabled", tone: "danger", shape: "square" },
    invalid: { key: "pinsStInvalid", tone: "danger", shape: "square" },
};

/** Formats a function ID to its canonical name, keeping unknown future IDs visible. */
export function pinFunctionName(f: number): string {
    return Object.prototype.hasOwnProperty.call(PIN_FUNCTIONS, f) ? PIN_FUNCTIONS[f]! : "#" + f;
}

/** Parses one GPIO input: empty means default, 0..39 is valid, anything else is invalid. */
export function parseGpioInput(text: string): number | undefined | "bad" {
    if (text === "") return undefined;
    const gpio = decimalInteger(text);
    return gpio !== undefined && gpio <= MAX_GPIO ? gpio : "bad";
}

/** Returns the effective override value for one row, omitting values equal to the board default. */
function effectiveOverride(item: PinItem, raw: string): number | undefined | "bad" {
    const parsed = parseGpioInput(raw);
    if (parsed === "bad" || parsed === undefined) return parsed;
    return parsed === item.d ? undefined : parsed;
}

/** Reads the current text shown in a row editor. */
function rowText(item: PinItem, drafts: Readonly<Record<number, string>>): string {
    return Object.prototype.hasOwnProperty.call(drafts, item.f)
        ? drafts[item.f]! : (item.v !== undefined ? String(item.v) : "");
}

/** Builds the comma-separated wire payload containing only items that differ from their defaults. */
export function buildPinsPayload(
    items: readonly PinItem[],
    drafts: Readonly<Record<number, string>>,
): { readonly ok: true; readonly pins: string; readonly dirty: boolean; readonly count: number }
    | { readonly ok: false; readonly bad: readonly number[] } {
    const ordered = items.slice().sort((left, right) => left.f - right.f);
    const entries: string[] = [];
    const bad: number[] = [];
    let dirty = false;
    for (const item of ordered) {
        const next = effectiveOverride(item, rowText(item, drafts));
        if (next === "bad") {
            bad.push(item.f);
            continue;
        }
        if (next !== item.v) dirty = true;
        if (next !== undefined) entries.push(item.f + "=" + next);
    }
    if (bad.length > 0) return { ok: false, bad };
    return { ok: true, pins: entries.join(","), dirty, count: entries.length };
}

/** Formats optional function and GPIO metadata returned by the receiver on pin errors. */
export function pinTargetText(f?: number, gpio?: number): string {
    const parts: string[] = [];
    if (f !== undefined) parts.push(pinFunctionName(f));
    if (gpio !== undefined) parts.push("GPIO" + gpio);
    return parts.join(" · ");
}

/** Explains a failed pin request with localized reason, target function/GPIO and raw error code. */
export function formatPinError(lang: Language, result: RequestResult): string {
    if (result.kind === "ok") return "";
    if (result.kind !== "error") return requestMessage(lang, result);
    const base = Object.prototype.hasOwnProperty.call(PIN_ERRORS, result.err)
        ? t(lang, PIN_ERRORS[result.err as keyof typeof PIN_ERRORS])
        : requestMessage(lang, result).replace(/\s*\([^)]*\)$/, "");
    const target = pinTargetText(result.f, result.gpio);
    const sep = lang === "zh" ? "：" : ": ";
    return (target ? base + sep + target : base) + " (" + result.err + ")";
}

type RowView = {
    readonly item: PinItem;
    readonly input: HTMLInputElement;
    readonly reset: ButtonControl;
};

/** Mounts the factory pin override card; visible only when unlocked and advertised by caps. */
export function pinsCard(ctx: PageContext) {
    const { store, scope, lang, announce } = ctx;
    let disposed = false;
    let session = store.get("hello");
    let wasVisible = false;
    let loaded = false;
    let busy: "loading" | "saving" | "clearing" | undefined;
    let reqSeq = 0;
    let data: FactoryPinsReply | undefined;
    let drafts: Record<number, string> = Object.create(null) as Record<number, string>;
    let failedFunc: number | undefined;
    let feedback: { text: string; tone: Tone } | undefined;
    let pendingStrapping: { pins: string; session: typeof session } | undefined;
    let rowScope: Lifecycle | undefined;
    let rowViews: RowView[] = [];

    const stateBadge = badge({ text: "--", tone: "neutral", shape: "dash" });
    const summary = readouts([t(lang, "pinsState"), t(lang, "pinsBoot")]);
    const listHost = h("div");
    const notice = alert({ title: "" });
    const write = button({ label: t(lang, "pinsWrite"), variant: "primary", onClick: () => { void submitDraft(); } });
    const discard = button({ label: t(lang, "pnDiscard"), onClick: () => {
        if (busy) return;
        clearTransient();
        drafts = Object.create(null) as Record<number, string>;
        syncInputs();
        render();
    } });
    const clearAll = button({ label: t(lang, "pinsClearAll"), variant: "danger", onClick: () => {
        void submitSet("", 0, "clearing");
    } });
    const refresh = button({ label: t(lang, "cfgRef"), icon: "refresh-cw", onClick: () => { void load(); } });
    const strapDialog = dialog({
        title: t(lang, "pinsStrapTitle"),
        description: t(lang, "pinsStrapHelp"),
        cancel: t(lang, "cancel"),
        confirm: t(lang, "confirm"),
        danger: true,
        onConfirm: () => {
            const pending = pendingStrapping;
            pendingStrapping = undefined;
            if (!pending || pending.session !== store.get("hello")) return;
            void submitSet(pending.pins, 1, "saving");
        },
    });
    const strapDescription = strapDialog.el.querySelector("p")!;

    const panel = card({
        title: t(lang, "pinsTitle"),
        icon: "sliders-horizontal",
        status: stateBadge.el,
        body: h("div", { attrs: { class: "page-stack" } }, [
            h("p", { text: t(lang, "pinsHelp"), attrs: { class: "muted" } }),
            summary.el,
            listHost,
            h("div", { attrs: { class: "pb-a" } }, [write.el, discard.el, clearAll.el, refresh.el]),
            notice.el,
        ]),
        memory: { store, id: "factory-pins" },
    });
    panel.el.appendChild(strapDialog.el);

    for (const component of [panel, write, discard, clearAll, refresh, strapDialog]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => {
        disposed = true;
        rowScope?.dispose();
        rowScope = undefined;
    });

    /** Clears pending confirmation and error highlight before a new edit or request. */
    function clearTransient(): void {
        failedFunc = undefined;
        feedback = undefined;
        pendingStrapping = undefined;
        strapDialog.close();
    }

    /** Reports whether the card may be shown and queried in the current session. */
    function visible(): boolean {
        return store.get("factory") && store.get("conn").state === "online" && hasCap(store.get("caps"), CAP);
    }

    /** Rebuilds the table DOM only when the device pin snapshot changes. */
    function rebuildTable(): void {
        rowScope?.dispose();
        rowScope = undefined;
        rowViews = [];
        listHost.textContent = "";
        if (!data) {
            if (busy === "loading") listHost.appendChild(h("p", { text: t(lang, "loading"), attrs: { class: "muted" } }));
            return;
        }
        if (data.items.length === 0) {
            listHost.appendChild(h("p", { text: t(lang, "pinsEmpty"), attrs: { class: "muted" } }));
            return;
        }
        const nextScope = new Lifecycle();
        rowScope = nextScope;
        const rows = data.items.map((item) => {
            const name = pinFunctionName(item.f);
            const defaultText = item.d >= 0 ? "GPIO" + item.d : "--";
            const currentNode = item.v !== undefined
                ? h("span", { text: "GPIO" + item.v, attrs: { class: "pb-ovr" } })
                : h("span", { text: t(lang, "pinsDefault"), attrs: { class: "muted" } });
            const field = h("input", {
                attrs: {
                    type: "text",
                    inputmode: "numeric",
                    maxlength: 2,
                    class: "control pin-in",
                    placeholder: item.d >= 0 ? String(item.d) : "",
                    "aria-label": name + " " + t(lang, "pinsNew"),
                },
            });
            field.autocomplete = "off";
            field.spellcheck = false;
            field.value = rowText(item, drafts);
            const reset = button({
                label: t(lang, "pinsResetOne"),
                variant: "ghost",
                onClick: () => {
                    if (busy) return;
                    clearTransient();
                    if (item.v === undefined) delete drafts[item.f];
                    else drafts[item.f] = "";
                    field.value = "";
                    render();
                },
            });
            nextScope.add(reset.destroy);
            listen(nextScope, field, "input", () => {
                clearTransient();
                const savedText = item.v !== undefined ? String(item.v) : "";
                if (field.value === savedText) delete drafts[item.f];
                else drafts[item.f] = field.value;
                render();
            });
            rowViews.push({ item, input: field, reset });
            return [
                h("span", { text: name, attrs: { class: "pb-m" } }),
                h("span", { text: defaultText, attrs: { class: "pb-m" } }),
                currentNode,
                field,
                reset.el,
            ] as const;
        });
        listHost.appendChild(table({
            label: t(lang, "pinsTitle"),
            columns: [t(lang, "pinsFn"), t(lang, "pinsDef"), t(lang, "pinsCur"), t(lang, "pinsNew"), t(lang, "pinsAct")],
            rows,
            empty: t(lang, "pinsEmpty"),
        }).el);
    }

    /** Pushes the current draft or confirmed values back into existing row inputs. */
    function syncInputs(): void {
        for (const view of rowViews) {
            const next = rowText(view.item, drafts);
            if (view.input.value !== next) view.input.value = next;
        }
    }

    /** Queries the receiver for the current pin override state and table. */
    async function load(): Promise<boolean> {
        if (busy || !deviceReady(ctx) || !visible()) return false;
        const seq = ++reqSeq;
        const activeSession = store.get("hello");
        clearTransient();
        busy = "loading";
        loaded = true;
        if (!data) rebuildTable();
        render();
        const res = await ctx.transport.requests.request({ t: "cmd", name: "factory.pins.get" });
        if (disposed || seq !== reqSeq || activeSession !== store.get("hello")) return false;
        busy = undefined;
        if (res.kind === "ok" && res.reply.t === "factory.pins") {
            data = res.reply;
            drafts = Object.create(null) as Record<number, string>;
            rebuildTable();
            render();
            return true;
        }
        const message = res.kind === "ok" ? t(lang, "sysRejected") : formatPinError(lang, res);
        feedback = { text: message, tone: res.kind === "unknown" ? "warn" : "danger" };
        if (res.kind === "error") failedFunc = res.f;
        render();
        announce(message);
        return false;
    }

    /** Submits the edited pin overrides without ever setting confirm=1 automatically. */
    async function submitDraft(): Promise<void> {
        if (!data) return;
        const plan = buildPinsPayload(data.items, drafts);
        if (!plan.ok) return;
        await submitSet(plan.pins, 0, "saving");
    }

    /** Sends factory.pins.set, handles strapping confirmation, and re-reads from the device on success. */
    async function submitSet(pins: string, confirm: 0 | 1, mode: "saving" | "clearing"): Promise<void> {
        if (busy || !deviceReady(ctx) || !visible()) return;
        const seq = ++reqSeq;
        const activeSession = store.get("hello");
        clearTransient();
        busy = mode;
        render();
        const res = await ctx.transport.requests.request({
            t: "cmd", name: "factory.pins.set", args: { pins, confirm },
        });
        if (disposed || seq !== reqSeq || activeSession !== store.get("hello")) return;
        if (res.kind === "ok") {
            drafts = Object.create(null) as Record<number, string>;
            const readback = await ctx.transport.requests.request({ t: "cmd", name: "factory.pins.get" });
            if (disposed || seq !== reqSeq || activeSession !== store.get("hello")) return;
            busy = undefined;
            if (readback.kind === "ok" && readback.reply.t === "factory.pins") {
                data = readback.reply;
                rebuildTable();
                const text = t(lang, mode === "clearing" || pins === "" ? "pinsCleared" : "pinsSaved");
                feedback = { text, tone: "primary" };
                render();
                announce(text);
                return;
            }
            const err = readback.kind === "ok" ? t(lang, "sysRejected") : formatPinError(lang, readback);
            feedback = { text: t(lang, "pinsReadbackFail") + " " + err, tone: "warn" };
            render();
            announce(feedback.text);
            return;
        }
        busy = undefined;
        const message = formatPinError(lang, res);
        feedback = { text: message, tone: res.kind === "unknown" ? "warn" : "danger" };
        if (res.kind === "error") failedFunc = res.f;
        if (res.kind === "error" && res.err === "pin_strapping" && confirm === 0) {
            pendingStrapping = { pins, session: activeSession };
            const target = pinTargetText(res.f, res.gpio);
            strapDescription.textContent = target
                ? target + (lang === "zh" ? "：" : ": ") + t(lang, "pinsStrapHelp")
                : t(lang, "pinsStrapHelp");
            render();
            strapDialog.open();
            announce(message);
            return;
        }
        render();
        announce(message);
    }

    /** Synchronizes visibility, row validation, buttons and feedback with live state. */
    function render(): void {
        const currentSession = store.get("hello");
        const shown = visible();
        if (currentSession !== session || !shown) {
            session = currentSession;
            reqSeq++;
            busy = undefined;
            pendingStrapping = undefined;
            strapDialog.close();
            if (!shown) {
                loaded = false;
                data = undefined;
                drafts = Object.create(null) as Record<number, string>;
                failedFunc = undefined;
                feedback = undefined;
                rebuildTable();
            }
        }
        panel.el.hidden = !shown;
        const becameVisible = shown && !wasVisible;
        wasVisible = shown;
        if (shown && (!loaded || becameVisible) && !busy && deviceReady(ctx)) {
            void load();
            return;
        }
        const ready = deviceReady(ctx) && shown;
        const locked = Boolean(busy) || !ready;
        if (data) {
            const spec = STATE_BADGES[data.state];
            stateBadge.update({ text: t(lang, spec.key), tone: spec.tone, shape: spec.shape });
            summary.update([t(lang, spec.key), t(lang, data.applied ? "pinsApplied" : "pinsNotApplied")]);
        } else {
            stateBadge.update({ text: "--", tone: "neutral", shape: "dash" });
            summary.update([undefined, undefined]);
        }
        const plan = data ? buildPinsPayload(data.items, drafts) : undefined;
        const badSet = new Set(plan && !plan.ok ? plan.bad : []);
        for (const view of rowViews) {
            view.input.disabled = locked;
            view.input.setAttribute("aria-invalid", String(badSet.has(view.item.f) || failedFunc === view.item.f));
            view.reset.update({ disabled: locked || view.input.value === "" });
        }
        const hasDraftKeys = Object.keys(drafts).length > 0;
        const canReapply = Boolean(data && plan?.ok && plan.count > 0 &&
            (data.state === "disabled" || data.state === "invalid"));
        const canWrite = Boolean(data && plan?.ok && (plan.dirty || canReapply));
        const hasSavedRecord = Boolean(data && (data.state !== "none" ||
            data.items.some((item) => item.v !== undefined)));
        write.update({ disabled: locked || !canWrite, loading: busy === "saving" });
        discard.update({ disabled: locked || !hasDraftKeys });
        clearAll.update({ disabled: locked || !hasSavedRecord, loading: busy === "clearing" });
        refresh.update({ disabled: locked, loading: busy === "loading" });

        if (badSet.size > 0) {
            notice.el.hidden = false;
            notice.update({ title: t(lang, "pinsRange"), tone: "danger" });
        } else if (feedback) {
            notice.el.hidden = false;
            notice.update({ title: feedback.text, tone: feedback.tone });
        } else {
            notice.el.hidden = true;
        }
    }

    for (const slice of ["hello", "conn", "caps", "factory", "op"] as const) {
        scope.add(store.subscribe(slice, render));
    }
    render();
    return panel;
}
