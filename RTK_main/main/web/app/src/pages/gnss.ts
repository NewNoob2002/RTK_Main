// GNSS 页面：模块只读信息、定位速率、星座开关与截止仰角（FM-07–09、FM-14–19）。
import type { Lifecycle } from "../core/lifecycle";
import { t } from "../i18n";
import { capOptions, configBool, configString } from "../services/config-service";
import { segmentedControl, toggleSwitch } from "../ui/components/controls";
import { alert } from "../ui/components/feedback";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    addCard, capOn, createCapStepper, createDraftBanners, createPageHost, headerBadge, muted, readoutList, setTexts,
    stack, stateBadge, swapPanel, watch,
} from "./p4b-shared";

const CONSTS = [["gnss.const.gps", "GPS"], ["gnss.const.bds", "BeiDou"], ["gnss.const.glo", "GLONASS"], ["gnss.const.gal", "Galileo"]] as const;
const KEYS = ["gnss.rate", "gnss.cutoff", ...CONSTS.map(([k]) => k)];

/** Mounts the GNSS status and receiver configuration page. */
export function gnssPage(ctx: PageContext): ShellPage {
    const { lang, scope, store } = ctx;
    const host = createPageHost(ctx);
    const unsup = new Set<string>();

    const modBadge = headerBadge();
    const failAlert = alert({ title: t(lang, "moduleFailure"), tone: "danger" });
    failAlert.el.hidden = true;
    const info = readoutList([t(lang, "moduleState"), t(lang, "model"), t(lang, "receiverFirmware"), t(lang, "observedRate")]);

    const rateBox = h("div");
    let rateScope: Lifecycle | undefined;
    let rateSig = "";
    let rateCtl: ReturnType<typeof segmentedControl> | undefined;
    scope.add(() => rateScope?.dispose());

    const constGrid = h("div", { attrs: { class: "pb-c" } });
    const constEmpty = muted(t(lang, "notSupported"), true);
    const send = async (key: string, label: string, value: string) => {
        await host.setKey(key, label, value, () => { unsup.add(key); syncSettings(); });
        if (!host.alive()) return;
        syncSettings();
    };
    const constCtls = CONSTS.map(([key, label]) => {
        const sw = toggleSwitch({ label, checked: false, onChange: (c) => { void send(key, label, c ? "1" : "0"); } });
        scope.add(sw.destroy);
        constGrid.appendChild(sw.el);
        return { key, sw };
    });
    const cutoff = createCapStepper(ctx, {
        key: "gnss.cutoff", label: t(lang, "gnssCut"), min: 0, max: 90, unit: "°", alive: host.alive,
        onCommit: (v) => { void send("gnss.cutoff", t(lang, "gnssCut"), String(v)); },
    });

    const grid = h("div", { attrs: { class: "pb-two" } });
    host.controls.appendChild(createDraftBanners(ctx, KEYS));
    addCard(ctx, grid, "g-rx", t(lang, "receiver"), "cpu", stack([failAlert.el, info.el]), { status: modBadge.el });
    addCard(ctx, grid, "g-rt", t(lang, "gnssRate"), "activity", rateBox);
    addCard(ctx, grid, "g-cn", t(lang, "gnssCon"), "crosshair", stack([constGrid, constEmpty]));
    addCard(ctx, grid, "g-cu", t(lang, "gnssCut"), "sliders-horizontal", cutoff.el);
    host.controls.appendChild(grid);

    /** Updates read-only GNSS module telemetry. */
    function syncStatus(): void {
        const g = store.get("status").gnss;
        modBadge.update(stateBadge(lang, g?.state, "running"));
        failAlert.el.hidden = g?.state !== "failed";
        setTexts(info.values, [g?.state, g?.model, g?.fw, typeof g?.hz === "number" && g.hz >= 0 ? g.hz + " Hz" : undefined]);
    }

    /** Synchronizes caps-driven GNSS controls and per-control pending states. */
    function syncSettings(): void {
        if (!host.alive()) return;
        const caps = store.get("caps");
        const pending = store.get("pending");
        const rates = capOptions(caps, "gnss.rate");
        const sig = rates.join(",");
        if (sig !== rateSig) {
            rateSig = sig;
            if (!rates.length) { rateScope?.dispose(); rateScope = undefined; rateCtl = undefined; rateBox.textContent = ""; rateBox.appendChild(muted(t(lang, "notSupported"))); }
            else {
                rateCtl = segmentedControl({
                    label: t(lang, "gnssRate"), value: configString(store.displayValue("gnss.rate")) ?? "",
                    choices: rates.map((v) => ({ value: v, label: v + " Hz" })),
                    onChange: (v) => { void send("gnss.rate", t(lang, "gnssRate"), v); },
                });
                rateScope = swapPanel(rateBox, rateScope, rateCtl, host.alive);
            }
        }
        rateCtl?.update({
            value: configString(store.displayValue("gnss.rate")) ?? "",
            pending: Boolean(pending["gnss.rate"]), disabled: unsup.has("gnss.rate"),
        });

        let shown = 0;
        for (const c of constCtls) {
            const ok = capOn(caps, c.key);
            c.sw.el.hidden = !ok;
            if (!ok) continue;
            shown++;
            c.sw.update({
                checked: configBool(store.displayValue(c.key)) === true,
                pending: Boolean(pending[c.key]), disabled: unsup.has(c.key),
            });
        }
        constGrid.hidden = shown === 0;
        constEmpty.hidden = shown > 0;
        cutoff.sync(unsup.has("gnss.cutoff"));
    }

    scope.add(store.subscribe("status", syncStatus));
    scope.add(store.subscribe("caps", () => { unsup.clear(); syncSettings(); }));
    watch(ctx, ["config", "pending", "conn"], syncSettings);
    syncStatus();
    syncSettings();
    return host.finish();
}
