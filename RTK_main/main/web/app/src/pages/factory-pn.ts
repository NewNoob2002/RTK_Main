// 工厂页的产品编码（PN）卡片：整串与逐位编辑共用一份草稿，写入后以设备回读为准。
import type { RequestResult } from "../core/request-queue";
import { t } from "../i18n";
import { PN_DIGITS, PN_FIELDS, pnCode, pnPosition, pnText, withPnCode } from "../i18n/part-number";
import { validSettingValue, SETTINGS } from "../schema/settings";
import { button, input, select } from "../ui/components/controls";
import { badge, card } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";
import { deviceReady, hwVerdict, requestMessage } from "./system";

const PN = "factory.pn";
const UNKNOWN = "?";

/** Mounts the part number editor; the caller controls visibility through factory access. */
export function partNumberCard(ctx: PageContext) {
    const { store, scope, lang, announce } = ctx;
    let draft: string | undefined;
    let previous: string | undefined;
    let written: string | undefined;
    let saving = false;
    let disposed = false;
    let outcome: RequestResult | undefined;

    const confirmed = h("p", { attrs: { class: "muted pb-m" } });
    const verdict = badge({ text: "" });
    const notice = alert({ title: "" });
    const whole = input({ label: t(lang, "pnWhole"), value: "", hint: t(lang, "pnHint") });
    const wholeInput = whole.el.querySelector("input")!;
    wholeInput.autocomplete = "off";
    wholeInput.inputMode = "numeric";
    wholeInput.maxLength = PN_DIGITS;
    const digits = PN_FIELDS.map((field) => {
        return select({
            label: pnText(lang, field.label) + " · " + pnPosition(lang, field), value: "",
            hint: pnText(lang, field.hint),
            choices: [
                { value: "", label: t(lang, "pnChoose"), disabled: true },
                { value: UNKNOWN, label: t(lang, "pnUndefined"), disabled: true },
                // 数字键在对象中不按编码顺序排列，"01" 类字符串键会排到 10 之后。
                ...Object.keys(field.codes).sort().map((code) =>
                    ({ value: code, label: code + " · " + pnText(lang, field.codes[code]!) })),
            ],
            onChange: (code) => edit(withPnCode(value(), field, code)),
        });
    });
    const write = button({ label: t(lang, "pnWrite"), variant: "primary", onClick: () => { void submit(); } });
    const discard = button({ label: t(lang, "pnDiscard"), onClick: () => edit(undefined) });
    const restore = button({ label: t(lang, "pnRestore"), onClick: () => edit(previous) });
    const panel = card({ title: t(lang, "pnTitle"), icon: "cpu", status: verdict.el, body: h("div",
        { attrs: { class: "page-stack" } }, [
            confirmed, h("p", { text: t(lang, "pnHelp"), attrs: { class: "muted" } }), whole.el,
            h("div", { attrs: { class: "link-grid" } }, digits.map(({ el }) => el)),
            h("div", { attrs: { class: "pb-a" } }, [write.el, discard.el, restore.el]), notice.el,
        ]), memory: { store, id: "factory-pn" } });
    for (const component of [panel, whole, ...digits, write, discard, restore]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => { disposed = true; });

    /** Reads the confirmed PN; an oversized config frame may omit it, status still carries it. */
    function current(): string | undefined {
        if (store.get("conn").state !== "online") return undefined;
        const saved = store.get("config")[PN];
        return typeof saved === "string" ? saved : store.get("status").hw?.pn ?? "";
    }

    /** Returns the text being edited or the confirmed value. */
    function value(): string {
        return draft ?? current() ?? "";
    }

    /** Replaces the draft; undefined returns to the confirmed value. */
    function edit(next: string | undefined): void {
        outcome = undefined;
        draft = next === current() ? undefined : next;
        render();
    }

    /** Writes the draft and keeps the replaced value for a later restore. */
    async function submit(): Promise<void> {
        const before = current();
        if (saving || draft === undefined || before === undefined || !deviceReady(ctx) || !store.get("factory") ||
            !validSettingValue(SETTINGS[PN], draft)) return;
        const next = draft;
        saving = true;
        outcome = undefined;
        render();
        const reply = await ctx.transport.requests.request({ t: "set", key: PN, value: next });
        saving = false;
        outcome = reply;
        if (reply.kind === "ok") {
            previous = before;
            written = next;
        }
        if (disposed) return;
        render();
        announce(reply.kind === "ok" ? t(lang, "saved") : requestMessage(lang, reply));
    }

    /** Synchronizes the whole text, every digit group and the hardware check. */
    function render(): void {
        const saved = current();
        if (written !== undefined && saved === written) {
            if (draft === written) draft = undefined;
            written = undefined;
        }
        const text = value();
        const flags = store.get("status").hw?.flags;
        const locked = saving || !deviceReady(ctx);
        const valid = validSettingValue(SETTINGS[PN], text);
        panel.el.hidden = !store.get("factory") || saved === undefined || !store.get("caps")[PN];
        confirmed.textContent = t(lang, "pnConfirmed") + " · " + (saved || "--");
        verdict.update(hwVerdict(lang, flags));
        whole.update({ value: text, disabled: locked, error: valid ? undefined : t(lang, "pnIncomplete") });
        PN_FIELDS.forEach((field, index) => {
            const code = pnCode(text, field);
            const known = Object.prototype.hasOwnProperty.call(field.codes, code);
            // 比对结论只对应设备已保存的 PN，编辑中的草稿不显示不符。
            const mismatch = draft === undefined && flags !== undefined && (flags & field.flag) !== 0;
            digits[index]!.update({
                value: known ? code : code ? UNKNOWN : "", disabled: locked,
                error: code && !known ? t(lang, "pnUndefined") + " (" + code + ")"
                    : mismatch ? t(lang, "hwMismatch") : undefined,
            });
        });
        write.update({ disabled: locked || draft === undefined || !valid, loading: saving });
        discard.update({ disabled: locked || draft === undefined });
        restore.el.hidden = previous === undefined || previous === saved;
        restore.update({ disabled: locked });
        const message = outcome ? requestMessage(lang, outcome) : "";
        notice.el.hidden = !message;
        notice.update({ title: message, tone: outcome?.kind === "unknown" ? "warn" : "danger" });
    }

    listen(scope, wholeInput, "input", () => edit(wholeInput.value));
    for (const slice of ["config", "conn", "caps", "status", "factory", "op"] as const) {
        scope.add(store.subscribe(slice, render));
    }
    render();
    return panel;
}
