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
import type { Language } from "../core/store";
import type { StatusGroups } from "../core/protocol";
import type { BadgeState } from "../ui/components/display";
import type { MessageKey } from "../i18n/en";
import {
    addCard, capOn, createPageHost, headerBadge, mono, muted, readoutList, setTexts, stack, watch,
} from "./p4b-shared";

const MAX_WL = 4;

type SpeakerStatus = NonNullable<StatusGroups["spk"]>;

const LINK_TEXT: Readonly<Record<string, MessageKey>> = {
    none: "spkLinkNone", offline: "spkLinkOff", v1: "spkLinkV1", v2: "spkLinkV2",
};
const STATE_TEXT: Readonly<Record<string, MessageKey>> = {
    idle: "spkStIdle", ringing: "spkStRing", muted: "spkStMuted", testing: "spkStTest",
};
const SRC_TEXT: Readonly<Record<string, MessageKey>> = {
    speaker: "spkSrcSpk", p2_pending: "spkSrcPend", p2_acked: "spkSrcAck", unknown: "spkSrcUnk",
};

/** Maps the speaker link to a header badge. */
export function speakerBadge(lang: Language, link: string | undefined): BadgeState {
    const key = link ? LINK_TEXT[link] : undefined;
    if (!key) return { text: "--", shape: "dash" };
    if (link === "v2") return { text: t(lang, key), tone: "primary", shape: "check" };
    if (link === "v1") return { text: t(lang, key), tone: "warn", shape: "ring" };
    if (link === "offline") return { text: t(lang, key), tone: "danger", shape: "dash" };
    return { text: t(lang, key), shape: "dash" };
}

/** Formats speaker readouts in display order; undefined renders as the missing placeholder. */
export function speakerReadouts(lang: Language, s: SpeakerStatus | undefined): (string | undefined)[] {
    if (!s) return [];
    const flags = [
        s.chg === true ? t(lang, "spkChg") : undefined,
        s.usb === true ? t(lang, "spkUsb") : s.usb === false ? t(lang, "spkBat") : undefined,
        s.low === true ? t(lang, "spkLow") : undefined,
        s.amp_fault === true ? t(lang, "spkAmp") : undefined,
    ].filter((v): v is string => v !== undefined);
    const p = s.params;
    const onOff = (v: number | undefined) => v === undefined ? "--" : t(lang, v ? "spkOn" : "spkOff");
    const lostVol = p?.lost_volume === undefined ? "--" : p.lost_volume === 255 ? t(lang, "spkSame") : p.lost_volume + "%";
    const lostTone = p?.lost_tone === undefined ? "--" : p.lost_tone === 255 ? t(lang, "spkSilent") : String(p.lost_tone);
    const online = s.link === "v1" || s.link === "v2";
    return [
        s.link && LINK_TEXT[s.link] ? t(lang, LINK_TEXT[s.link]!) : undefined,
        s.mac && s.mac !== "00:00:00:00:00:00" ? s.mac : undefined,
        s.fw || undefined,
        s.sn || undefined,
        s.pn || undefined,
        s.hw || undefined,
        s.provisioned === undefined ? undefined : t(lang, s.provisioned ? "spkProvYes" : "spkProvNo"),
        s.batt !== undefined ? s.batt + "%" : undefined,
        flags.length ? flags.join(", ") : undefined,
        s.state && STATE_TEXT[s.state] ? t(lang, STATE_TEXT[s.state]!) : undefined,
        online ? (s.level ?? 0) + " / " + (s.sound !== undefined ? s.sound : "--") : undefined,
        s.hb_age_s !== undefined ? s.hb_age_s + " s" : undefined,
        s.params_src && SRC_TEXT[s.params_src] ? t(lang, SRC_TEXT[s.params_src]!) : undefined,
        p?.volume !== undefined ? p.volume + "%" : undefined,
        p ? [p.level1, p.level2, p.level3].map((v) => v ?? "--").join(" / ") : undefined,
        p?.mute_s !== undefined ? p.mute_s + " s" : undefined,
        p ? lostTone + " / " + (p.delay_s ?? "--") + " s / " + lostVol : undefined,
        p ? onOff(p.led) + " / " + onOff(p.vibrate) : undefined,
    ];
}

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

    // 外置报警器：只读状态卡（ws-protocol.md §11），不提供设置控件。
    const spkBadge = headerBadge();
    const spkInfo = readoutList([
        t(lang, "spkLink"), t(lang, "spkMac"), t(lang, "spkFw"), t(lang, "spkSn"), t(lang, "spkPn"),
        t(lang, "spkHw"), t(lang, "spkProv"), t(lang, "spkBatt"),
        t(lang, "spkPower"), t(lang, "spkState"), t(lang, "spkOut"), t(lang, "spkHb"), t(lang, "spkSrc"),
        t(lang, "spkVol"), t(lang, "spkTones"), t(lang, "spkMute"), t(lang, "spkLost"), t(lang, "spkLedVib"),
    ]);
    const spkUnavailable = muted(t(lang, "unavailable"), true);
    const spkCard = addCard(ctx, host.controls, "b-spk", t(lang, "spkTitle"), "bluetooth",
        stack([spkInfo.el, spkUnavailable, muted(t(lang, "spkNote"))]), { status: spkBadge.el });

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

    /** Updates the read-only speaker card from `status.spk`. */
    function syncSpeaker(): void {
        const spk = store.get("status").spk;
        spkBadge.update(speakerBadge(lang, spk?.link));
        spkInfo.el.hidden = !spk;
        spkUnavailable.hidden = Boolean(spk);
        if (spk) setTexts(spkInfo.values, speakerReadouts(lang, spk));
    }

    /** Synchronizes whitelist table, Add form and pairing toggle. */
    function sync(): void {
        if (!host.alive()) return;
        syncSpeaker();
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
