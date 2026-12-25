// 系统信息与浏览器偏好独立于受设备会话约束的退出操作。
import type { RequestResult } from "../core/request-queue";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import {
    exportConfigSnapshot, fileStamp, planConfigImport, safeTag, type ConfigDiffItem,
} from "../services/config-backup";
import { runSerialBatch } from "../services/config-service";
import { button } from "../ui/components/controls";
import { badge, card, saveState, table, type BadgeState } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { listen } from "../ui/components/shared";
import { downloadJson, h } from "../ui/dom";
import { languagePicker, themePicker } from "../ui/preferences";
import type { PageContext } from "./context";
import { OVERVIEW_CARDS } from "./overview";
import {
    buildDraftForm, capOn, copyButton, createPageHost, mono, muted,
} from "./p4b-shared";
import { webAccount } from "./web-account";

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

/** Formats PN verification bitmask into a localized badge state. */
export function hwVerdict(lang: PageContext["lang"], flags?: number): BadgeState {
    if (flags === undefined) return { text: "--", tone: "neutral", shape: "dash" };
    if ((flags & 1) !== 0) return { text: t(lang, "hwEmpty"), tone: "neutral", shape: "dash" };
    if ((flags & 2) !== 0) return { text: t(lang, "hwMalformed"), tone: "danger", shape: "square" };
    const mismatches: string[] = [];
    if ((flags & 4) !== 0) mismatches.push(t(lang, "hwMismatchProduct"));
    if ((flags & 8) !== 0) mismatches.push(t(lang, "hwMismatchGnss"));
    if ((flags & 16) !== 0) mismatches.push(t(lang, "hwMismatchCell"));
    if ((flags & 32) !== 0) mismatches.push(t(lang, "hwMismatchOled"));
    const parts: string[] = [];
    if (mismatches.length > 0) {
        parts.push(t(lang, "hwMismatch") + (lang === "zh" ? "：" : ": ") + mismatches.join(lang === "zh" ? "、" : ", "));
    }
    if ((flags & 64) !== 0) parts.push(t(lang, "hwUnsupported"));
    if (parts.length > 0) {
        return {
            text: parts.join(lang === "zh" ? "；" : "; "),
            tone: mismatches.length > 0 ? "danger" : "warn",
            shape: mismatches.length > 0 ? "square" : "diamond",
        };
    }
    return { text: t(lang, "hwMatch"), tone: "primary", shape: "check" };
}

/** Maps a hardware component state string to a badge; fault never maps to not installed. */
export function hwComponentBadge(lang: PageContext["lang"], state?: string): BadgeState {
    switch (state) {
        case "running": return { text: t(lang, "hwRunning"), tone: "primary", shape: "check" };
        case "fault": return { text: t(lang, "hwFault"), tone: "danger", shape: "square" };
        case "not_installed": return { text: t(lang, "hwNotInstalled"), tone: "neutral", shape: "dash" };
        case "not_built": return { text: t(lang, "hwNotBuilt"), tone: "neutral", shape: "ring" };
        default: return { text: "--", tone: "neutral", shape: "dash" };
    }
}

const NETLOST_KEYS = [
    "ind.netlost.enable", "ind.netlost.threshold_s", "ind.netlost.beep", "ind.netlost.mask",
] as const;

/** Mounts device information, display preferences and maintenance. */
export function system(ctx: PageContext) {
    const { lang, scope, store, announce } = ctx;
    const host = createPageHost(ctx);
    const data = readouts([t(lang, "board"), t(lang, "firmware"), t(lang, "serial"), t(lang, "sysBluetooth"), t(lang, "sysConsole")]);
    const theme = themePicker(store, lang);
    const language = languagePicker(store, lang);
    const layoutResult = h("p", { attrs: { class: "muted", hidden: true } });
    const reset = button({ label: t(lang, "resetCards"), icon: "refresh-cw", onClick: () => {
        for (const id of [...OVERVIEW_CARDS, "system-device", "system-hw", "system-preferences", "system-backup", "system-netlost",
            "system-maintenance", "system-account",
            "firmware-info", "firmware-update", "factory-access", "factory-pn", "factory-hw", "factory-pins", "factory-maintenance",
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
    let copyVal = "";
    const copyBtn = copyButton(ctx, () => copyVal);

    // 配置导出 / 导入对比与串行应用（纯前端，排除密码与序列号）。
    let pendingDiff: readonly ConfigDiffItem[] = [];
    let applyingImport = false;
    let importReader: FileReader | undefined;
    const importSummary = h("p", { attrs: { class: "muted", hidden: true } });
    const importPreview = h("div", { attrs: { class: "page-stack", hidden: true } });
    const importResult = saveState({ lang, kind: "saved" });
    importResult.el.hidden = true;
    const exportBtn = button({ label: t(lang, "cfgExport"), icon: "download", disabled: true, onClick: () => {
        const hello = store.get("hello");
        const snap = exportConfigSnapshot(hello, store.get("config"));
        const sn = store.get("config")["factory.sn"];
        const tag = safeTag(typeof sn === "string" && sn ? sn : hello?.bt_name);
        downloadJson("rtk-config-" + tag + "-" + fileStamp() + ".json", snap);
        announce(t(lang, "cfgExported"));
    } });
    const importInput = h("input", { attrs: {
        type: "file", accept: ".json,application/json", class: "control", "aria-label": t(lang, "cfgImport"),
    } });
    const applyBtn = button({ label: t(lang, "cfgApply"), variant: "primary", disabled: true, onClick: () => { void applyImport(); } });
    const cancelImportBtn = button({ label: t(lang, "cancel"), variant: "ghost", disabled: true, onClick: () => {
        pendingDiff = [];
        importInput.value = "";
        importSummary.hidden = true;
        importPreview.hidden = true;
        importPreview.textContent = "";
        importResult.el.hidden = true;
        renderBackup();
    } });

    /** Refreshes export/import controls against live connection and diff state. */
    function renderBackup(): void {
        const ready = deviceReady(ctx);
        exportBtn.update({ disabled: !ready || Object.keys(store.get("config")).length === 0 });
        importInput.disabled = !ready || applyingImport;
        applyBtn.update({ disabled: !ready || applyingImport || pendingDiff.length === 0, loading: applyingImport });
        cancelImportBtn.update({ disabled: applyingImport || (pendingDiff.length === 0 && importSummary.hidden) });
    }

    /** Applies the validated configuration diff serially via the shared request queue. */
    async function applyImport(): Promise<void> {
        if (applyingImport || !deviceReady(ctx) || pendingDiff.length === 0) return;
        applyingImport = true;
        importResult.el.hidden = false;
        importResult.update({ lang, kind: "saving" });
        renderBackup();
        const report = await runSerialBatch(ctx.transport.requests, pendingDiff.map((d) => d.item));
        if (disposed) return;
        applyingImport = false;
        const ok = report.failedOrUnknown.length === 0 && report.notExecuted.length === 0;
        const kind = ok ? "saved" : report.hasUnknown || report.applied.length > 0 ? "partial" : "saveFailed";
        importResult.update({
            lang,
            kind,
            applied: report.applied.map((a) => a.item.label),
            failedUnknown: report.failedOrUnknown.map((f) => f.item.label + ": " + requestMessage(lang, f.result)),
            notRun: report.notExecuted.map((n) => n.label),
        });
        if (ok) {
            pendingDiff = [];
            importInput.value = "";
            importPreview.hidden = true;
            importPreview.textContent = "";
        }
        announce(t(lang, ok ? "saved" : "partial"));
        renderBackup();
    }

    listen(scope, importInput, "change", () => {
        importReader?.abort();
        pendingDiff = [];
        importPreview.textContent = "";
        importPreview.hidden = true;
        importResult.el.hidden = true;
        const file = importInput.files?.[0];
        if (!file) { importSummary.hidden = true; renderBackup(); return; }
        const reader = new FileReader();
        importReader = reader;
        reader.onloadend = () => {
            if (disposed || importReader !== reader) return;
            importReader = undefined;
            const text = typeof reader.result === "string" ? reader.result : "";
            const plan = planConfigImport(text, store.get("config"), store.get("caps"));
            importSummary.hidden = false;
            if (plan.kind === "error") {
                importSummary.textContent = t(lang, "cfgImportBad");
                importSummary.dataset.tone = "danger";
            } else {
                pendingDiff = plan.changes;
                importSummary.dataset.tone = "neutral";
                importSummary.textContent = plan.changes.length === 0
                    ? t(lang, "cfgImportNone") + " (" + plan.unchanged + " / " + plan.skipped + ")"
                    : plan.changes.length + " / " + plan.unchanged + " / " + plan.skipped + " (" + t(lang, "cfgImportSummary") + ")";
                if (plan.changes.length > 0) {
                    importPreview.appendChild(table({
                        label: t(lang, "cfgBackup"),
                        columns: [t(lang, "cfgKey"), t(lang, "cfgCur"), t(lang, "cfgNew")],
                        rows: plan.changes.map((c) => [mono(c.key), mono(c.from || "--"), mono(c.to)]),
                        empty: t(lang, "noData"),
                    }).el);
                    importPreview.hidden = false;
                }
            }
            renderBackup();
        };
        reader.readAsText(file);
    });

    const backupBody = h("div", { attrs: { class: "page-stack" } }, [
        h("p", { text: t(lang, "cfgBackupNote"), attrs: { class: "muted" } }),
        h("div", { attrs: { class: "pb-a" } }, [exportBtn.el]),
        h("label", { attrs: { class: "field" } }, [t(lang, "cfgImport"), importInput]),
        importSummary,
        importPreview,
        h("div", { attrs: { class: "pb-a" } }, [applyBtn.el, cancelImportBtn.el]),
        importResult.el,
    ]);
    const netlostForm = buildDraftForm(ctx, host, [
        ["ind.netlost.enable", t(lang, "netlostEnable"), "switch"],
        ["ind.netlost.threshold_s", t(lang, "netlostThreshold"), "number", { unit: "s", hint: "10–3600 s" }],
        ["ind.netlost.beep", t(lang, "netlostBeep"), "switch"],
        ["ind.netlost.mask", t(lang, "netlostMask"), "mask", {
            full: true,
            bits: [
                { bit: 0, label: "PDP" },
                { bit: 1, label: "NTRIP" },
                { bit: 2, label: "MQTT" },
            ],
            requiredMessage: t(lang, "netlostMaskRequired"),
        }],
    ], { enableLastKey: "ind.netlost.enable", unavailableWhenMissing: true });
    const netlostCard = card({
        title: t(lang, "netlostTitle"), icon: "wifi", flush: true,
        body: h("div", {}, [
            h("div", { attrs: { class: "pb-s pb-form-pad" } }, [muted(t(lang, "netlostHint"))]),
            netlostForm.el,
        ]),
        memory: { store, id: "system-netlost" },
    });
    const panels = [
        card({ title: t(lang, "device"), icon: "cpu", actions: copyBtn.el, body: data.el, memory: { store, id: "system-device" } }),
        card({ title: t(lang, "preferences"), icon: "sliders-horizontal", body: h("div", { attrs: { class: "preferences" } },
            [theme.el, language.el, reset.el, layoutResult]), memory: { store, id: "system-preferences" } }),
        card({ title: t(lang, "cfgBackup"), icon: "download", body: backupBody, memory: { store, id: "system-backup" } }),
    ];
    const hwPn = h("dd", { attrs: { class: "mono" }, text: "--" });
    const hwStatus = badge({ text: "--" });
    const hwCell = badge({ text: "--" });
    const hwOled = badge({ text: "--" });
    const hwRadio = badge({ text: "--" });
    const hwTilt = badge({ text: "--" });
    const hwFaults = badge({ text: "" });
    const hwFaultRow = h("div", {}, [h("dt", { text: t(lang, "hwBootFault") }), h("dd", {}, [hwFaults.el])]);
    const hwReadouts = h("dl", { attrs: { class: "readouts" } }, [
        h("div", {}, [h("dt", { text: t(lang, "hwPn") }), hwPn]),
        h("div", {}, [h("dt", { text: t(lang, "hwVerdict") }), h("dd", {}, [hwStatus.el])]),
        h("div", {}, [h("dt", { text: t(lang, "cellular") }), h("dd", {}, [hwCell.el])]),
        h("div", {}, [h("dt", { text: "OLED" }), h("dd", {}, [hwOled.el])]),
        h("div", {}, [h("dt", { text: t(lang, "hwRadio") }), h("dd", {}, [hwRadio.el])]),
        h("div", {}, [h("dt", { text: t(lang, "hwTilt") }), h("dd", {}, [hwTilt.el])]),
        hwFaultRow,
    ]);
    const hwCard = card({ title: t(lang, "hwTitle"), icon: "cpu", body: hwReadouts, memory: { store, id: "system-hw" } });
    hwCard.el.hidden = true;
    const maintenanceCard = card({ title: t(lang, "maintenance"), icon: "shield-check", body: h("div", { attrs: { class: "page-stack" } }, [
        h("div", { attrs: { class: "pb-a" } }, [
            h("a", { text: t(lang, "factory"), attrs: { class: "button maintenance-link", href: "#/system/factory" } }),
            action.el,
        ]),
        result.el,
    ]), memory: { store, id: "system-maintenance" } });
    host.controls.appendChild(netlostCard.el);
    host.controls.appendChild(maintenanceCard.el);
    const account = webAccount(ctx);
    for (const component of [...panels, hwCard, netlostCard, maintenanceCard, account, theme, language, reset,
        confirmation, action, exportBtn, applyBtn, cancelImportBtn]) {
        if (component.destroy) scope.add(component.destroy);
    }
    scope.add(() => { importReader?.abort(); disposed = true; });

    /** Updates device fields and cancels a dialog when its session is unavailable. */
    function render(): void {
        const hello = store.get("hello");
        const serial = store.get("conn").state === "online" ? store.get("config")["factory.sn"] : undefined;
        data.update([hello?.board, hello?.fw, typeof serial === "string" ? serial : undefined, hello?.bt_name, hello?.console]);
        copyVal = typeof serial === "string" && serial ? serial : hello?.bt_name ?? "";
        copyBtn.update({ disabled: !copyVal });
        const hw = store.get("status").hw;
        hwCard.el.hidden = !hw;
        if (hw) {
            hwPn.textContent = hw.pn || "--";
            hwStatus.update(hwVerdict(lang, hw.flags));
            hwCell.update(hwComponentBadge(lang, hw.cellular));
            hwOled.update(hwComponentBadge(lang, hw.oled));
            hwRadio.update(hwComponentBadge(lang, hw.radio));
            hwTilt.update(hwComponentBadge(lang, hw.tilt));
            hwFaultRow.hidden = !hw.faults?.length;
            hwFaults.update({ text: hw.faults?.join(", ") ?? "", tone: "danger", shape: "square" });
        }
        netlostCard.el.hidden = !NETLOST_KEYS.some((key) => capOn(store.get("caps"), key));
        renderBackup();
        if (!deviceReady(ctx) || hello !== session) confirmation.close();
    }
    scope.add(store.subscribe("ui", (ui) => theme.update({ value: ui.theme })));
    for (const slice of ["hello", "config", "conn", "op", "caps", "status"] as const) scope.add(store.subscribe(slice, render));
    render();
    return {
        el: h("div", { attrs: { class: "page-stack" } }, [
            h("div", { attrs: { class: "pb-two" } }, [panels[0]!.el, panels[1]!.el]),
            hwCard.el,
            h("div", { attrs: { class: "pb-two" } }, [account.el, panels[2]!.el]),
            host.el,
            confirmation.el,
        ]),
        controls: host.controls,
    };
}
