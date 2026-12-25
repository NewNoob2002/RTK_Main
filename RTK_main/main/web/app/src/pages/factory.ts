// 工厂授权来自设备会话，口令只在当前请求生命周期内使用。
import { settingError } from "../core/caps";
import type { Request } from "../core/protocol";
import type { RequestResult } from "../core/request-queue";
import { t } from "../i18n";
import { SETTINGS } from "../schema/settings";
import { button, input } from "../ui/components/controls";
import { badge, card, saveState } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";
import { hardwareCard, setupNotice } from "./factory-hw";
import { pinsCard } from "./factory-pins";
import { partNumberCard } from "./factory-pn";
import { deviceReady, requestMessage } from "./system";

const SN = "factory.sn";
const snDomain = SETTINGS[SN].domain;

/** Mounts session authorization, the serial draft and the guarded factory reset. */
export function factory(ctx: PageContext) {
    const { store, scope, lang, announce } = ctx;
    let disposed = false;
    let active: Request["t"] | undefined;
    const outcomes: Partial<Record<Request["t"], RequestResult>> = {};
    let written: string | undefined;
    let session = store.get("hello");
    const access = badge({ text: "" });
    const unlockNotice = alert({ title: "" });
    const serialNotice = alert({ title: "" });
    const resetNotice = alert({ title: "" });
    const saved = saveState({ lang, kind: "unsaved" });
    const confirmed = h("p", { attrs: { class: "muted pb-m" } });
    const changed = h("p", { text: t(lang, "facChanged"), attrs: { class: "muted" } });
    const unavailable = h("p", { text: t(lang, "notSupported"), attrs: { class: "muted" } });

    const token = input({ label: t(lang, "facToken"), value: "", type: "password" });
    const serial = input({ label: t(lang, "serial"), value: "", hint: snDomain.kind === "text"
        ? snDomain.min + "–" + snDomain.max + " · " + t(lang, "facSerialHint") : undefined });
    const tokenInput = token.el.querySelector("input")!;
    const serialInput = serial.el.querySelector("input")!;
    tokenInput.autocomplete = "off";
    serialInput.autocomplete = "off";
    serialInput.spellcheck = false;
    const unlock = button({ label: t(lang, "facUnlock"), variant: "primary",
        onClick: () => { void submit({ t: "unlock", token: tokenInput.value }); } });
    const write = button({ label: t(lang, "facWrite"), variant: "primary",
        onClick: () => { void submit({ t: "set", key: SN, value: serialInput.value }); } });
    const confirmation = dialog({ title: t(lang, "facReset"), description: t(lang, "facResetHelp"),
        cancel: t(lang, "cancel"), confirm: t(lang, "confirm"), danger: true, onConfirm: () => {
            if (session === store.get("hello")) void submit({ t: "cmd", name: "freset" });
        } });
    const reset = button({ label: t(lang, "facReset"), variant: "danger",
        onClick: () => { session = store.get("hello"); confirmation.open(); } });

    const accessFields = h("fieldset", { attrs: { class: "fieldset-reset page-stack" } }, [
        token.el, h("div", { attrs: { class: "pb-a" } }, [unlock.el]),
    ]);
    const serialFields = h("div", { attrs: { class: "page-stack" } }, [
        serial.el, h("div", { attrs: { class: "pb-a" } }, [write.el]),
    ]);
    const accessActive = h("p", { text: t(lang, "facActiveHelp"), attrs: { class: "muted" } });
    const controls = h("fieldset", { attrs: { class: "device-controls page-stack" } }, [
        confirmed, serialFields, unavailable, changed, saved.el, serialNotice.el,
        h("div", { attrs: { class: "pb-a" } }, [reset.el]), resetNotice.el,
    ]);
    const panels = [
        card({ title: t(lang, "facAccess"), status: access.el, icon: "shield-check", body: h("div",
            { attrs: { class: "page-stack" } }, [accessFields, accessActive, unlockNotice.el]), memory: { store, id: "factory-access" } }),
        card({ title: t(lang, "maintenance"), icon: "wrench", body: controls,
            memory: { store, id: "factory-maintenance" } }),
    ];
    for (const component of [...panels, token, serial, unlock, write, reset, confirmation]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => { disposed = true; tokenInput.value = ""; });

    /** Reports the actual confirmed value, independent of draft and pending text. */
    function currentSerial(): string | undefined {
        const value = store.get("conn").state === "online" ? store.get("config")[SN] : undefined;
        return typeof value === "string" ? value : undefined;
    }

    /** Applies only an acknowledged serial write confirmed by a device snapshot. */
    function confirmSerial(): void {
        if (written === undefined) return;
        const current = currentSerial();
        if (current === written) {
            written = undefined;
            if (store.get("drafts")[SN]?.value === current) store.discardDraft(SN);
        } else if (current !== undefined && !store.get("pending")[SN]) {
            written = undefined;
            outcomes.set = { kind: "error", err: "sn_readback" };
        }
    }

    /** Sends one action and leaves authentication decisions to the receiver. */
    async function submit(request: Request): Promise<void> {
        if (active || !deviceReady(ctx) || (request.t !== "unlock" && !store.get("factory"))) return;
        if (request.t === "unlock" && !request.token) return;
        if (request.t === "set" && (request.value === currentSerial() ||
            settingError(store.get("caps"), undefined, SN, request.value))) return;
        const submittedTo = store.get("hello");
        active = request.t;
        delete outcomes[request.t];
        if (request.t === "cmd" && outcomes.set?.kind === "ok") delete outcomes.set;
        if (request.t === "unlock") tokenInput.value = "";
        render();
        const reply = await ctx.transport.requests.request(request);
        active = undefined;
        outcomes[request.t] = reply;
        if (reply.kind === "ok" && request.t === "set" && submittedTo === store.get("hello")) {
            written = request.value;
            confirmSerial();
        }
        if (disposed) return;
        render();
        if (reply.kind !== "ok") announce(requestMessage(lang, reply));
        else if (request.t === "unlock") announce(t(lang, "facUnlocked"));
    }

    /** Synchronizes visibility, draft validation and save feedback. */
    function render(): void {
        const authorized = store.get("factory") && store.get("conn").state === "online";
        const ready = deviceReady(ctx);
        const cap = store.get("caps")[SN];
        const supported = Boolean(cap);
        const draft = store.get("drafts")[SN];
        const current = currentSerial();
        const value = draft && !draft.invalidated ? draft.value : current ?? "";
        const error = settingError(store.get("caps"), undefined, SN, value);
        const sent = store.get("pending")[SN]?.value;
        const pending = sent !== undefined && sent !== current;
        const dirty = draft && value !== current;
        access.update({ text: t(lang, authorized ? "facUnlocked" : "facLocked"), tone: authorized ? "warn" : "neutral" });
        accessFields.hidden = authorized;
        accessFields.disabled = !ready;
        accessActive.hidden = !authorized;
        panels[1]!.el.hidden = !authorized;
        if (authorized || !ready || session !== store.get("hello")) tokenInput.value = "";
        if (!authorized || !ready || session !== store.get("hello")) confirmation.close();
        session = store.get("hello");
        unlock.update({ disabled: !tokenInput.value || Boolean(active), loading: active === "unlock" });
        token.update({ value: tokenInput.value, disabled: active === "unlock" });
        serialFields.hidden = !supported;
        unavailable.hidden = supported;
        confirmed.textContent = t(lang, "facConfirmed") + " · " + (current || "--");
        changed.hidden = !draft || (!draft.invalidated && (!dirty || !draft.deviceChanged));
        serial.update({ value, pending: pending || active === "set", error: dirty && error ? t(lang, "sysBadValue") : undefined });
        write.update({ disabled: Boolean(error || active || pending) || value === current, loading: active === "set" });
        reset.update({ disabled: Boolean(active) || pending, loading: active === "cmd" });
        renderOutcome(unlockNotice, outcomes.unlock);
        const message = renderOutcome(serialNotice, outcomes.set);
        renderOutcome(resetNotice, outcomes.cmd);
        saved.el.hidden = !dirty && active !== "set" && !pending && !outcomes.set;
        saved.update({ lang, kind: active === "set" || pending ? "saving" :
            outcomes.set?.kind === "unknown" ? "partial" : message ? "saveFailed" :
                outcomes.set?.kind === "ok" && !dirty ? "saved" : "unsaved", failedUnknown: message ? [message] : undefined });
        if (outcomes.set?.kind === "unknown") serialNotice.el.hidden = true;
    }

    /** Presents the outcome beside its originating action. */
    function renderOutcome(notice: ReturnType<typeof alert>, outcome?: RequestResult): string {
        const message = outcome ? requestMessage(lang, outcome) : "";
        notice.el.hidden = !message;
        notice.update({ title: message, tone: outcome?.kind === "unknown" ? "warn" : "danger" });
        return message;
    }

    listen(scope, tokenInput, "input", render);
    listen(scope, tokenInput, "keydown", (event) => {
        if (event instanceof KeyboardEvent && event.key === "Enter") unlock.el.click();
    });
    listen(scope, serialInput, "input", () => {
        delete outcomes.set;
        written = undefined;
        if (serialInput.value !== currentSerial()) store.editDraft(SN, serialInput.value);
        else store.discardDraft(SN);
        render();
    });
    scope.add(store.subscribe("config", () => { confirmSerial(); render(); }));
    scope.add(store.subscribe("conn", (conn) => {
        if (conn.state !== "online") written = undefined;
        render();
    }));
    for (const slice of ["caps", "drafts", "pending", "op", "factory"] as const) {
        scope.add(store.subscribe(slice, render));
    }
    render();
    return { el: h("div", { attrs: { class: "page-stack" } },
        [setupNotice(ctx).el, panels[0]!.el, partNumberCard(ctx).el, hardwareCard(ctx).el, pinsCard(ctx).el, panels[1]!.el, confirmation.el]), controls };
}
