// 工厂页的硬件版本卡片与首次配置提示；写入后以设备回读为准。
import type { RequestResult } from "../core/request-queue";
import { t } from "../i18n";
import { SETTINGS, validSettingValue } from "../schema/settings";
import { button, input } from "../ui/components/controls";
import { card } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";
import { deviceReady, requestMessage } from "./system";

const HW = "factory.hw_rev";

/** Explains why the receiver started in first configuration; hidden on a normal start. */
export function setupNotice(ctx: PageContext) {
    const { store, scope, lang } = ctx;
    const notice = alert({ title: t(lang, "setupTitle") });
    const el = h("div", {}, [notice.el]);

    /** Follows the reason reported by the current session. */
    function render(): void {
        const reason = store.get("hello")?.setup;
        el.hidden = !reason;
        const cause = reason === "empty" ? "setupEmpty" : reason === "unsupported" ? "setupUnsupported"
            : reason === "malformed" ? "setupMalformed" : "setupUnreadable";
        notice.update({ title: t(lang, "setupTitle") + " " + t(lang, cause) + " " + t(lang, "setupHelp"), tone: "warn" });
    }

    scope.add(store.subscribe("hello", render));
    render();
    return { el };
}

/** Mounts the hardware version editor; an empty value restores the product default. */
export function hardwareCard(ctx: PageContext) {
    const { store, scope, lang, announce } = ctx;
    let draft: string | undefined;
    let saving = false;
    let disposed = false;
    let outcome: RequestResult | undefined;

    const confirmed = h("p", { attrs: { class: "muted pb-m" } });
    const notice = alert({ title: "" });
    const field = input({ label: t(lang, "hwRev"), value: "", hint: t(lang, "hwRevHint") });
    const fieldInput = field.el.querySelector("input")!;
    fieldInput.autocomplete = "off";
    fieldInput.spellcheck = false;
    fieldInput.maxLength = 12;
    const write = button({ label: t(lang, "hwRevWrite"), variant: "primary", onClick: () => { void submit(); } });
    const panel = card({ title: t(lang, "hwRev"), icon: "cpu", body: h("div", { attrs: { class: "page-stack" } }, [
        confirmed, field.el, h("div", { attrs: { class: "pb-a" } }, [write.el]), notice.el,
    ]), memory: { store, id: "factory-hw" } });
    for (const component of [panel, field, write]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => { disposed = true; });

    /** Reads the confirmed version; undefined while the receiver has not reported one. */
    function current(): string | undefined {
        const value = store.get("conn").state === "online" ? store.get("config")[HW] : undefined;
        return typeof value === "string" ? value : undefined;
    }

    /** Writes the draft; the following config frame confirms the stored value. */
    async function submit(): Promise<void> {
        if (saving || draft === undefined || !deviceReady(ctx) || !store.get("factory") ||
            !validSettingValue(SETTINGS[HW], draft)) return;
        saving = true;
        outcome = undefined;
        render();
        outcome = await ctx.transport.requests.request({ t: "set", key: HW, value: draft });
        saving = false;
        if (disposed) return;
        render();
        announce(outcome.kind === "ok" ? t(lang, "saved") : requestMessage(lang, outcome));
    }

    /** Synchronizes the draft with the confirmed value. */
    function render(): void {
        const saved = current();
        if (!saving && draft === saved) draft = undefined;
        const locked = saving || !deviceReady(ctx);
        const text = draft ?? saved ?? "";
        const valid = validSettingValue(SETTINGS[HW], text);
        panel.el.hidden = !store.get("factory") || !store.get("caps")[HW];
        confirmed.textContent = t(lang, "hwRevConfirmed") + " · " + (saved || t(lang, "hwRevDefault"));
        field.update({ value: text, disabled: locked, error: valid ? undefined : t(lang, "sysBadValue") });
        write.update({ disabled: locked || draft === undefined || !valid, loading: saving });
        const message = outcome ? requestMessage(lang, outcome) : "";
        notice.el.hidden = !message;
        notice.update({ title: message, tone: outcome?.kind === "unknown" ? "warn" : "danger" });
    }

    listen(scope, fieldInput, "input", () => {
        outcome = undefined;
        draft = fieldInput.value;
        render();
    });
    for (const slice of ["config", "conn", "caps", "factory", "op"] as const) {
        scope.add(store.subscribe(slice, render));
    }
    render();
    return panel;
}
