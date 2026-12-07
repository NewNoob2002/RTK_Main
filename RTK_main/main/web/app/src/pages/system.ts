// 系统信息与浏览器偏好独立于受设备会话约束的退出操作。
import type { RequestResult } from "../core/request-queue";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { button } from "../ui/components/controls";
import { card } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { h } from "../ui/dom";
import { languagePicker, themePicker } from "../ui/preferences";
import type { PageContext } from "./context";
import { OVERVIEW_CARDS } from "./overview";

/** Builds an in-place readout with labels and safe text values. */
export interface Readout {
    el: HTMLElement;
    update(items: readonly (string | null | undefined)[]): void;
}
export function readouts(labels: readonly string[]): Readout {
    const values = labels.map(() => h("dd"));
    return {
        el: h("dl", { attrs: { class: "readouts" } }, labels.map((label, index) =>
            h("div", {}, [h("dt", { text: label }), values[index]]))),
        /** Displays missing device fields as unavailable. */
        update(items: readonly (string | null | undefined)[]): void {
            values.forEach((value, index) => { value.textContent = items[index] || "--"; });
        },
    };
}

const WS_ERRORS = {
    bad_value: "sysBadValue", sn_readback: "facReadback", locked: "facLockedHelp", busy: "fwBusy", unsupported: "notSupported",
    timeout: "fwTimeout", disconnected: "offline", queue_full: "fwBusy",
} satisfies Record<string, MessageKey>;

/** Explains known, rejected and uncertain request results without replaying a command. */
export function requestMessage(lang: PageContext["lang"], result: RequestResult): string {
    if (result.kind === "ok") return "";
    if (result.kind === "unknown") return t(lang, "sysUnknown");
    if (!("err" in result)) return t(lang, "notRun");
    const key = Object.prototype.hasOwnProperty.call(WS_ERRORS, result.err)
        ? WS_ERRORS[result.err as keyof typeof WS_ERRORS] : "sysRejected";
    return t(lang, key) + " (" + result.err + ")";
}

/** Locks dangerous submissions to the current connected and idle session. */
export function deviceReady(ctx: PageContext): boolean {
    return ctx.store.get("conn").state === "online" && ctx.store.get("op") === "idle";
}

/** Mounts device information, display preferences and maintenance. */
export function system(ctx: PageContext) {
    const { lang, scope, store, announce } = ctx;
    const data = readouts([t(lang, "board"), t(lang, "firmware"), t(lang, "serial"), t(lang, "sysBluetooth"), t(lang, "sysConsole")]);
    const theme = themePicker(store, lang);
    const language = languagePicker(store, lang);
    const layoutResult = h("p", { attrs: { class: "muted", hidden: true } });
    const reset = button({ label: t(lang, "resetCards"), icon: "refresh-cw", onClick: () => {
        for (const id of [...OVERVIEW_CARDS, "system-device", "system-preferences", "system-maintenance",
            "firmware-info", "firmware-update", "factory-access", "factory-maintenance",
            "g-rx", "g-rt", "g-cn", "g-cu", "o-gt", "o-ct", "o-rt", "n-wf", "n-un", "n-st", "n-fg",
            "t-fg", "t-st", "b-wl", "b-pr", "d-rn", "d-fe", "d-hp", "d-tk"]) {
            store.setCard(id);
        }
        layoutResult.textContent = t(lang, "cardsReset");
        layoutResult.hidden = false;
        announce(layoutResult.textContent);
    } });
    const result = alert({ title: "", tone: "danger" });
    result.el.hidden = true;
    let submitting = false;
    let disposed = false;
    let session = store.get("hello");

    /** Sends the exit command once, after rechecking the session at confirmation. */
    async function exit(): Promise<void> {
        if (submitting || !deviceReady(ctx) || session !== store.get("hello")) return;
        submitting = true;
        result.el.hidden = true;
        action.update({ loading: true });
        const reply = await ctx.transport.requests.request({ t: "cmd", name: "exit" });
        if (disposed) return;
        submitting = false;
        action.update({});
        const message = requestMessage(lang, reply);
        result.update({ title: message, tone: reply.kind === "unknown" ? "warn" : "danger" });
        result.el.hidden = !message;
        if (message) announce(message);
    }

    const confirmation = dialog({ title: t(lang, "sysExit"), description: t(lang, "sysExitHelp"),
        cancel: t(lang, "cancel"), confirm: t(lang, "confirm"), onConfirm: () => { void exit(); } });
    const action = button({ label: t(lang, "sysExit"), icon: "bluetooth", onClick: () => {
        session = store.get("hello");
        confirmation.open();
    } });
    const controls = h("fieldset", { attrs: { class: "device-controls" } }, [action.el]);
    const panels = [
        card({ title: t(lang, "device"), icon: "cpu", body: data.el, memory: { store, id: "system-device" } }),
        card({ title: t(lang, "preferences"), icon: "sliders-horizontal", body: h("div", { attrs: { class: "preferences" } },
            [theme.el, language.el, reset.el, layoutResult]), memory: { store, id: "system-preferences" } }),
        card({ title: t(lang, "maintenance"), icon: "shield-check", body: h("div", { attrs: { class: "page-stack" } }, [
            h("div", { attrs: { class: "pb-a" } }, [
                h("a", { text: t(lang, "factory"), attrs: { class: "button maintenance-link", href: "#/system/factory" } }),
                controls,
            ]),
            result.el,
        ]), memory: { store, id: "system-maintenance" } }),
    ];
    for (const component of [...panels, theme, language, reset, confirmation, action]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => { disposed = true; });

    /** Updates device fields and cancels a dialog when its session is unavailable. */
    function render(): void {
        const hello = store.get("hello");
        const serial = store.get("conn").state === "online" ? store.get("config")["factory.sn"] : undefined;
        data.update([hello?.board, hello?.fw, typeof serial === "string" ? serial : undefined, hello?.bt_name, hello?.console]);
        if (!deviceReady(ctx) || hello !== session) confirmation.close();
    }
    scope.add(store.subscribe("ui", (ui) => theme.update({ value: ui.theme })));
    for (const slice of ["hello", "config", "conn", "op"] as const) scope.add(store.subscribe(slice, render));
    render();
    return {
        el: h("div", { attrs: { class: "page-stack" } }, [
            h("div", { attrs: { class: "pb-two" } }, [panels[0]!.el, panels[1]!.el]),
            panels[2]!.el,
            confirmation.el,
        ]),
        controls,
    };
}
