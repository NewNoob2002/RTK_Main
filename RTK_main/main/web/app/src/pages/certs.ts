// 证书页：三个目标各自独立，HTTP 操作不占用 WS 队列但受在线与独占状态约束。
import {
    CA_TARGETS, sha256Hex, type CaAccepted, type CaInfo, type CaState, type CaTarget, type HttpResult,
} from "../core/http";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { button, type ButtonControl } from "../ui/components/controls";
import { badge, card, type BadgeControl } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import { deviceReady, readouts, type Readout } from "./system";

const CA_MAX = 4096;
const PEM_BEGIN = "-----BEGIN CERTIFICATE-----";
const TARGET_LABEL = {
    mqtt: "caMqtt", ntrip: "caNtrip", http: "caHttp",
} satisfies Record<CaTarget, MessageKey>;
const STATE_LABEL = {
    none: "caNone", valid: "caValid", expired: "caExpired", time_unknown: "caTimeUnknown",
} satisfies Record<CaState, MessageKey>;
const CA_ERRORS = {
    busy: "caBusy", size: "caSizeError", digest: "caDigest", not_pem: "caNotPem",
    not_ca: "caNotCa", expired: "caExpiredError", storage: "caStorage", target: "caTargetError",
    not_found: "caNotFound", timeout: "fwTimeout", disconnected: "fwDisconnected",
    http_error: "caHttpError", bad_json: "caBadReply", aborted: "fwAborted",
} satisfies Record<string, MessageKey>;

interface SlotState {
    info?: CaInfo;
    loading: boolean;
    error: string;
    chosen?: { blob: Blob; sha: string; name: string; size: number };
    localError?: MessageKey;
}
interface Slot {
    el: HTMLElement;
    picker: HTMLInputElement;
    fields: Readout;
    hash: HTMLElement;
    hashRow: HTMLElement;
    note: HTMLElement;
    status: BadgeControl;
    upload: ButtonControl;
    remove: ButtonControl;
    destroy?: () => void;
}

/** Mounts the per-target CA cards, local PEM preflight and confirmed deletion. */
export function certs(ctx: PageContext): ShellPage {
    const { lang, scope, store, http, announce } = ctx;
    const state: Record<CaTarget, SlotState> = {
        mqtt: { loading: false, error: "" },
        ntrip: { loading: false, error: "" },
        http: { loading: false, error: "" },
    };
    const readers: Partial<Record<CaTarget, FileReader>> = {};
    let pending: CaTarget | undefined;
    let deleting: CaTarget | undefined;
    let disposed = false;
    let busy = false;
    let refreshAgain = false;
    const waiters: (() => void)[] = [];

    const result = alert({ title: "", tone: "info" });
    result.el.hidden = true;
    const locked = alert({ title: t(lang, "offline"), description: t(lang, "caIntro"), tone: "warn" });
    const warning = h("p", { text: t(lang, "caIntro"), attrs: { class: "muted" } });
    const deleteDialog = dialog({ title: t(lang, "caDeleteTitle"), description: t(lang, "caDeleteHelp"),
        cancel: t(lang, "cancel"), confirm: t(lang, "caDelete"), danger: true,
        onConfirm: () => { void remove(); } });

    const slots: Record<CaTarget, Slot> = {
        mqtt: buildSlot("mqtt"), ntrip: buildSlot("ntrip"), http: buildSlot("http"),
    };
    const cleanups: (() => void)[] = [];
    if (deleteDialog.destroy) cleanups.push(deleteDialog.destroy);
    for (const target of CA_TARGETS) {
        const slot = slots[target];
        if (slot.destroy) cleanups.push(slot.destroy);
        cleanups.push(slot.upload.destroy, slot.remove.destroy);
    }
    for (const cleanup of cleanups) scope.add(cleanup);
    scope.add(() => {
        disposed = true;
        for (const reader of Object.values(readers)) reader?.abort();
    });
    for (const slice of ["conn", "op"] as const) scope.add(store.subscribe(slice, () => {
        if (deviceReady(ctx)) void refreshAll();
        render();
    }));
    scope.add(store.subscribe("hello", () => {
        for (const target of CA_TARGETS) {
            state[target] = { loading: false, error: "" };
            slots[target].picker.value = "";
        }
        if (deviceReady(ctx)) void refreshAll();
        render();
    }));
    for (const target of CA_TARGETS) {
        listen(scope, slots[target].picker, "change", () => select(target));
    }

    /** Builds one target card and keeps its actions local so the shell cannot lock them. */
    function buildSlot(target: CaTarget): Slot {
        const fields = readouts([t(lang, "caCn"), t(lang, "caNotAfter"), t(lang, "caSize")]);
        const hash = h("code", { attrs: { class: "cert-sha" } });
        const copy = button({ label: t(lang, "caCopy"), variant: "ghost",
            onClick: () => copyHash(hash) });
        const hashRow = h("div", { attrs: { class: "cert-hash" } },
            [h("span", { text: t(lang, "caSha") }), hash, copy.el]);
        const picker = h("input", { attrs: {
            type: "file", accept: ".pem,.crt,.cer", class: "control", "aria-label": t(lang, "caChoose"),
        } });
        const note = h("p", { attrs: { class: "muted" } });
        const status = badge({ text: t(lang, "loading") });
        const upload = button({ label: t(lang, "caUpload"), variant: "primary", icon: "upload",
            onClick: () => { void uploadCa(target); } });
        const removeButton = button({ label: t(lang, "caDelete"), variant: "danger",
            onClick: () => confirmDelete(target) });
        const body = h("div", { attrs: { class: "page-stack" } }, [
            fields.el, hashRow, h("label", { attrs: { class: "field" } },
                [t(lang, "caChoose"), picker]), note,
            target === "mqtt" && h("p", { text: t(lang, "caDeleteMqtt"), attrs: { class: "muted" } }),
            h("div", { attrs: { class: "pb-a" } }, [upload.el, removeButton.el]),
        ]);
        const panel = card({ title: t(lang, TARGET_LABEL[target]), icon: "shield-check",
            status: status.el, body, memory: { store, id: "ca-" + target } });
        scope.add(copy.destroy);
        return { el: panel.el, picker, fields, hash, hashRow, note, status, upload,
            remove: removeButton, destroy: panel.destroy };
    }

    /** Explains a device rejection while retaining its error name and numeric code. */
    function explain(error: Extract<HttpResult<unknown>, { kind: "error" }>): string {
        const named = Object.prototype.hasOwnProperty.call(CA_ERRORS, error.err)
            ? CA_ERRORS[error.err as keyof typeof CA_ERRORS] : undefined;
        const base = named ? t(lang, named) : error.err;
        if (error.code !== undefined) return base + " (" + error.err + " · " + error.code + ")";
        return error.status ? base + " (HTTP " + error.status + ")" : base + " (" + error.err + ")";
    }

    /** Copies the visible digest after the device reports one. */
    function copyHash(node: HTMLElement): void {
        const value = node.textContent ?? "";
        if (!value) return;
        if (!navigator.clipboard) {
            legacyCopy(value);
            return;
        }
        void navigator.clipboard.writeText(value).then(
            () => announce(t(lang, "caCopied")), () => legacyCopy(value));
    }

    /** Copies through a temporary textarea when the Clipboard API is unavailable. */
    function legacyCopy(value: string): void {
        const area = h("textarea", { attrs: { class: "visually-hidden", readonly: "", tabindex: "-1" } });
        area.value = value;
        document.body.appendChild(area);
        area.select();
        const copied = typeof document.execCommand === "function" && document.execCommand("copy");
        area.remove();
        if (copied) announce(t(lang, "caCopied"));
    }

    /** Reads only the summary when the device reports an installed or stale CA. */
    function renderSlot(target: CaTarget): void {
        const slot = slots[target];
        const current = state[target];
        const info = current.info;
        const ready = deviceReady(ctx);
        const tone = !info || info.state === "none" ? "neutral" : info.state === "valid" ? "primary" :
            info.state === "expired" ? "danger" : "warn";
        slot.status.update({
            text: current.loading ? t(lang, "loading") : info ? t(lang, STATE_LABEL[info.state]) :
                current.error ? t(lang, "unavailable") : t(lang, "loading"),
            tone,
        });
        slot.fields.update([info?.cn, info?.notAfter, info?.size === undefined ? undefined :
            info.size >= 1024 ? (info.size / 1024).toFixed(1) + " KB" : info.size + " B"]);
        slot.hash.textContent = info?.sha256 ?? "";
        slot.hashRow.hidden = !info?.sha256;
        slot.note.textContent = current.localError ? t(lang, current.localError) :
            current.chosen ? current.chosen.name + " · " + (current.chosen.size >= 1024
                ? (current.chosen.size / 1024).toFixed(1) + " KB" : current.chosen.size + " B") +
                " · " + t(lang, "caFileReady") : current.error;
        slot.note.dataset.tone = current.localError || current.error ? "danger" : "neutral";
        slot.picker.disabled = !ready || pending !== undefined;
        slot.upload.update({ disabled: !ready || pending !== undefined || !current.chosen,
            pending: pending === target });
        slot.remove.update({ disabled: !ready || pending !== undefined || !info || info.state === "none" });
    }

    /** Updates every card after a connection, operation or request change. */
    function render(): void {
        locked.el.hidden = deviceReady(ctx);
        for (const target of CA_TARGETS) renderSlot(target);
    }

    /**
     * Runs one CA HTTP workflow at a time so reads, uploads and deletes never overlap on the
     * device's 3-socket HTTP server, then triggers at most one coalesced refresh pass afterwards.
     */
    function runExclusive(task: () => Promise<void>): Promise<void> {
        const execute = async (): Promise<void> => {
            try {
                await task();
            } finally {
                const next = waiters.shift();
                if (next) {
                    next();
                } else {
                    busy = false;
                    if (refreshAgain) {
                        refreshAgain = false;
                        if (!disposed && deviceReady(ctx)) void refreshAll();
                    }
                }
            }
        };
        if (!busy) {
            busy = true;
            return execute();
        }
        return new Promise<void>((resolve) => {
            waiters.push(() => { void execute().then(resolve); });
        });
    }

    /** Reads one target without exposing the stored PEM. */
    async function load(target: CaTarget): Promise<void> {
        const current = state[target];
        if (!deviceReady(ctx)) return;
        current.loading = true;
        renderSlot(target);
        let response: HttpResult<CaInfo>;
        try {
            response = await http.getCaInfo(target);
        } catch {
            response = { kind: "error", err: "disconnected" };
        } finally {
            current.loading = false;
        }
        if (disposed) return;
        if (response.kind === "ok") {
            current.info = response.value;
            current.error = "";
        } else {
            current.info = undefined;
            current.error = explain(response);
        }
        renderSlot(target);
    }

    /**
     * Refreshes the three targets strictly one after another. Overlapping triggers (connection +
     * operation + hello events) and triggers during an active upload/delete coalesce into a single
     * follow-up pass instead of stacking or overlapping requests.
     */
    async function refreshAll(): Promise<void> {
        if (busy || pending !== undefined) {
            refreshAgain = true;
            return;
        }
        await runExclusive(async () => {
            for (const target of CA_TARGETS) {
                if (disposed || !deviceReady(ctx)) break;
                if (pending !== undefined || waiters.length > 0) {
                    refreshAgain = true;
                    break;
                }
                await load(target);
            }
        });
    }

    /** Checks size and the PEM armor before any bytes leave the browser. */
    function select(target: CaTarget): void {
        const slot = slots[target];
        const current = state[target];
        readers[target]?.abort();
        current.chosen = undefined;
        current.localError = undefined;
        const file = slot.picker.files?.[0];
        if (!file) {
            renderSlot(target);
            return;
        }
        if (file.size === 0) {
            current.localError = "caLocalEmpty";
            renderSlot(target);
            return;
        }
        if (file.size > CA_MAX) {
            current.localError = "caLocalLarge";
            renderSlot(target);
            return;
        }
        const reader = new FileReader();
        readers[target] = reader;
        reader.onloadend = () => {
            if (disposed || readers[target] !== reader) return;
            delete readers[target];
            const buffer = reader.result;
            if (!(buffer instanceof ArrayBuffer)) {
                current.localError = "caReadError";
                renderSlot(target);
                return;
            }
            const bytes = new Uint8Array(buffer);
            if (new TextDecoder().decode(bytes).indexOf(PEM_BEGIN) < 0) {
                current.localError = "caLocalPem";
                renderSlot(target);
                return;
            }
            current.chosen = {
                blob: new Blob([bytes]), sha: sha256Hex(bytes), name: file.name, size: file.size,
            };
            renderSlot(target);
        };
        reader.readAsArrayBuffer(file);
    }

    /** Uploads the selected PEM once; the digest lets the receiver reject mismatches. */
    async function uploadCa(target: CaTarget): Promise<void> {
        const slot = slots[target];
        const current = state[target];
        const chosen = current.chosen;
        if (!chosen || pending !== undefined || !deviceReady(ctx)) return;
        pending = target;
        current.localError = undefined;
        render();
        await runExclusive(async () => {
            try {
                if (disposed || !deviceReady(ctx) || state[target].chosen !== chosen) return;
                let response: HttpResult<CaAccepted>;
                try {
                    response = await http.uploadCa(target, chosen.blob, chosen.sha);
                } catch {
                    response = { kind: "error", err: "disconnected" };
                }
                if (disposed) return;
                if (response.kind === "ok") {
                    current.chosen = undefined;
                    slot.picker.value = "";
                    result.update({ title: t(lang, "caUploaded") + " · " + t(lang, TARGET_LABEL[target]), tone: "primary" });
                    result.el.hidden = false;
                    announce(t(lang, "caUploaded"));
                    await load(target);
                } else {
                    result.update({ title: explain(response), tone: "danger" });
                    result.el.hidden = false;
                }
            } finally {
                pending = undefined;
                if (!disposed) render();
            }
        });
    }

    /** Opens the single confirmation dialog for the requested target. */
    function confirmDelete(target: CaTarget): void {
        if (pending !== undefined || !deviceReady(ctx)) return;
        deleting = target;
        deleteDialog.open();
    }

    /** Deletes only the confirmed target after rechecking the live session. */
    async function remove(): Promise<void> {
        const target = deleting;
        deleting = undefined;
        if (!target || pending !== undefined || !deviceReady(ctx)) return;
        const session = store.get("hello");
        pending = target;
        render();
        await runExclusive(async () => {
            try {
                if (disposed || !deviceReady(ctx) || store.get("hello") !== session) return;
                let response: HttpResult<CaAccepted>;
                try {
                    response = await http.deleteCa(target);
                } catch {
                    response = { kind: "error", err: "disconnected" };
                }
                if (disposed) return;
                if (response.kind === "ok") {
                    state[target].info = { target, state: "none" };
                    result.update({ title: t(lang, "caDeleted") + " · " + t(lang, TARGET_LABEL[target]), tone: "primary" });
                    result.el.hidden = false;
                    announce(t(lang, "caDeleted"));
                } else {
                    result.update({ title: explain(response), tone: "danger" });
                    result.el.hidden = false;
                }
            } finally {
                pending = undefined;
                if (!disposed) render();
            }
        });
    }

    render();
    if (deviceReady(ctx)) void refreshAll();
    return {
        el: h("div", { attrs: { class: "page-stack" } },
            [warning, locked.el, result.el, ...CA_TARGETS.map((target) => slots[target].el), deleteDialog.el]),
        local: true,
    };
}
