// Data Output 页面：NMEA / RTCM / GGA gate 页签、批量进度横幅、预设行与 5 列表格（FM-20–46）。
import { catalogPeriods } from "../core/caps";
import { Lifecycle } from "../core/lifecycle";
import type { Catalog, CatalogRow } from "../core/protocol";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import {
    OUTPUT_PRESETS, configBool, planPreset, planRestoreDefaults, planSignature, runSerialBatch,
    type OutputPreset, type SerialBatchItem,
} from "../services/config-service";
import { button, select, toggleSwitch, type Choice } from "../ui/components/controls";
import { emptyState, errorState, loadingState, statusDot, table, type Tone } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { tabs } from "../ui/components/navigation";
import { dialog } from "../ui/components/overlays";
import { h } from "../ui/dom";
import { gateState } from "../ui/receiver-status";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    addCard, capOn, createBatchStatus, createCapStepper, createPageHost, errorText, formatPeriodMs,
    headerBadge, mono, muted, num, reportBatch, stack, swapPanel, watch,
} from "./p4b-shared";

const PRESET_KEY: Record<OutputPreset["id"], MessageKey> = { rover: "outP1", high: "outP2", base: "outP3", minimal: "outP4" };

interface RowHandle {
    readonly key: string;
    readonly current: string;
    readonly appMs: number;
    readonly ctl: ReturnType<typeof select>;
    readonly wrap: HTMLDivElement;
    readonly status: ReturnType<typeof statusDot>;
}

/** Mounts the Data Output page with NMEA/RTCM/GGA gate tabs, batch banner and flash save. */
export function outputPage(ctx: PageContext): ShellPage {
    const { lang, scope, store, transport } = ctx;
    const host = createPageHost(ctx);
    const unsup = new Set<string>();
    // 失败标记绑定失败时该行的目录快照（配置值+实际周期）；之后目录确认的值变化（如其他客户端成功设置），
    // 旧失败标记即失效，不再掩盖设备已确认的值（审查 R1C #5）。
    const rowFailed = new Map<string, string>();
    const rowSig = (key: string) => {
        const row = rowHandles.find((r) => r.key === key);
        return row ? row.current + "|" + row.appMs : "";
    };

    const headerMeta = h("span", { attrs: { class: "page-meta", hidden: true } });
    const flashBtn = button({ label: t(lang, "outFl"), variant: "primary", onClick: () => { void saveFlash(); } });
    scope.add(flashBtn.destroy);
    flashBtn.el.classList.add("page-head-end");
    const headerExtra = h("div", { attrs: { class: "page-head-fill" } }, [headerMeta, flashBtn.el]);

    const flashMsg = alert({ title: "", tone: "primary" });
    flashMsg.el.hidden = true;

    // 批量进度横幅（Applying x / y + 进度条 + applied/failed/waiting 计数）。
    const bannerSpin = h("span", { attrs: { class: "spinner", "aria-hidden": "true" } });
    const bannerTitle = h("span", { attrs: { class: "progress-banner-title" } });
    const bannerFill = h("span");
    const bannerMeta = h("span", { attrs: { class: "progress-banner-meta" } });
    const batchBanner = h("div", { attrs: { class: "progress-banner", role: "status", hidden: true } }, [
        bannerSpin, bannerTitle,
        h("div", { attrs: { class: "progress-banner-track", "aria-hidden": "true" } }, [bannerFill]),
        bannerMeta,
    ]);
    const batchSave = createBatchStatus(lang);

    const gateBadge = headerBadge();
    const heldAlert = alert({ title: t(lang, "ggaHeld"), tone: "warn" });
    heldAlert.el.hidden = true;
    const sendSingle = async (key: string, label: string, value: string) => {
        rowFailed.delete(key);
        const res = await host.setKey(key, label, value, () => { unsup.add(key); syncGate(); });
        if (!host.alive()) return;
        if (res.kind === "error" || res.kind === "rejected") rowFailed.set(key, rowSig(key));
        syncGate();
        syncRowPending();
    };
    const gateOn = toggleSwitch({ label: t(lang, "outGOn"), checked: false,
        onChange: (c) => { void sendSingle("gnss.gga_gate.enabled", t(lang, "outGOn"), c ? "1" : "0"); } });
    scope.add(gateOn.destroy);
    const gateMin = createCapStepper(ctx, {
        key: "gnss.gga_gate.min_sats", label: t(lang, "minSatellites"), min: 0, max: 40,
        hideWhenUnsupported: true, alive: host.alive,
        onCommit: (v) => { void sendSingle("gnss.gga_gate.min_sats", t(lang, "minSatellites"), String(v)); },
    });
    const gateUnsup = muted(t(lang, "notSupported"), true);

    const nmeaBody = stack([]);
    const rtcmBody = stack([]);
    const gatePanel = h("div");
    addCard(ctx, gatePanel, "o-gt", t(lang, "ggaGate"), "shield-check",
        stack([heldAlert.el, gateOn.el, gateMin.el, gateUnsup]), { status: gateBadge.el });

    let catScope: Lifecycle | undefined;
    let rendered: Catalog | undefined;
    let rowHandles: RowHandle[] = [];
    let fetchErr: string | undefined;
    let batchBusy = false;
    let flashBusy = false;
    let modalScope: Lifecycle | undefined;
    scope.add(() => { catScope?.dispose(); modalScope?.dispose(); });

    /** Builds a toolbar with presets, refresh and restore defaults for one catalog tab. */
    function makeToolbar(presets: readonly OutputPreset[]) {
        const btns = presets.map((p) => {
            const b = button({ label: t(lang, PRESET_KEY[p.id]), onClick: () => openBatch(p) });
            scope.add(b.destroy);
            return b;
        });
        const refresh = button({ label: t(lang, "cfgRef"), icon: "refresh-cw", variant: "ghost",
            onClick: () => { void refreshCatalog(false); } });
        const restore = button({ label: t(lang, "outRst"), icon: "rotate-ccw", variant: "ghost",
            onClick: () => openBatch() });
        scope.add(refresh.destroy);
        scope.add(restore.destroy);
        const end = h("div", { attrs: { class: "pb-a pb-toolbar-end" } }, [refresh.el, restore.el]);
        const el = h("div", { attrs: { class: "pb-toolbar" } }, [
            h("span", { text: t(lang, "outPre"), attrs: { class: "pb-toolbar-label" } }),
            ...btns.map((b) => b.el),
            end,
        ]);
        return { el, btns, refresh, restore };
    }

    const nmeaBar = makeToolbar(OUTPUT_PRESETS.filter((p) => p.id !== "base"));
    const rtcmBar = makeToolbar(OUTPUT_PRESETS.filter((p) => p.id === "base"));
    const allPresetBtns = [...nmeaBar.btns, ...rtcmBar.btns];
    const allRefreshBtns = [nmeaBar.refresh, rtcmBar.refresh];
    const allRestoreBtns = [nmeaBar.restore, rtcmBar.restore];

    const nmeaPanel = h("div");
    const rtcmPanel = h("div");
    addCard(ctx, nmeaPanel, "o-ct", t(lang, "outCat"), "list",
        h("div", {}, [nmeaBar.el, nmeaBody]), { flush: true });
    addCard(ctx, rtcmPanel, "o-rt", "RTCM", "radio-tower",
        h("div", {}, [rtcmBar.el, rtcmBody]), { flush: true });

    const tabView = tabs({
        label: t(lang, "outCat"),
        value: "nmea",
        choices: [
            { value: "nmea", label: "NMEA", count: 0, panel: nmeaPanel },
            { value: "rtcm", label: "RTCM", count: 0, panel: rtcmPanel },
            { value: "gate", label: t(lang, "ggaGate"), panel: gatePanel },
        ],
    });
    scope.add(tabView.destroy);

    host.controls.appendChild(flashMsg.el);
    host.controls.appendChild(batchBanner);
    host.controls.appendChild(batchSave.el);
    host.controls.appendChild(tabView.el);

    /** Updates the batch progress banner with applied/failed/waiting counts. */
    function updateBanner(done: number, total: number, failed: number, running: boolean, tone: Tone): void {
        batchBanner.hidden = false;
        batchBanner.dataset.tone = tone;
        bannerSpin.hidden = !running;
        // 结束后不再显示“正在应用 / 等待”：剩余项是“未执行”，不会再发送（审查 R1C #8）。
        bannerTitle.textContent = (running ? t(lang, "outBan") : t(lang, "outBanEnd")) + " " + done + " / " + total;
        bannerFill.style.width = total > 0 ? Math.round((done / total) * 100) + "%" : "0%";
        const rest = Math.max(0, total - done - failed);
        bannerMeta.textContent = done + " " + t(lang, "applied").toLowerCase() + " · " +
            failed + " " + t(lang, "outFail").toLowerCase() + " · " +
            rest + " " + t(lang, running ? "outWait" : "notRun").toLowerCase();
    }

    /** Triggers a coalesced catalog fetch via RequestQueue's single coordinator. */
    async function refreshCatalog(fromConfig: boolean): Promise<void> {
        if (!host.alive() || store.get("conn").state !== "online") return;
        fetchErr = undefined;
        const p = transport.requests.refreshCatalog(fromConfig);
        renderCatalog();
        const res = await p;
        if (!host.alive()) return;
        if (res.kind === "ok") fetchErr = undefined;
        else if (res.kind === "unknown") { fetchErr = t(lang, "cfgUnk"); host.unknown(t(lang, "outCat")); }
        else if (res.kind === "error" || res.kind === "rejected") fetchErr = errorText(lang, res.err);
        renderCatalog();
    }

    /** Computes preset or default restoration items against a catalog snapshot. */
    function buildPlan(cat: Catalog, preset?: OutputPreset) {
        return preset ? planPreset(cat, preset.desiredMs) : { items: planRestoreDefaults(cat), skipped: [] as string[] };
    }

    /** Plans a preset or default restoration and re-validates catalog freshness on confirm. */
    function openBatch(preset?: OutputPreset): void {
        if (!host.alive()) return;
        const snapCat = store.get("catalog");
        if (!snapCat || batchBusy) return;
        const plan = buildPlan(snapCat, preset);
        if (!plan.items.length) {
            host.notify(t(lang, preset ? "outNoP" : "outNoO"), Boolean(preset));
            return;
        }
        const snapSig = planSignature(plan.items, plan.skipped);
        const parts = [plan.items.length + " (~" + plan.items.length + " s)", t(lang, "outBNote")];
        if (plan.skipped.length) parts.push(t(lang, "outBSkip") + " " + plan.skipped.join(", "));
        const dlg = dialog({
            title: preset ? t(lang, PRESET_KEY[preset.id]) : t(lang, "outRst"),
            description: parts.join(" · "), cancel: t(lang, "cancel"), confirm: t(lang, "confirm"),
            onConfirm: () => {
                if (!host.alive()) return;
                const curCat = store.get("catalog");
                if (!curCat) return;
                const fresh = buildPlan(curCat, preset);
                // 弹框期间目录刷新且计划条目变化时，以最新条目数重新打开确认框。
                if (curCat !== snapCat && planSignature(fresh.items, fresh.skipped) !== snapSig) {
                    openBatch(preset);
                    return;
                }
                if (fresh.items.length) void execBatch(fresh.items);
            },
        });
        modalScope = swapPanel(host.overlays, modalScope, dlg, host.alive);
        if (modalScope) dlg.open();
    }

    /** Executes output updates serially with progress banner and three-group reporting. */
    async function execBatch(items: readonly SerialBatchItem[]): Promise<void> {
        if (batchBusy || !host.alive()) return;
        batchBusy = true;
        rowFailed.clear();
        batchSave.el.hidden = false;
        batchSave.update({ kind: "saving" });
        updateBanner(0, items.length, 0, true, "warn");
        syncActions();
        const report = await runSerialBatch(transport.requests, items, (done, total) => {
            if (!host.alive()) return;
            updateBanner(done, total, 0, true, "warn");
        });
        batchBusy = false;
        if (!host.alive()) return;
        const failedCount = report.failedOrUnknown.length;
        updateBanner(report.applied.length, items.length, failedCount, false,
            failedCount || report.notExecuted.length ? (report.applied.length ? "warn" : "danger") : "primary");
        reportBatch(lang, host, batchSave, report, undefined, t(lang, "outPre"));
        syncActions();
    }

    /** Runs cmd save to write GNSS config to receiver flash. */
    async function saveFlash(): Promise<void> {
        if (flashBusy || !host.alive()) return;
        flashBusy = true;
        flashMsg.el.hidden = true;
        syncActions();
        const res = await transport.requests.request({ t: "cmd", name: "save" });
        flashBusy = false;
        if (!host.alive()) return;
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
        if (!host.alive()) return;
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
                disabled: unsup.has("gnss.gga_gate.enabled"),
            });
        }
        gateMin.sync(unsup.has("gnss.gga_gate.min_sats"));
    }

    /** Renders one category table (NMEA or RTCM) with 5 columns matching the R1 mockup. */
    function buildTable(cat: Catalog, entries: readonly [string, CatalogRow][], target: HTMLElement,
        isRtcm: boolean, scopeRef: Lifecycle): void {
        target.textContent = "";
        if (!isRtcm && typeof cat.ignored === "number" && cat.ignored > 0) {
            target.appendChild(h("div", { attrs: { class: "pb-form-pad" } }, [
                alert({ title: t(lang, "outIgn") + ": " + cat.ignored, tone: "warn" }).el,
            ]));
        }
        if (isRtcm && entries.length) {
            target.appendChild(h("div", { attrs: { class: "pb-form-pad" } }, [muted(t(lang, "outBase"))]));
        }
        if (!entries.length) {
            const empty = emptyState({ lang, description: t(lang, "noData") });
            if (empty.destroy) scopeRef.add(empty.destroy);
            target.appendChild(h("div", { attrs: { class: "pb-form-pad" } }, [empty.el]));
            return;
        }
        const rows = entries.map(([name, [cfg, defMs, appMs]]) => {
            const key = "gnss.out." + name.toLowerCase();
            const current = cfg === -1 ? "default" : String(cfg / 1000);
            const overridden = cfg !== -1 && cfg !== defMs;
            const choices: Choice[] = [
                { value: "default", label: t(lang, "outDef") + " (" + formatPeriodMs(lang, defMs) + ")" },
                ...catalogPeriods(cat, name).slice().sort((a, b) => a - b)
                    .map((ms) => ({ value: String(ms / 1000), label: formatPeriodMs(lang, ms) })),
            ];
            if (cfg !== -1 && !choices.some((c) => c.value === current)) {
                choices.push({ value: current, label: formatPeriodMs(lang, cfg) + " (" + t(lang, "notSupported") + ")", disabled: true });
            }
            const control = select({ label: name, value: current, choices, onChange: (v) => { void sendSingle(key, name, v); } });
            scopeRef.add(control.destroy);
            const wrap = h("div", { attrs: { class: "pb-t" } }, [control.el]);
            const st = statusDot({ text: appMs > 0 ? t(lang, "applied") : t(lang, "outOff"), tone: appMs > 0 ? "primary" : "neutral" });
            rowHandles.push({ key, current, appMs, ctl: control, wrap, status: st });
            const msgCell = h("span", {}, [
                mono(name),
                overridden && h("span", { text: t(lang, "outOvr"), attrs: { class: "pb-ovr" } }),
            ]);
            return [
                msgCell, wrap,
                h("span", { text: formatPeriodMs(lang, defMs), attrs: { class: "muted pb-n" } }),
                num(formatPeriodMs(lang, appMs)),
                st.el,
            ];
        });
        target.appendChild(table({
            label: isRtcm ? "RTCM" : t(lang, "outCat"),
            columns: [t(lang, "outMsg"), t(lang, "outPer"), t(lang, "outDef"), t(lang, "outApp"), t(lang, "outSt")],
            rows, empty: t(lang, "noData"),
        }).el);
    }

    /** Renders the NMEA and RTCM catalog tables and updates tab active counts. */
    function renderCatalog(): void {
        if (!host.alive()) return;
        const cat = store.get("catalog");
        const loading = transport.requests.catalogLoading;
        headerMeta.hidden = !cat?.model;
        if (cat?.model) headerMeta.textContent = cat.model;
        for (const btn of allRefreshBtns) btn.update({ loading, disabled: loading || batchBusy });
        syncActions();
        if (cat && cat === rendered) { syncRowPending(); return; }
        rendered = cat;
        rowHandles = [];

        if (!cat) {
            catScope?.dispose();
            catScope = new Lifecycle();
            tabView.setCount("nmea", 0);
            tabView.setCount("rtcm", 0);
            const makePanel = () => loading ? loadingState({ lang, description: t(lang, "outCat") })
                : fetchErr ? errorState({ lang, description: fetchErr, retry: () => { void refreshCatalog(false); } })
                    : emptyState({ lang, description: t(lang, "noData") });
            const p1 = makePanel();
            const p2 = makePanel();
            if (p1.destroy) catScope.add(p1.destroy);
            if (p2.destroy) catScope.add(p2.destroy);
            nmeaBody.textContent = rtcmBody.textContent = "";
            nmeaBody.appendChild(h("div", { attrs: { class: "pb-form-pad" } }, [p1.el]));
            rtcmBody.appendChild(h("div", { attrs: { class: "pb-form-pad" } }, [p2.el]));
            return;
        }
        const entries = Object.entries(cat.rows);
        const nmeaEntries = entries.filter(([name]) => !name.startsWith("RTCM"));
        const rtcmEntries = entries.filter(([name]) => name.startsWith("RTCM"));
        tabView.setCount("nmea", nmeaEntries.filter(([, r]) => r[2] > 0).length);
        tabView.setCount("rtcm", rtcmEntries.filter(([, r]) => r[2] > 0).length);

        catScope?.dispose();
        catScope = new Lifecycle();
        buildTable(cat, nmeaEntries, nmeaBody, false, catScope);
        buildTable(cat, rtcmEntries, rtcmBody, true, catScope);
        syncRowPending();
    }

    /** Updates per-row select value, border highlight and status dot indicator. */
    function syncRowPending(): void {
        const pending = store.get("pending");
        for (const row of rowHandles) {
            const edit = pending[row.key];
            const isPending = Boolean(edit);
            const failedSig = rowFailed.get(row.key);
            if (failedSig !== undefined && failedSig !== row.current + "|" + row.appMs) rowFailed.delete(row.key);
            const isFailed = !isPending && rowFailed.has(row.key);
            row.ctl.update({ value: edit?.value ?? row.current, pending: isPending, disabled: batchBusy });
            row.wrap.classList.toggle("pb-t-pending", isPending);
            row.wrap.classList.toggle("pb-t-failed", isFailed);
            if (isPending) row.status.update({ text: t(lang, "outRun"), tone: "warn" });
            else if (isFailed) row.status.update({ text: t(lang, "outFail"), tone: "danger" });
            else if (row.appMs > 0) row.status.update({ text: t(lang, "applied"), tone: "primary" });
            else row.status.update({ text: t(lang, "outOff"), tone: "neutral" });
        }
    }

    /** Updates batch and flash action button availability. */
    function syncActions(): void {
        const locked = store.get("conn").state !== "online" || store.get("op") !== "idle";
        const hasCat = Boolean(store.get("catalog") && Object.keys(store.get("catalog")!.rows).length > 0);
        for (const b of allPresetBtns) b.update({ disabled: !hasCat || batchBusy || flashBusy });
        for (const b of allRestoreBtns) b.update({ disabled: !hasCat || batchBusy || flashBusy });
        flashBtn.update({ loading: flashBusy, disabled: locked || flashBusy || batchBusy });
    }

    let lastCapsRev = store.gnssCapsRevision;
    // 报文周期不在 config 里：设备对 gnss.out.* 的回显是一份内容不变的 config，只能当“目录可能变了”的信号。
    let catalogSig: string | undefined;
    let configSig: string | undefined;
    let configRev = -1;
    const sigOf = (pick: (k: string) => boolean): string => {
        const cfg = store.get("config");
        return JSON.stringify(Object.keys(cfg).filter(pick).sort().map((k) => [k, cfg[k]]));
    };
    const refreshForConfig = (fromConfig: boolean): void => {
        if (store.get("conn").state !== "online" || Object.keys(store.get("config")).length === 0) return;
        if (store.configRevision === configRev) return;
        configRev = store.configRevision;
        const gnss = sigOf((k) => k.startsWith("gnss.") && !k.startsWith("gnss.gga_gate."));
        const all = sigOf(() => true);
        const otherOnly = configSig !== undefined && all !== configSig && gnss === catalogSig;
        configSig = all;
        catalogSig = gnss;
        if (!otherOnly) void refreshCatalog(fromConfig);
    };
    scope.add(store.subscribe("conn", (conn) => {
        if (conn.state !== "online") catalogSig = configSig = undefined;
        renderCatalog();
    }));
    scope.add(store.subscribe("op", syncActions));
    scope.add(store.subscribe("caps", () => {
        unsup.clear();
        syncGate();
        if (store.gnssCapsRevision !== lastCapsRev) {
            lastCapsRev = store.gnssCapsRevision;
            if (store.get("conn").state === "online" && configSig !== undefined) void refreshCatalog(false);
        }
    }));
    scope.add(store.subscribe("config", () => {
        syncGate();
        refreshForConfig(true);
    }));
    scope.add(store.subscribe("catalog", renderCatalog));
    scope.add(store.subscribe("pending", () => { syncGate(); syncRowPending(); }));
    watch(ctx, ["status"], syncGate);

    syncGate();
    renderCatalog();
    refreshForConfig(false);
    return host.finish(headerExtra);
}
