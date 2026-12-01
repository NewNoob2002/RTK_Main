// Data Output 页面：动态目录、预设与恢复默认、GGA 门控与闪存保存（FM-20–46）。
import { catalogPeriods } from "../core/caps";
import { Lifecycle } from "../core/lifecycle";
import type { Catalog } from "../core/protocol";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import {
    OUTPUT_PRESETS, configBool, createCatalogFetcher, planPreset, planRestoreDefaults, runSerialBatch,
    type OutputPreset, type SerialBatchItem,
} from "../services/config-service";
import { button, select, toggleSwitch, type Choice } from "../ui/components/controls";
import { emptyState, errorState, loadingState, progress, saveState, table } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { h } from "../ui/dom";
import { gateState } from "../ui/receiver-status";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    actions, addCard, capOn, createCapStepper, createPageHost, errorText, formatPeriodMs, headerBadge,
    mono, muted, num, reportBatch, stack, swapPanel, watch,
} from "./p4b-shared";

const PRESET_KEY: Record<OutputPreset["id"], MessageKey> = { rover: "outP1", high: "outP2", base: "outP3", minimal: "outP4" };

/** Mounts the Data Output page with dynamic catalog, presets, GGA gate and flash save. */
export function outputPage(ctx: PageContext): ShellPage {
    const { lang, scope, store, transport } = ctx;
    const host = createPageHost(ctx);
    const fetcher = createCatalogFetcher();
    scope.add(() => fetcher.reset());

    const gateBadge = headerBadge();
    const heldAlert = alert({ title: t(lang, "ggaHeld"), description: t(lang, "outGH"), tone: "warn" });
    heldAlert.el.hidden = true;
    const sendSingle = async (key: string, label: string, value: string) => {
        const res = await host.setKey(key, label, value);
        if (res.kind === "ok" && key.startsWith("gnss.out.")) void refreshCatalog();
        syncGate();
        syncRowPending();
    };
    const gateOn = toggleSwitch({ label: t(lang, "outGOn"), checked: false,
        onChange: (c) => { void sendSingle("gnss.gga_gate.enabled", t(lang, "outGOn"), c ? "1" : "0"); } });
    scope.add(gateOn.destroy);
    const gateMin = createCapStepper(ctx, {
        key: "gnss.gga_gate.min_sats", label: t(lang, "minSatellites"), min: 0, max: 40, hideWhenUnsupported: true,
        onCommit: (v) => { void sendSingle("gnss.gga_gate.min_sats", t(lang, "minSatellites"), String(v)); },
    });
    const gateUnsup = muted(t(lang, "notSupported"), true);
    const modelBadge = headerBadge();
    const refreshBtn = button({ label: t(lang, "cfgRef"), icon: "refresh-cw", onClick: () => { void refreshCatalog(); } });
    scope.add(refreshBtn.destroy);
    const catalogWrap = stack([]);
    let catScope: Lifecycle | undefined;
    let rendered: Catalog | undefined;
    let rowCtls: [string, string, ReturnType<typeof select>][] = [];
    let fetchErr: string | undefined;
    let batchBusy = false;
    let flashBusy = false;
    let modalScope: Lifecycle | undefined;
    scope.add(() => { catScope?.dispose(); modalScope?.dispose(); });
    const presetBtns = OUTPUT_PRESETS.map((p) => {
        const b = button({ label: t(lang, PRESET_KEY[p.id]), onClick: () => openBatch(p) });
        scope.add(b.destroy);
        return b;
    });
    const restoreBtn = button({ label: t(lang, "outRst"), onClick: () => openBatch() });
    scope.add(restoreBtn.destroy);
    const prog = progress({ text: "", value: 0, max: 1 });
    const batchSave = saveState({ lang, kind: "saved" });
    prog.el.hidden = batchSave.el.hidden = true;

    const flashBtn = button({ label: t(lang, "outFl"), variant: "primary", onClick: () => { void saveFlash(); } });
    scope.add(flashBtn.destroy);
    const flashMsg = alert({ title: "", tone: "primary" });
    flashMsg.el.hidden = true;

    addCard(ctx, host.controls, "o-gt", t(lang, "ggaGate"), "shield-check",
        stack([heldAlert.el, gateOn.el, muted(t(lang, "outGH")), gateMin.el, gateUnsup]), { status: gateBadge.el });
    addCard(ctx, host.controls, "o-ct", t(lang, "outCat"), "radio", catalogWrap,
        { status: modelBadge.el, actions: refreshBtn.el });
    addCard(ctx, host.controls, "o-pr", t(lang, "outPre"), "settings",
        stack([actions([...presetBtns.map((b) => b.el), restoreBtn.el]), muted(t(lang, "outBNote")), prog.el, batchSave.el]));
    addCard(ctx, host.controls, "o-fl", t(lang, "outFl"), "download",
        stack([actions([flashBtn.el]), flashMsg.el]));

    /** Triggers a revision-tracked catalog fetch. */
    async function refreshCatalog(): Promise<void> {
        if (store.get("conn").state !== "online") return;
        await fetcher.refresh(transport.requests, (st, err) => {
            fetchErr = st === "error" ? errorText(lang, err ?? "failed") : st === "unknown" ? t(lang, "cfgUnk") : undefined;
            if (st === "unknown") host.unknown(t(lang, "outCat"));
            renderCatalog();
        });
    }

    /** Plans a preset or default restoration against the live catalog and prompts confirmation. */
    function openBatch(preset?: OutputPreset): void {
        const cat = store.get("catalog");
        if (!cat || batchBusy) return;
        const plan = preset ? planPreset(cat, preset.desiredMs) : { items: planRestoreDefaults(cat), skipped: [] as string[] };
        if (!plan.items.length) {
            host.notify(t(lang, preset ? "outNoP" : "outNoO"), Boolean(preset));
            return;
        }
        const parts = [plan.items.length + " (~" + plan.items.length + " s)", t(lang, "outBNote")];
        if (plan.skipped.length) parts.push(t(lang, "outBSkip") + " " + plan.skipped.join(", "));
        const dlg = dialog({
            title: preset ? t(lang, PRESET_KEY[preset.id]) : t(lang, "outRst"),
            description: parts.join(" · "), cancel: t(lang, "cancel"), confirm: t(lang, "confirm"),
            onConfirm: () => { void execBatch(plan.items); },
        });
        modalScope = swapPanel(host.overlays, modalScope, dlg);
        dlg.open();
    }

    /** Executes output updates serially with progress and three-group reporting. */
    async function execBatch(items: readonly SerialBatchItem[]): Promise<void> {
        if (batchBusy) return;
        batchBusy = true;
        prog.el.hidden = batchSave.el.hidden = false;
        prog.update({ text: "0 / " + items.length, value: 0, max: items.length });
        batchSave.update({ lang, kind: "saving" });
        syncActions();
        const report = await runSerialBatch(transport.requests, items, (done, total, cur) => {
            prog.update({ text: (done + 1) + " / " + total + " · " + cur.label, value: done, max: total });
        });
        prog.update({ text: report.applied.length + " / " + items.length, value: report.applied.length, max: items.length });
        batchBusy = false;
        reportBatch(lang, host, batchSave, report, undefined, t(lang, "outPre"));
        syncActions();
        void refreshCatalog();
    }

    /** Runs cmd save to write GNSS config to receiver flash. */
    async function saveFlash(): Promise<void> {
        if (flashBusy) return;
        flashBusy = true;
        flashMsg.el.hidden = true;
        syncActions();
        const res = await transport.requests.request({ t: "cmd", name: "save" });
        flashBusy = false;
        if (res.kind === "ok") {
            host.unknown(false);
            flashMsg.update({ title: t(lang, "outFlOk"), tone: "primary" });
            flashMsg.el.hidden = false;
            host.notify(t(lang, "outFlOk"));
        } else if (res.kind === "unknown") host.unknown(t(lang, "outFl"));
        else if (res.kind === "error" || res.kind === "rejected") {
            const msg = errorText(lang, res.err);
            flashMsg.update({ title: t(lang, "saveFailed"), description: msg, tone: "danger" });
            flashMsg.el.hidden = false;
            host.notify(msg, true);
        }
        syncActions();
    }

    /** Updates the GGA gate badge and controls. */
    function syncGate(): void {
        const caps = store.get("caps");
        const gate = gateState(store.get("config"), store.get("status").gnss);
        gateBadge.update({
            text: t(lang, gate),
            tone: gate === "gateHolding" ? "warn" : gate === "gatePassing" ? "primary" : undefined,
            shape: gate === "gatePassing" ? "check" : gate === "gateHolding" ? "square" : "dash",
        });
        heldAlert.el.hidden = gate !== "gateHolding";
        const enOk = capOn(caps, "gnss.gga_gate.enabled");
        gateOn.el.hidden = !enOk;
        gateUnsup.hidden = enOk || capOn(caps, "gnss.gga_gate.min_sats");
        if (enOk) {
            gateOn.update({
                checked: configBool(store.displayValue("gnss.gga_gate.enabled")) === true,
                pending: Boolean(store.get("pending")["gnss.gga_gate.enabled"]),
            });
        }
        gateMin.sync(false);
    }

    /** Renders the message output catalog table and warnings. */
    function renderCatalog(): void {
        const cat = store.get("catalog");
        modelBadge.update({
            text: cat?.model || t(lang, "unavailable"),
            tone: cat?.model ? "info" : undefined, shape: cat?.model ? "dot" : "dash",
        });
        refreshBtn.update({ loading: fetcher.loading, disabled: fetcher.loading || batchBusy });
        syncActions();
        if (cat && cat === rendered) { syncRowPending(); return; }
        rendered = cat;
        rowCtls = [];

        if (!cat) {
            const panel = fetcher.loading ? loadingState({ lang, description: t(lang, "outCat") })
                : fetchErr ? errorState({ lang, description: fetchErr, retry: () => { void refreshCatalog(); } })
                    : emptyState({ lang, description: t(lang, "noData") });
            catScope = swapPanel(catalogWrap, catScope, panel);
            return;
        }
        const entries = Object.entries(cat.rows);
        if (!entries.length) { catScope = swapPanel(catalogWrap, catScope, emptyState({ lang, description: t(lang, "noData") })); return; }
        catScope?.dispose();
        catScope = new Lifecycle();
        catalogWrap.textContent = "";
        if (typeof cat.ignored === "number" && cat.ignored > 0) {
            catalogWrap.appendChild(alert({ title: t(lang, "outIgn") + ": " + cat.ignored, tone: "warn" }).el);
        }
        if (entries.some(([name]) => name.startsWith("RTCM"))) catalogWrap.appendChild(muted(t(lang, "outBase")));
        const rows = entries.map(([name, [cfg, defMs, appMs]]) => {
            const key = "gnss.out." + name.toLowerCase();
            const current = cfg === -1 ? "default" : String(cfg / 1000);
            const choices: Choice[] = [
                { value: "default", label: t(lang, "outDef") + " (" + formatPeriodMs(lang, defMs) + ")" },
                ...catalogPeriods(cat, name).slice().sort((a, b) => a - b).map((ms) => ({ value: String(ms / 1000), label: formatPeriodMs(lang, ms) })),
            ];
            if (cfg !== -1 && !choices.some((c) => c.value === current)) {
                choices.push({ value: current, label: formatPeriodMs(lang, cfg) + " (" + t(lang, "notSupported") + ")", disabled: true });
            }
            const control = select({ label: name, value: current, choices, onChange: (v) => { void sendSingle(key, name, v); } });
            catScope!.add(control.destroy);
            rowCtls.push([key, current, control]);
            return [
                mono(name), num(formatPeriodMs(lang, defMs)), num(formatPeriodMs(lang, appMs)),
                h("div", { attrs: { class: "pb-t" } }, [control.el]),
            ];
        });
        catalogWrap.appendChild(table({
            label: t(lang, "outCat"),
            columns: [t(lang, "outMsg"), t(lang, "outDef"), t(lang, "outApp"), t(lang, "outCfg")],
            rows, empty: t(lang, "noData"),
        }).el);
        syncRowPending();
    }

    /** Updates per-row select value and pending indicator. */
    function syncRowPending(): void {
        const pending = store.get("pending");
        for (const [k, cur, ctl] of rowCtls) {
            const edit = pending[k];
            ctl.update({ value: edit?.value ?? cur, pending: Boolean(edit), disabled: batchBusy });
        }
    }

    /** Updates batch and flash action button availability. */
    function syncActions(): void {
        const hasCat = Boolean(store.get("catalog") && Object.keys(store.get("catalog")!.rows).length > 0);
        for (const b of presetBtns) b.update({ disabled: !hasCat || batchBusy || flashBusy });
        restoreBtn.update({ disabled: !hasCat || batchBusy || flashBusy });
        flashBtn.update({ loading: flashBusy, disabled: flashBusy || batchBusy });
    }

    let prevRateCap = JSON.stringify(store.get("caps")["gnss.rate"]);
    let wasOnline = store.get("conn").state === "online";
    scope.add(store.subscribe("conn", (conn) => {
        if (conn.state !== "online") fetcher.reset();
        else if (!wasOnline) void refreshCatalog();
        wasOnline = conn.state === "online";
        renderCatalog();
    }));
    scope.add(store.subscribe("caps", (caps) => {
        const next = JSON.stringify(caps["gnss.rate"]);
        if (next !== prevRateCap) { prevRateCap = next; void refreshCatalog(); }
        syncGate();
    }));
    scope.add(store.subscribe("catalog", renderCatalog));
    scope.add(store.subscribe("pending", () => { syncGate(); syncRowPending(); }));
    watch(ctx, ["config", "status"], syncGate);

    syncGate();
    renderCatalog();
    if (store.get("conn").state === "online") void refreshCatalog();
    return host.finish();
}
