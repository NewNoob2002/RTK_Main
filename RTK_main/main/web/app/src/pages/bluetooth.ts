// Bluetooth 页面：白名单增删（MAC 校验、上限 4）与配对窗口（FM-72–75）。
import { Lifecycle } from "../core/lifecycle";
import { t } from "../i18n";
import { configBool, formatMacInput, isValidMac } from "../services/config-service";
import { button, input, toggleSwitch } from "../ui/components/controls";
import { table } from "../ui/components/display";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import { addCard, capOn, createPageHost, headerBadge, mono, muted, stack, watch } from "./p4b-shared";

const MAX_WL = 4;

/** Mounts the Bluetooth whitelist and pairing window page. */
export function bluetoothPage(ctx: PageContext): ShellPage {
    const { lang, scope, store } = ctx;
    const host = createPageHost(ctx);

    const countBadge = headerBadge();
    const listWrap = h("div");
    let listScope: Lifecycle | undefined;
    let listSig = "";
    scope.add(() => listScope?.dispose());

    const macFld = input({ label: t(lang, "btMac"), hint: t(lang, "btInH"), value: "" });
    scope.add(macFld.destroy);
    const macInp = macFld.el.querySelector("input")!;
    macInp.maxLength = 17;
    macInp.autocomplete = "off";

    let macVal = "";
    let macErr: string | undefined;
    const addBtn = button({ label: t(lang, "btAdd"), variant: "primary", onClick: () => { void addMac(); } });
    scope.add(addBtn.destroy);
    listen(scope, macInp, "input", () => {
        macVal = formatMacInput(macInp.value);
        macInp.value = macVal;
        macErr = macVal.length === 17 && !isValidMac(macVal) ? t(lang, "btBad") : undefined;
        sync();
    });
    listen(scope, macInp, "keydown", (e) => {
        if (e instanceof KeyboardEvent && e.key === "Enter") { e.preventDefault(); void addMac(); }
    });

    const fullNote = muted(t(lang, "btFull"), true);
    const addBox = h("div", { attrs: { class: "pb-s pb-form-pad" } }, [
        h("div", { attrs: { class: "pb-i" } }, [macFld.el, addBtn.el]), fullNote,
    ]);

    let pairUnsupErr = false;
    const pairSw = toggleSwitch({ label: t(lang, "btPrOn"), checked: false, onChange: (c) => {
        void host.setKey("bt.pair_next", t(lang, "btPr"), c ? "1" : "0", () => {
            pairUnsupErr = true;
            sync();
        }).then(() => { if (host.alive()) sync(); });
    } });
    scope.add(pairSw.destroy);
    const pairUnsup = muted(t(lang, "notSupported"), true);

    const split = h("div", { attrs: { class: "pb-split" } });
    addCard(ctx, split, "b-wl", t(lang, "btWl"), "bluetooth", h("div", {}, [listWrap, addBox]),
        { status: countBadge.el, flush: true });
    addCard(ctx, split, "b-pr", t(lang, "btPr"), "bluetooth", stack([pairSw.el, pairUnsup]));
    host.controls.appendChild(split);

    /** Validates capacity, format and duplicates before sending bt.wl.add. */
    async function addMac(): Promise<void> {
        const wl = store.get("status").bt?.whitelist ?? [];
        if (wl.length >= MAX_WL) { macErr = t(lang, "btFull"); sync(); return; }
        macVal = formatMacInput(macInp.value);
        if (!isValidMac(macVal)) { macErr = t(lang, "btBad"); sync(); return; }
        if (wl.some((x) => x.toUpperCase() === macVal)) { macErr = t(lang, "btDup"); host.notify(macErr, true); sync(); return; }
        macErr = undefined;
        sync();
        const res = await host.setKey("bt.wl.add", macVal, macVal);
        if (!host.alive()) return;
        if (res.kind === "ok") { macVal = ""; macInp.value = ""; }
        sync();
    }

    /** Synchronizes whitelist table, Add form and pairing toggle. */
    function sync(): void {
        if (!host.alive()) return;
        const caps = store.get("caps");
        const pending = store.get("pending");
        const wl = store.get("status").bt?.whitelist;
        const delPending = Boolean(pending["bt.wl.del"]);
        const canDel = capOn(caps, "bt.wl.del");
        countBadge.update(wl
            ? { text: wl.length + " / " + MAX_WL, tone: wl.length >= MAX_WL ? "warn" : "info", shape: "dot" }
            : { text: "--", shape: "dash" });

        const sig = JSON.stringify(wl ?? null) + "|" + delPending + "|" + canDel;
        if (sig !== listSig) {
            listSig = sig;
            listScope?.dispose();
            listScope = new Lifecycle();
            listWrap.textContent = "";
            if (!wl) listWrap.appendChild(h("div", { attrs: { class: "pb-form-pad" } }, [muted(t(lang, "unavailable"))]));
            else {
                const rows = wl.map((mac) => {
                    const rm = button({ label: t(lang, "btRm"), variant: "danger", pending: delPending, disabled: !canDel,
                        onClick: () => { void host.setKey("bt.wl.del", mac, mac).then(() => { if (host.alive()) sync(); }); } });
                    rm.el.setAttribute("aria-label", t(lang, "btRm") + " " + mac);
                    listScope!.add(rm.destroy);
                    return [mono(mac), rm.el];
                });
                listWrap.appendChild(table({ label: t(lang, "btWl"), columns: [t(lang, "btMac"), t(lang, "btAct")], rows, empty: t(lang, "btEmp") }).el);
            }
        }

        const addPend = Boolean(pending["bt.wl.add"]);
        const full = Boolean(wl && wl.length >= MAX_WL);
        addBox.hidden = !capOn(caps, "bt.wl.add");
        fullNote.hidden = !full;
        macFld.update({ value: macVal, error: macErr, disabled: full, pending: addPend });
        addBtn.update({ pending: addPend, disabled: full || !macVal });

        const pairOk = capOn(caps, "bt.pair_next");
        pairSw.el.hidden = !pairOk;
        pairUnsup.hidden = pairOk;
        if (pairOk) {
            pairSw.update({
                checked: configBool(store.displayValue("bt.pair_next")) === true,
                pending: Boolean(pending["bt.pair_next"]),
                disabled: pairUnsupErr,
            });
        }
    }

    scope.add(store.subscribe("caps", () => { pairUnsupErr = false; sync(); }));
    watch(ctx, ["status", "config", "pending", "conn"], sync);
    sync();
    return host.finish();
}
