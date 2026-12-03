// 电子围栏页（F3b，#/fence）：槽位列表、离线 SVG 预览、属性编辑/删除、报警档案、改动记录与外部修改提示。
import { Lifecycle } from "../core/lifecycle";
import type { AlarmRow, FenceItem, FenceReply } from "../core/protocol";
import type { RequestResult } from "../core/request-queue";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { button, input, select, toggleSwitch } from "../ui/components/controls";
import { badge, emptyState, loadingState, table } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { dialog } from "../ui/components/overlays";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    FENCE_SLOTS, formatLogTime, formatSpan, NO_SLOT, project, slotChanged, utf8Len, validBlink,
} from "./fence-model";
import { actions, addCard, createPageHost, errorText, mono, muted, num, readoutList, stack, swapPanel, watch } from "./p4b-shared";

const NS = "http://www.w3.org/2000/svg";
const W = 320;
const H = 240;
type Form = { name: string; en: number; warn: number; type: number; led: number; beep: number; motor: number };
type Pro = { type: number; mode: number; sound: number; blink: number; motor: number };

/** Builds an SVG element with attributes and optional text. */
function sv(tag: string, attrs: Record<string, string | number>, text?: string): SVGElement {
    const el = document.createElementNS(NS, tag);
    for (const [key, value] of Object.entries(attrs)) el.setAttribute(key, String(value));
    if (text !== undefined) el.textContent = text;
    return el;
}

/** Mounts the electronic fence page. */
export function fencePage(ctx: PageContext): ShellPage {
    const { lang, supported, scope, store, transport } = ctx;
    if (!supported) {
        return { el: h("div", { attrs: { class: "page-stack" } }, [
            emptyState({ lang, title: t(lang, "unsupported"), description: t(lang, "unsupportedHelp") }).el,
        ]) };
    }
    const host = createPageHost(ctx);
    const dom = store.get("caps").fence;
    const caps = typeof dom === "object" && "slots" in dom ? dom : { slots: FENCE_SLOTS, max_points: 40, types: 16, sounds: 1 };
    const L = (key: MessageKey) => t(lang, key);
    const call = (name: string, args?: Record<string, number | string>) =>
        transport.requests.request({ t: "cmd", name, args });
    /** Reports a failed request through toast or the unknown-outcome banner. */
    function fail(res: RequestResult, label: string): string {
        if (res.kind === "error" || res.kind === "rejected") {
            host.notify(label + ": " + errorText(lang, res.err), true);
            return res.err;
        }
        if (res.kind === "unknown") host.unknown(label);
        return res.kind;
    }
    /** Calls a data command and narrows the reply type; undefined on any failure. */
    async function data<T extends FenceReply["t"]>(name: string, args: Record<string, number | string> | undefined,
        type: T): Promise<{ r?: Extract<FenceReply, { t: T }>; err?: string }> {
        const res = await call(name, args);
        if (!host.alive()) return { err: "gone" };
        if (res.kind === "ok" && res.reply.t === type) return { r: res.reply as Extract<FenceReply, { t: T }> };
        return { err: res.kind === "ok" ? "failed" : fail(res, name) };
    }

    // ---- 状态 ----
    let items: (FenceItem | undefined)[] = Array.from({ length: FENCE_SLOTS }, () => undefined);
    let knownSetVer: number | undefined;
    let sel: number | undefined;
    let baseVer = 0;
    let saving = false;
    let openToken = 0;
    let form: Form = { name: "", en: 0, warn: 1, type: 0, led: 0, beep: 0, motor: 0 };
    let nameErr: string | undefined;
    let profile: readonly AlarmRow[] = [];
    let rev: number | undefined;
    let baseRev: number | undefined;
    let knownRev: number | undefined;
    let pro: Pro = { type: 0, mode: 1, sound: 0, blink: -1, motor: 0 };
    let blinkMode = "default";
    let blinkMs = "500";

    // ---- 槽位列表 ----
    const sum = readoutList([L("fxSetVer"), L("mqttW1"), L("fxMain")]);
    const slotBody = h("div");
    let slotScope: Lifecycle | undefined;
    scope.add(() => slotScope?.dispose());
    /** Renders the 10-slot table; empty slots are muted. */
    function renderSlots(): void {
        const s = new Lifecycle();
        const rows = items.map((it, i) => {
            const used = it !== undefined && it.n > 0;
            if (!used) return [num(String(i)), muted(L("cfg_not_found")), "", "", "", "", "", num(String(it?.ver ?? 0)), mono(it?.src ?? "--"), ""];
            const open = button({ label: L("fxView"), variant: sel === i ? "primary" : "secondary", onClick: () => { void openSlot(i); } });
            s.add(open.destroy);
            const outs = [it.led ? L("fxLed") : "", it.beep ? L("fxBeep") : "", it.motor ? L("fxMotor") : ""].filter(Boolean).join(" ") || "--";
            return [num(String(i)), h("strong", { text: it.name ?? "" }),
                it.en ? L("fxOn") : "--",
                it.warn === 2 ? L("fxOut") : L("fxIn"), num(String(it.type ?? 0)), outs, num(String(it.n)),
                num(String(it.ver)), mono(it.src), open.el];
        });
        const tb = table({ label: L("fxSlots"), columns: [L("fxSlot"), L("fxName"), L("fxOn"), L("fxWarn"), L("fxType"),
            L("fxOut3"), L("fxPts"), L("fxVer"), L("fxSrc"), ""], rows, empty: L("cfg_not_found") });
        slotScope = swapPanel(slotBody, slotScope, { el: tb.el, destroy: () => s.dispose() }, host.alive);
    }
    /** Refreshes the header readouts from status.fence. */
    function renderStatus(): void {
        const f = store.get("status").fence;
        const alarm = f?.alarm ?? 0;
        const slot = f?.slot ?? -1;
        const al = f ? ([L("fxA0"), L("fxA1"), L("fxA2")][alarm] ?? String(alarm)) : undefined;
        const nm = items[slot]?.name;
        const main = f ? (slot >= 0 ? "#" + slot + (nm ? " " + nm : "") : "--") : undefined;
        const vals = [f?.set_ver, al, main];
        sum.values.forEach((el, i) => { el.textContent = vals[i] === undefined ? "--" : String(vals[i]); });
        sum.values[1]!.dataset.alarm = String(f?.alarm ?? "");
    }
    /** Loads both list pages; reports external edits to the open slot. */
    async function loadList(): Promise<boolean> {
        const next: (FenceItem | undefined)[] = Array.from({ length: FENCE_SLOTS }, () => undefined);
        let ver: number | undefined;
        for (let page = 0, pages = 1; page < pages; page++) {
            const { r } = await data("fence.list", { page }, "fence.list");
            if (!r) return false;
            pages = r.pages;
            ver = r.set_ver;
            for (const it of r.items) if (it.slot >= 0 && it.slot < FENCE_SLOTS) next[it.slot] = it;
        }
        items = next;
        knownSetVer = ver;
        renderSlots();
        renderStatus();
        if (sel !== undefined && !saving && slotChanged(items[sel], baseVer)) showConflict();
        return true;
    }

    // ---- 预览与编辑 ----
    const svg = sv("svg", { viewBox: "0 0 " + W + " " + H, class: "fx-svg", role: "img", "aria-label": L("fxPrev") }) as SVGSVGElement;
    const previewBody = h("div", { attrs: { class: "pb-s pb-form-pad" } });
    /** Draws the closed polygon, numbered vertices and scale bar offline. */
    function drawPoly(pts: readonly (readonly [number, number])[]): void {
        svg.textContent = "";
        const p = project(pts, W, H, 26);
        if (!p.pts.length) return;
        svg.appendChild(sv("polygon", { points: p.pts.map((q) => q[0].toFixed(1) + "," + q[1].toFixed(1)).join(" "), class: "fx-poly" }));
        p.pts.forEach((q, i) => {
            svg.appendChild(sv("circle", { cx: q[0].toFixed(1), cy: q[1].toFixed(1), r: 2.5, class: "fx-v" }));
            svg.appendChild(sv("text", { x: (q[0] + 4).toFixed(1), y: (q[1] - 4).toFixed(1), class: "fx-n" }, String(i + 1)));
        });
        svg.appendChild(sv("line", { x1: 12, x2: 12 + p.barPx, y1: H - 10, y2: H - 10, class: "fx-bar" }));
        svg.appendChild(sv("text", { x: 12, y: H - 14, class: "fx-n" }, formatSpan(p.barM)));
    }
    const previewNote = muted(L("fxPick"));
    previewBody.append(svg, previewNote);
    svg.style.display = "none";

    /** Builds an external-change banner with Reload / Overwrite actions. */
    function banner(title: string, reload: () => void, over: () => void) {
        const msg = alert({ title, description: L("fxExtD"), tone: "warn" });
        const rl = button({ label: L("fxReload"), onClick: reload });
        const ov = button({ label: L("fxOver"), onClick: () => { over(); box.hidden = true; } });
        const box = stack([msg.el, actions([rl.el, ov.el])], true);
        scope.add(rl.destroy);
        scope.add(ov.destroy);
        return { box, msg, ov };
    }
    const { box: conflictBox, msg: conflict, ov: overBtn } = banner(L("fxExt"),
        () => { if (sel !== undefined) void openSlot(sel); }, () => { if (sel !== undefined && items[sel]) baseVer = items[sel]!.ver; });
    /** Shows the external-change banner for the open slot. */
    function showConflict(): void {
        const gone = sel === undefined || !items[sel] || items[sel]!.n === 0;
        conflict.update({ title: L("fxExt"), description: gone ? L("cfg_not_found") : L("fxExtD"), tone: "warn" });
        overBtn.el.hidden = gone;
        conflictBox.hidden = false;
    }
    const nameFld = input({ label: L("fxName"), value: "", hint: L("fxNameB"), onChange: (v) => { form.name = v; nameErr = undefined; syncForm(); } });
    const enSw = toggleSwitch({ label: L("fxOn"), checked: false, onChange: (c) => { form.en = c ? 1 : 0; } });
    const warnSel = select({ label: L("fxWarn"), value: "1", choices: [{ value: "1", label: L("fxIn") }, { value: "2", label: L("fxOut") }],
        onChange: (v) => { form.warn = Number(v); } });
    const typeSel = select({ label: L("fxType"), value: "0", onChange: (v) => { form.type = Number(v); },
        choices: Array.from({ length: caps.types }, (_u, i) => ({ value: String(i), label: String(i) })) });
    const ledSw = toggleSwitch({ label: L("fxLed"), checked: false, onChange: (c) => { form.led = c ? 1 : 0; } });
    const beepSw = toggleSwitch({ label: L("fxBeep"), checked: false, onChange: (c) => { form.beep = c ? 1 : 0; } });
    const motorSw = toggleSwitch({ label: L("fxMotor"), checked: false, onChange: (c) => { form.motor = c ? 1 : 0; } });
    const saveBtn = button({ label: L("cfgSave"), variant: "primary", icon: "check", onClick: () => { void saveSlot(); } });
    const delDlg = dialog({ title: L("fxDelT"), description: L("fxDelD"), cancel: L("cancel"), confirm: L("fxDel"), danger: true,
        onConfirm: () => { void deleteSlot(); } });
    const delBtn = button({ label: L("fxDel"), variant: "danger", onClick: () => delDlg.open() });
    host.overlays.appendChild(delDlg.el);
    for (const c of [nameFld, enSw, warnSel, typeSel, ledSw, beepSw, motorSw, saveBtn, delDlg, delBtn]) scope.add(c.destroy!);
    const formBox = stack([conflictBox, nameFld.el, warnSel.el, typeSel.el, h("div", { attrs: { class: "fx-sw" } }, [enSw.el, ledSw.el, beepSw.el, motorSw.el]),
        actions([saveBtn.el, delBtn.el])], true);
    /** Pushes the form model into the controls. */
    function syncForm(): void {
        nameFld.update({ value: form.name, error: nameErr ?? (utf8Len(form.name) >= 1 && utf8Len(form.name) <= 16 ? undefined : L("fxNameB")) });
        enSw.update({ checked: form.en === 1 });
        warnSel.update({ value: String(form.warn) });
        typeSel.update({ value: String(form.type) });
        ledSw.update({ checked: form.led === 1 });
        beepSw.update({ checked: form.beep === 1 });
        motorSw.update({ checked: form.motor === 1 });
    }
    /** Shows or hides the editor and preview for the current selection. */
    function showSlot(visible: boolean): void {
        formBox.hidden = !visible;
        svg.style.display = visible ? "" : "none";
        previewNote.hidden = visible;
    }
    /** Reads all polygon pages, records the slot version and fills the editor. */
    async function openSlot(i: number): Promise<void> {
        const token = ++openToken;
        sel = i;
        conflictBox.hidden = true;
        showSlot(true);
        svg.textContent = "";
        previewNote.hidden = false;
        previewNote.textContent = "…";
        renderSlots();
        const pts: (readonly [number, number])[] = [];
        let ver = -1;
        for (let page = 0, pages = 1; page < pages; page++) {
            const { r, err } = await data("fence.get", { slot: i, page }, "fence.get");
            if (token !== openToken || !host.alive()) return;
            if (!r || (page > 0 && r.ver !== ver)) {
                if (err === "not_found") void loadList();
                sel = undefined;
                showSlot(false);
                previewNote.textContent = L("fxPick");
                renderSlots();
                return;
            }
            pages = r.pages;
            ver = r.ver;
            pts.push(...r.pts);
        }
        if (items[i]?.ver !== ver) await loadList();
        if (token !== openToken || !host.alive()) return;
        const it = items[i];
        if (!it || it.n === 0) { sel = undefined; showSlot(false); previewNote.textContent = L("cfg_not_found"); renderSlots(); return; }
        baseVer = ver;
        form = { name: it.name || "", en: it.en || 0, warn: it.warn || 1, type: it.type || 0, led: it.led || 0, beep: it.beep || 0, motor: it.motor || 0 };
        nameErr = undefined;
        previewNote.hidden = true;
        syncForm();
        drawPoly(pts);
    }
    /** Patches the open slot; the device never rejects on version, so this is an explicit overwrite. */
    async function saveSlot(): Promise<void> {
        if (sel === undefined || saving) return;
        if (utf8Len(form.name) < 1 || utf8Len(form.name) > 16) { syncForm(); return; }
        saving = true;
        saveBtn.update({ loading: true });
        const slot = sel;
        const res = await call("fence.patch", { slot, ...form });
        saving = false;
        if (!host.alive()) return;
        saveBtn.update({ loading: false });
        if (res.kind === "ok" && res.reply.t === "ack") {
            baseVer = res.reply.ver || baseVer;
            knownSetVer = res.reply.set_ver || knownSetVer;
            conflictBox.hidden = true;
            host.notify(L("cfgSave") + ": " + t(lang, "saved"));
            await loadList();
            void loadLog();
            return;
        }
        const err = fail(res, L("cfgSave"));
        if (err === "dup_name") { nameErr = errorText(lang, err); syncForm(); }
        if (err === "not_found") void loadList().then(() => { if (sel === slot) showConflict(); });
    }
    /** Deletes the open slot after confirmation. */
    async function deleteSlot(): Promise<void> {
        if (sel === undefined) return;
        const slot = sel;
        saving = true;
        const res = await call("fence.del", { slot });
        saving = false;
        if (!host.alive()) return;
        if (res.kind === "ok") {
            sel = undefined;
            openToken++;
            showSlot(false);
            previewNote.textContent = L("fxPick");
            host.notify(L("fxDel") + ": " + t(lang, "saved"));
        } else fail(res, L("fxDel"));
        await loadList();
        void loadLog();
    }

    // ---- 报警档案 ----
    const proTypeSel = select({ label: L("fxType"), value: "0", onChange: (v) => { pro.type = Number(v); fillPro(); },
        choices: Array.from({ length: caps.types }, (_u, i) => ({ value: String(i), label: String(i) })) });
    const proModeSel = select({ label: L("mode"), value: "1", onChange: (v) => { pro.mode = Number(v); },
        choices: (["outOff", "fxM1", "fxM2", "fxM3"] as const).map((k, i) => ({ value: String(i), label: L(k) })) });
    const proSoundSel = select({ label: L("fxSound"), value: "0", onChange: (v) => { pro.sound = Number(v); },
        choices: Array.from({ length: Math.max(caps.sounds, 1) }, (_u, i) => ({ value: String(i), label: String(i) })) });
    const blinkSel = select({ label: L("fxBlink"), value: "default", onChange: (v) => { blinkMode = v; syncPro(); },
        choices: [{ value: "default", label: L("outDef") }, { value: "steady", label: L("fxBS") }, { value: "custom", label: L("fxBC") }] });
    const blinkInp = input({ label: L("fxBMs"), value: "500", type: "number", onChange: (v) => { blinkMs = v; syncPro(); } });
    const proMotorSw = toggleSwitch({ label: L("fxMotor"), checked: false, onChange: (c) => { pro.motor = c ? 1 : 0; } });
    const proSave = button({ label: L("cfgSave"), variant: "primary", icon: "check", onClick: () => { void saveProfile(); } });
    const { box: proBanner } = banner(L("fxExt"), () => { baseRev = rev; proBanner.hidden = true; fillPro(); }, () => { baseRev = rev; });
    for (const c of [proTypeSel, proModeSel, proSoundSel, blinkSel, blinkInp, proMotorSw, proSave]) scope.add(c.destroy);
    const revText = muted("");
    /** Returns the blink_ms the form currently describes (NaN while the custom field is blank). */
    const blinkValue = (): number => blinkMode === "default" ? -1 : blinkMode === "steady" ? 0 : blinkMs.trim() === "" ? NaN : Number(blinkMs);
    /** Pushes the profile form model into the controls. */
    function syncPro(): void {
        proTypeSel.update({ value: String(pro.type) });
        proModeSel.update({ value: String(pro.mode) });
        proSoundSel.update({ value: String(pro.sound) });
        blinkSel.update({ value: blinkMode });
        blinkInp.el.hidden = blinkMode !== "custom";
        blinkInp.update({ value: blinkMs, error: blinkMode === "custom" && !validBlink(blinkValue()) ? L("fxBBad") : undefined });
        proMotorSw.update({ checked: pro.motor === 1 });
        revText.textContent = L("fxRev") + ": " + (rev ?? "--");
    }
    /** Loads the selected type's row into the form. */
    function fillPro(): void {
        const row = profile[pro.type];
        if (row) {
            pro = { type: pro.type, mode: row[0], sound: row[1], blink: row[2], motor: row[3] };
            blinkMode = row[2] < 0 ? "default" : row[2] === 0 ? "steady" : "custom";
            if (row[2] > 0) blinkMs = String(row[2]);
        }
        syncPro();
    }
    /** Loads the whole profile table; flags an external revision change. */
    async function loadProfile(): Promise<boolean> {
        const { r } = await data("alarm.profile.get", undefined, "alarm.profile");
        if (!r) return false;
        profile = r.items;
        const first = baseRev === undefined;
        const external = !first && !saving && r.rev !== baseRev;
        rev = knownRev = r.rev;
        if (first) { baseRev = r.rev; fillPro(); }
        syncPro();
        if (external) proBanner.hidden = false;
        return true;
    }
    /** Saves one type's profile and records the new revision. */
    async function saveProfile(): Promise<void> {
        if (saving) return;
        const blink = blinkValue();
        if (!validBlink(blink)) { syncPro(); return; }
        saving = true;
        proSave.update({ loading: true });
        const res = await call("alarm.profile.set", { type: pro.type, mode: pro.mode, sound: pro.sound, blink_ms: blink, motor: pro.motor });
        saving = false;
        if (!host.alive()) return;
        proSave.update({ loading: false });
        if (res.kind === "ok" && res.reply.t === "ack") {
            host.notify(L("cfgSave") + ": " + t(lang, "saved"));
            baseRev = res.reply.rev || baseRev;
            await loadProfile();
            baseRev = rev;
            proBanner.hidden = true;
            void loadLog();
        } else fail(res, L("cfgSave"));
    }
    addCard(ctx, host.controls, "fx-sl", L("fxSlots"), "shield-check", stack([sum.el, slotBody]), { flush: true });
    const edit = h("div", { attrs: { class: "pb-two" } });
    addCard(ctx, edit, "fx-pv", L("fxPrev"), "map-pin", previewBody);
    addCard(ctx, edit, "fx-ed", L("fxEdit"), "sliders-horizontal", h("div", { attrs: { class: "pb-form-pad pb-s" } }, [formBox]));
    host.controls.appendChild(edit);
    addCard(ctx, host.controls, "fx-pr", L("fxPro"), "sliders-horizontal", h("div", { attrs: { class: "pb-form-pad pb-s" } }, [
        proBanner, h("div", { attrs: { class: "pb-fg" } }, [proTypeSel.el, proModeSel.el, proSoundSel.el, blinkSel.el, blinkInp.el, proMotorSw.el]),
        revText, actions([proSave.el])]));

    // ---- 改动记录 ----
    const logBody = h("div");
    let logScope: Lifecycle | undefined;
    scope.add(() => logScope?.dispose());
    /** Loads fence.log and renders newest first; code 9 is highlighted. */
    async function loadLog(): Promise<void> {
        const { r } = await data("fence.log", undefined, "fence.log");
        if (!r) return;
        const rows = [...r.items].reverse().map((x) => [num(formatLogTime(x[0], x[1])), mono(x[1]), mono(x[2]), mono(x[3]),
            num(x[4] === NO_SLOT ? L("fxAll") : String(x[4])), num(String(x[5])),
            x[6] === 9 ? badge({ text: L("fxConf") + " 9", tone: "danger", shape: "dash" }).el : num(String(x[6]))]);
        logScope = swapPanel(logBody, logScope, table({ label: L("fxLog"), columns: [L("fxLogT"), L("fxLogS"), L("fxLogW"), L("fxLogOp"),
            L("fxSlot"), L("fxVer"), L("fxLogC")], rows, empty: L("cfg_not_found") }), host.alive);
    }
    const logRefresh = button({ label: L("cfgRef"), icon: "refresh-cw", onClick: () => { void loadLog(); } });
    scope.add(logRefresh.destroy);
    addCard(ctx, host.controls, "fx-lg", L("fxLog"), "list", logBody, { actions: logRefresh.el, flush: true });

    // ---- 加载与外部变化 ----
    /** Loads list, profile and log; resets the open editor after a new session. */
    function loadAll(): void {
        openToken++;
        sel = undefined;
        baseRev = undefined;
        showSlot(false);
        void loadList();
        void loadProfile();
        void loadLog();
    }
    watch(ctx, ["status"], () => {
        renderStatus();
        const f = store.get("status").fence;
        if (!f || saving) return;
        if (knownSetVer !== undefined && f.set_ver !== knownSetVer) {
            knownSetVer = f.set_ver;
            void loadList();
            void loadLog();
        }
        if (knownRev !== undefined && f.profile_rev !== knownRev) {
            knownRev = f.profile_rev;
            void loadProfile();
            void loadLog();
        }
    });
    watch(ctx, ["hello"], loadAll);
    renderSlots();
    syncForm();
    syncPro();
    renderStatus();
    showSlot(false);
    if (store.get("conn").state === "online") loadAll();
    return host.finish();
}
