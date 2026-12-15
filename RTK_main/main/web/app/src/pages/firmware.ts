// OTA 页面校验文件和确认上下文。HTTP 操作所有权由应用级服务持有。
import type { OtaInfo } from "../core/http";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { bootConfirmed, bootTarget, checkImage, firmwareOperation } from "../services/firmware-service";
import { OTA_HEADER_BYTES } from "../services/ota-header";
import { button } from "../ui/components/controls";
import { badge, card, errorState, loadingState, progress } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";
import { deviceReady, readouts } from "./system";

const CONFIRM_MS = 3000;
const OTA_ERRORS = {
    busy: "fwBusy", state: "fwStateError", length: "fwLength", too_large: "fwLarge",
    bad_image: "fwBadFile", validate: "fwValidate", timeout: "fwTimeout", aborted: "fwAborted",
    flash: "fwFlash", no_valid_other: "fwNoOther", disconnected: "fwDisconnected",
} as const;
const IMAGE_STATES = {
    valid: "fwValid", pending_verify: "fwPending",
} as const;

/** Adds a localized explanation while displaying the original device code. */
function decodeLabel(lang: PageContext["lang"], labels: Readonly<Record<string, MessageKey>>,
    code?: string): string | undefined {
    if (!code) return undefined;
    const key = Object.prototype.hasOwnProperty.call(labels, code) ? labels[code] : undefined;
    return key ? t(lang, key) + " (" + code + ")" : code;
}

/** Formats the reported byte count using the same thresholds as V1. */
function size(bytes: number): string {
    if (bytes >= 1048576) return (bytes / 1048576).toFixed(2) + " MB";
    return bytes >= 1024 ? (bytes / 1024).toFixed(1) + " KB" : bytes + " B";
}

/** Appends the git revision and ELF build id so slots with the same version stay distinguishable. */
function withBuild(version?: string, git?: string, build?: string): string | undefined {
    if (!version) return version;
    const ids = [git, build].filter((id): id is string => Boolean(id));
    return ids.length ? version + " (" + ids.join(" · ") + ")" : version;
}

/** Mounts firmware information, local preflight and the exclusive OTA controls. */
export function firmware(ctx: PageContext) {
    const { lang, scope, store, http, announce, transport } = ctx;
    const op = firmwareOperation(store, http, transport);
    let priorBoot = bootTarget();
    let info: OtaInfo | undefined;
    let readingInfo = false;
    let loadError = "";
    let disposed = false;
    let reader: FileReader | undefined;
    let awaiting: { session: ReturnType<typeof store.get<"hello">>; expires: number } | undefined;
    let confirmTimer: number | undefined;
    let selected: { file: File; version: string } | undefined;
    let localState: MessageKey = "fwIdle";
    let localError: MessageKey | undefined;
    let showFlight = true;
    let lastFlight = op.state;
    let retryTimer: number | undefined;
    let refreshAgain = false;

    const fields = readouts([t(lang, "fwRunning"), t(lang, "fwPartition"), t(lang, "fwImageState"),
        t(lang, "fwOther"), t(lang, "fwMax")]);
    const loading = loadingState({ lang, description: t(lang, "fwInfo") });
    const unavailable = h("p", { text: t(lang, "unavailable"), attrs: { class: "muted" } });
    const errors = errorState({ lang, description: "", retry: () => { void refreshInfo(); } });
    const refresh = button({ label: t(lang, "retry"), onClick: () => { void refreshInfo(); } });
    const loadCode = errors.el.querySelector("p")!;
    const status = badge({ text: "" });
    const picker = h("input", { attrs: { type: "file", accept: ".bin", class: "control" } });
    const fileLabel = h("label", { attrs: { class: "field" } }, [t(lang, "fwFile"), picker]);
    const fileSummary = h("p", { attrs: { class: "muted" } });
    const warning = alert({ title: t(lang, "fwSame"), tone: "warn" });
    const result = alert({ title: "" });
    const meter = progress({ text: "" });
    const upload = button({ label: t(lang, "fwUpload"), variant: "primary", icon: "upload",
        onClick: () => arm(uploadDialog.open) });
    const rollback = button({ label: t(lang, "fwRollback"), variant: "danger",
        onClick: () => arm(rollbackDialog.open) });
    const uploadDialog = dialog({ title: t(lang, "fwUpload"), description: t(lang, "fwUploadHelp"),
        cancel: t(lang, "cancel"), confirm: t(lang, "confirm"), onConfirm: () => start(true) });
    const rollbackDialog = dialog({ title: t(lang, "fwRollback"), description: t(lang, "fwRollbackHelp"),
        cancel: t(lang, "cancel"), confirm: t(lang, "confirm"), danger: true, onConfirm: () => start(false) });
    const actionRow = h("div", { attrs: { class: "pb-a" } }, [upload.el, rollback.el]);
    const controls = h("fieldset", { attrs: { class: "device-controls page-stack" } }, [fileLabel, actionRow]);
    const panels = [
        card({ title: t(lang, "fwInfo"), icon: "cpu", actions: refresh.el,
            body: h("div", {}, [loading.el, errors.el, unavailable, fields.el]),
            memory: { store, id: "firmware-info" } }),
        card({ title: t(lang, "fwUpdate"), icon: "download", status: status.el,
            body: h("div", { attrs: { class: "page-stack" } }, [controls, fileSummary, warning.el, meter.el, result.el]),
            memory: { store, id: "firmware-update" } }),
    ];
    for (const component of [...panels, errors, refresh, upload, rollback, uploadDialog, rollbackDialog]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => {
        disposed = true;
        reader?.abort();
        disarm();
        if (retryTimer !== undefined) ctx.clock.clear(retryTimer);
    });

    /** Disarms both dangerous actions after the original session or file changes. */
    function disarm(): void {
        awaiting = undefined;
        if (confirmTimer !== undefined) ctx.clock.clear(confirmTimer);
        confirmTimer = undefined;
        uploadDialog.close();
        rollbackDialog.close();
    }

    /** Preserves the V1 three-second confirmation window. */
    function arm(open: () => void): void {
        if (locked() || transport.requests.busy) return;
        disarm();
        const confirmation = { session: store.get("hello"), expires: performance.now() + CONFIRM_MS };
        awaiting = confirmation;
        open();
        confirmTimer = ctx.clock.set(CONFIRM_MS, () => {
            if (awaiting === confirmation) disarm();
        });
    }

    /** Checks live operation and slot eligibility before sending a request. */
    function locked(): boolean {
        return !info || !deviceReady(ctx) || info.busy === true;
    }

    /** Submits the confirmed selection or the reported alternative slot once. */
    function start(isUpload: boolean): void {
        const confirmed = awaiting;
        disarm();
        if (!confirmed || confirmed.session !== store.get("hello") || performance.now() >= confirmed.expires ||
            locked() || !info || transport.requests.busy) return;
        if (isUpload && info.state === "pending_verify") return;
        const version = isUpload ? selected?.version : info.other;
        if (version == null) return;
        priorBoot = undefined;
        void op.run(info, version, isUpload ? selected?.file : undefined);
    }

    /** Keeps V1's WS-in-flight interlock current without owning queue internals. */
    function watchQueue(): void {
        if (transport.requests.busy && retryTimer === undefined) {
            retryTimer = ctx.clock.set(100, () => {
                retryTimer = undefined;
                render();
            });
        }
    }

    /** Fetches a fresh slot snapshot and rechecks any selected file against it. */
    async function refreshInfo(): Promise<void> {
        if (readingInfo) {
            refreshAgain = true;
            return;
        }
        if (store.get("conn").state === "left") return;
        refreshAgain = false;
        readingInfo = true;
        info = undefined;
        disarm();
        render();
        const response = await http.getOtaInfo();
        if (disposed) return;
        readingInfo = false;
        if (refreshAgain) {
            void refreshInfo();
            return;
        }
        loadError = response.kind === "error" ? response.status === 404 ? t(lang, "notSupported") :
            response.status ? "HTTP " + response.status : response.err : "";
        info = response.kind === "ok" ? response.value : undefined;
        if (picker.files?.length) selectFile(false);
        else render();
    }

    /** Reads only the image header and ignores callbacks from replaced selections. */
    function selectFile(clearResult = true): void {
        disarm();
        const old = reader;
        reader = undefined;
        old?.abort();
        selected = undefined;
        localError = undefined;
        localState = "fwIdle";
        if (clearResult) {
            showFlight = false;
            priorBoot = undefined;
        }
        const file = picker.files?.[0];
        const snapshot = info;
        if (snapshot && file) {
            localState = "fwSelected";
            const current = new FileReader();
            reader = current;
            current.onloadend = () => {
                if (disposed || reader !== current) return;
                reader = undefined;
                const checked = current.result instanceof ArrayBuffer
                    ? checkImage(snapshot, file.size, current.result) : "fwReadError";
                if (typeof checked === "string") {
                    localError = checked;
                    announce(t(lang, checked));
                } else selected = { file, version: checked.version };
                render();
            };
            current.readAsArrayBuffer(file.slice(0, OTA_HEADER_BYTES));
        }
        render();
    }

    /** Displays preflight, progress, errors and a confirmed reboot only from matching evidence. */
    function render(): void {
        const flight = op.state;
        if (flight !== lastFlight) showFlight = true;
        const changedStage = lastFlight.stage !== flight.stage;
        lastFlight = flight;
        loading.el.hidden = !readingInfo && (Boolean(info) || store.get("conn").state !== "connecting");
        errors.el.hidden = !loading.el.hidden || !loadError;
        unavailable.hidden = Boolean(info) || !loading.el.hidden || !errors.el.hidden;
        refresh.el.hidden = !info || !(info.busy || info.state === "pending_verify");
        refresh.el.disabled = !deviceReady(ctx);
        loadCode.textContent = loadError;
        fields.el.hidden = !info;
        fields.update([withBuild(info?.running, info?.git, info?.build), info?.part,
            decodeLabel(lang, IMAGE_STATES, info?.state),
            info?.other === null ? t(lang, "fwNone") : withBuild(info?.other, undefined, info?.otherBuild ?? undefined),
            info?.max ? size(info.max) : undefined]);
        const boot = Boolean(priorBoot && info && store.get("conn").state === "online" &&
            bootConfirmed(priorBoot, info, store.get("hello")));
        const blocked = locked() || transport.requests.busy;
        if (blocked || (awaiting && awaiting.session !== store.get("hello"))) disarm();
        picker.disabled = !info || info.busy === true;
        const uploadBlocked = blocked || info?.state === "pending_verify";
        upload.update({ disabled: uploadBlocked || !selected });
        rollback.update({ disabled: blocked || !info?.other });
        if (!locked()) watchQueue();
        fileSummary.hidden = !selected;
        fileSummary.textContent = selected
            ? t(lang, "fwHeader") + " · " + (info?.running || "--") + " → " + (selected.version || "--") + " · " + size(selected.file.size) : "";
        warning.el.hidden = !selected?.version || selected.version !== info?.running;
        meter.el.hidden = flight.stage !== "uploading" && flight.stage !== "verifying";
        let phase: MessageKey = selected ? uploadBlocked ? "fwHeader" : "fwReady" : localState;
        let title = "";
        let description: string | undefined;
        result.el.hidden = false;
        if (flight.stage === "uploading") {
            phase = "fwUploading";
            meter.update({ value: flight.loaded, max: flight.total, text:
                Math.floor(flight.loaded * 100 / flight.total) + "% · " + size(flight.loaded) + " / " + size(flight.total) });
        } else if (flight.stage === "verifying") {
            phase = "fwVerifying";
            meter.update({ text: t(lang, "fwVerifyingHelp") });
        } else if (flight.stage === "rollback") phase = "fwSwitching";
        else if (flight.stage === "accepted") {
            phase = "fwAccepted";
            title = t(lang, "rebooting") + " · " + (flight.reply.rebootMs / 1000) + " s";
            if (flight.reply.version) title += " · " + flight.reply.version;
            description = t(lang, "fwRestartHelp");
        } else if (localError) {
            phase = "fwFailed";
            title = t(lang, localError);
        } else if (flight.stage === "failed" && showFlight) {
            phase = "fwFailed";
            const { err, status: httpStatus } = flight.error;
            title = decodeLabel(lang, OTA_ERRORS, err) ?? err;
            if (!Object.prototype.hasOwnProperty.call(OTA_ERRORS, err) && httpStatus) title += " (HTTP " + httpStatus + ")";
        } else if (boot) phase = "fwBootConfirmed";
        if (!title && info?.busy) title = t(lang, "fwBusy");
        if (!title && info?.state === "pending_verify") title = t(lang, "fwStateError");
        const failed = phase === "fwFailed";
        status.update({ text: t(lang, phase), tone: failed ? "danger" : phase === "fwBootConfirmed" ? "primary" : "info" });
        result.update({ title, description, tone: failed ? "danger" : "info" });
        result.el.hidden = !title;
        if (changedStage && (flight.stage === "accepted" || failed)) announce(title);
    }

    listen(scope, picker, "change", () => selectFile());
    scope.add(op.subscribe(() => {
        const flight = op.state;
        render();
        if (flight.stage === "failed" && ["busy", "no_valid_other", "state"].includes(flight.error.err)) void refreshInfo();
    }));
    scope.add(store.subscribe("conn", (conn) => {
        if (conn.state === "online" && store.get("op") === "idle") void refreshInfo();
        else render();
    }));
    for (const slice of ["op", "pending", "hello"] as const) scope.add(store.subscribe(slice, render));
    render();
    if (store.get("conn").state === "online" && store.get("op") === "idle") void refreshInfo();
    return { el: h("div", { attrs: { class: "page-stack" } }, [
        h("div", { attrs: { class: "pb-two" } }, panels.map(({ el }) => el)),
        uploadDialog.el, rollbackDialog.el,
    ]), controls };
}
