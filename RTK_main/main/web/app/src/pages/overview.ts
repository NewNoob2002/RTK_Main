// 概览只订阅已确认的接收机状态；缺失字段不显示占位数值。
import type { Lifecycle } from "../core/lifecycle";
import type { Language, Store } from "../core/store";
import { t } from "../i18n";
import { badge, card, type BadgeState } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { h } from "../ui/dom";
import { correctionView, fixBadge, gateState, knownFix } from "../ui/receiver-status";
import type { ShellPage } from "../ui/shell";
import { formatKb, formatUptime, readoutList } from "./p4b-shared";

export const OVERVIEW_CARDS = ["corrections", "cellular", "device"] as const;

/** Formats horizontal accuracy per FM-12 thresholds, returning empty when missing. */
function formatHacc(mm?: number): { num: string; unit: string } | undefined {
    if (mm === undefined || mm < 0) return undefined;
    return mm >= 1000
        ? { num: (mm / 1000).toFixed(2), unit: " m" }
        : { num: String(mm), unit: " mm" };
}

/** Sets a readout row's text and hides the row when the value is absent. */
function setOptionalRow(row: HTMLElement, dd: HTMLElement, value: string | number | undefined): void {
    const empty = value === undefined || value === "";
    row.hidden = empty;
    if (empty) return;
    const text = String(value);
    if (dd.textContent !== text) dd.textContent = text;
}

/** Builds a solution strip metric tile that hides automatically when its value is missing. */
function metricTile(label: string, valueId?: string, sub?: string) {
    const numEl = h("span");
    const unitEl = h("span", { attrs: { class: "solution-unit" } });
    const val = h("span", { attrs: { class: "solution-value", id: valueId } }, [numEl, unitEl]);
    const subEl = h("span", { text: sub, attrs: { class: "solution-sub", hidden: !sub } });
    const el = h("div", { attrs: { class: "solution-cell", hidden: true } }, [
        h("span", { text: label, attrs: { class: "solution-label" } }),
        val, subEl,
    ]);
    return {
        el,
        update(num?: string, unit = "", nextSub?: string): void {
            el.hidden = !num;
            if (!num) return;
            if (numEl.textContent !== num) numEl.textContent = num;
            if (unitEl.textContent !== unit) unitEl.textContent = unit;
            if (nextSub !== undefined) {
                subEl.hidden = !nextSub;
                if (subEl.textContent !== nextSub) subEl.textContent = nextSub;
            }
        },
    };
}

/** Mounts the read-only overview page including its header metadata subtitle. */
export function overviewPage(store: Store, lang: Language, scope: Lifecycle): ShellPage {
    const unavailable = t(lang, "unavailable");
    const headerMeta = h("span", { attrs: { class: "page-meta", hidden: true } });

    const solution = badge(fixBadge(lang));
    solution.el.classList.add("badge-solid");
    const fixValidity = h("span", { attrs: { class: "solution-sub", id: "fix-validity", hidden: true } });
    const fixCell = h("div", { attrs: { class: "solution-cell solution-cell-fix", id: "overview-fix" } }, [
        h("span", { text: t(lang, "positioning"), attrs: { class: "solution-label" } }),
        solution.el,
        fixValidity,
    ]);
    const satsTile = metricTile(t(lang, "satsUsed"));
    const haccTile = metricTile(t(lang, "hacc"), "hacc");
    const rateTile = metricTile(t(lang, "observedRate"));
    const corrTile = metricTile(t(lang, "corrections"));
    // 差分格显示来源名称（文字），用较小字号避免在宽屏换行。
    corrTile.el.classList.add("solution-cell-text");
    const strip = h("section", { attrs: { class: "solution-strip", "aria-label": t(lang, "positioning") } }, [
        fixCell, satsTile.el, haccTile.el, rateTile.el, corrTile.el,
    ]);

    const failure = alert({ title: t(lang, "moduleFailure"), tone: "danger" });
    failure.el.hidden = true;

    const corrMeta = h("span", { attrs: { class: "card-meta", hidden: true } });
    // 行顺序：0 当前来源 1 差分龄期 2 4G NTRIP 3 挂载点 4 GGA 门控 5 最少卫星
    const corrList = readoutList([
        t(lang, "corrSrc"), t(lang, "corrAge"), "4G NTRIP", t(lang, "ntripM"), t(lang, "ggaGate"), t(lang, "minSatellites"),
    ]);
    corrList.values[3]!.classList.add("pb-m");
    const srcBadge = badge({ text: unavailable, shape: "dash" });
    const ntripBadge = badge({ text: unavailable, shape: "dash" });
    const ggaBadge = badge({ text: unavailable, shape: "dash" });
    corrList.values[0]!.appendChild(srcBadge.el);
    corrList.values[2]!.appendChild(ntripBadge.el);
    corrList.values[4]!.appendChild(ggaBadge.el);
    const corrLink = h("a", { text: t(lang, "configureCorrection"), attrs: { class: "card-footer-link", href: "#/ntrip", hidden: true } });
    // 卡片折叠控制外层 footer，能力守卫只控制内层链接；两者分层，展开卡片不会露出被能力排除的入口（审查 R1C #9）。
    const corrFooter = h("div", { attrs: { class: "card-footer-wrap" } }, [corrLink]);

    const cellMeta = h("span", { attrs: { class: "card-meta", hidden: true } });
    const cellList = readoutList([t(lang, "netPh"), "CSQ", "IP", "APN"]);
    cellList.values[2]!.classList.add("pb-m");
    const cellBadge = badge({ text: unavailable, shape: "dash" });
    const pendBadge = badge({ text: t(lang, "enablePending"), tone: "warn", shape: "ring" });
    pendBadge.el.hidden = true;
    cellList.values[0]!.appendChild(cellBadge.el);
    cellList.values[0]!.appendChild(pendBadge.el);

    const devMeta = h("span", { attrs: { class: "card-meta", hidden: true } });
    const devList = readoutList([
        t(lang, "firmware"), t(lang, "model"), t(lang, "moduleState"), t(lang, "receiverFirmware"),
        t(lang, "serial"), t(lang, "uptime"), t(lang, "freeHeap"), t(lang, "sysBluetooth"), t(lang, "mode"),
    ]);
    devList.values[4]!.classList.add("pb-m");
    devList.values[7]!.classList.add("pb-m");
    const modStateBadge = badge({ text: unavailable, shape: "dash" });
    devList.values[2]!.appendChild(modStateBadge.el);

    const [correctionsId, cellularId, deviceId] = OVERVIEW_CARDS;
    const panels = [
        card({ title: t(lang, "corrections"), icon: "radio-tower", meta: corrMeta, footer: corrFooter,
            memory: { store, id: correctionsId }, body: corrList.el }),
        card({ title: t(lang, "cellular"), icon: "signal", meta: cellMeta,
            memory: { store, id: cellularId }, body: cellList.el }),
        card({ title: t(lang, "device"), icon: "cpu", meta: devMeta,
            memory: { store, id: deviceId }, body: devList.el }),
    ];
    for (const panel of panels) if (panel.destroy) scope.add(panel.destroy);

    /** Reads only live confirmed state and hides metrics/rows whose fields are absent. */
    function update(): void {
        const online = store.get("conn").state === "online";
        const status = store.get("status");
        const config = online ? store.get("config") : {};
        const { gnss, dev } = status;
        const hello = store.get("hello");
        const caps = store.get("caps");
        const hasCellular = Object.prototype.hasOwnProperty.call(caps, "net.enable") && caps["net.enable"] !== false;

        const metaParts = [gnss?.model, gnss?.hz !== undefined && gnss.hz >= 0 ? gnss.hz + " Hz" : ""].filter(Boolean);
        headerMeta.hidden = metaParts.length === 0;
        headerMeta.textContent = metaParts.join(" · ");

        const fix = gnss?.fix;
        solution.update(fixBadge(lang, fix));
        const hasFix = knownFix(fix);
        fixValidity.hidden = !hasFix;
        if (hasFix) fixValidity.textContent = t(lang, fix === "none" ? "fixInvalid" : "fixValid");

        satsTile.update(gnss?.sats !== undefined && gnss.sats >= 0 ? String(gnss.sats) : undefined);
        const hacc = formatHacc(gnss?.hacc_mm);
        haccTile.update(hacc?.num, hacc?.unit ?? "");
        rateTile.update(gnss?.hz !== undefined && gnss.hz >= 0 ? String(gnss.hz) : undefined, " Hz");
        const corrView = correctionView(lang, status.corr);
        if (corrView) corrTile.update(corrView.label, "", corrView.age ?? "");
        else corrTile.update(status.cellular?.ntrip || undefined, "", "4G NTRIP");

        failure.el.hidden = gnss?.state !== "failed";

        const missingLink = t(lang, online && !hasCellular && Object.keys(config).length ? "notSupported" : "unavailable");
        /** Maps protocol link strings to semantic badges without inventing missing states. */
        function linkState(value: string | undefined, ready: string): BadgeState {
            if (!value || value === "off" || value === "idle") {
                return { text: value || missingLink, tone: "neutral", shape: "dash" };
            }
            if (value === ready) return { text: value, tone: "primary", shape: "check" };
            if (value === "error" || value === "failed" || value === "power-fault") {
                return { text: value, tone: "danger", shape: "dash" };
            }
            return { text: value, tone: "warn", shape: "ring" };
        }

        const rtcmSrc = typeof config["rtcm.source"] === "string" ? config["rtcm.source"] : "";
        const rtcmLabel = rtcmSrc === "auto" ? t(lang, "ntripAuto") : rtcmSrc === "phone" ? t(lang, "ntripPhone") :
            rtcmSrc === "ntrip" ? t(lang, "ntripNtrip") : rtcmSrc;
        corrMeta.hidden = !rtcmLabel;
        corrMeta.textContent = rtcmLabel;
        corrList.rows[0]!.hidden = !corrView;
        if (corrView) {
            srcBadge.update({ text: corrView.label, tone: corrView.tone, shape: corrView.source ? "check" : "dash" });
        }
        setOptionalRow(corrList.rows[1]!, corrList.values[1]!, corrView?.age);
        // 无 4G 的机型不显示 NTRIP 行，而不是显示"不支持"。
        corrList.rows[2]!.hidden = !hasCellular;
        ntripBadge.update(linkState(status.cellular?.ntrip, "streaming"));
        setOptionalRow(corrList.rows[3]!, corrList.values[3]!,
            hasCellular && typeof config["ntrip.mount"] === "string" ? config["ntrip.mount"] : undefined);
        const gate = gateState(config, gnss);
        ggaBadge.update({
            text: t(lang, gate),
            tone: gate === "gateHolding" ? "warn" : gate === "gatePassing" ? "primary" : "neutral",
            shape: gate === "gatePassing" ? "check" : gate === "gateHolding" ? "square" : "dash",
        });
        const threshold = config["gnss.gga_gate.min_sats"];
        setOptionalRow(corrList.rows[5]!, corrList.values[5]!, typeof threshold === "number" ? threshold : undefined);
        const hasCorrPage = hasCellular || Object.prototype.hasOwnProperty.call(caps, "corr.links");
        corrLink.hidden = !hasCorrPage;
        // 无 4G 能力（且已收到能力表）时整张 4G 卡隐藏。
        panels[1]!.el.hidden = online && !hasCellular && Object.keys(config).length > 0;

        const sim = status.cellular?.sim || "";
        cellMeta.hidden = !sim;
        cellMeta.textContent = sim;
        cellBadge.update(linkState(status.cellular?.phase, "ready"));
        pendBadge.el.hidden = status.cellular?.enable_pending !== true;
        const csq = status.cellular?.csq;
        setOptionalRow(cellList.rows[1]!, cellList.values[1]!,
            typeof csq === "number" && Number.isInteger(csq) && csq >= 0 && csq <= 31 ? "CSQ " + csq : undefined);
        setOptionalRow(cellList.rows[2]!, cellList.values[2]!, status.cellular?.ip);
        setOptionalRow(cellList.rows[3]!, cellList.values[3]!,
            typeof config["net.apn"] === "string" ? config["net.apn"] : undefined);

        const board = hello?.board || "";
        devMeta.hidden = !board;
        devMeta.textContent = board;
        setOptionalRow(devList.rows[0]!, devList.values[0]!, hello?.fw);
        setOptionalRow(devList.rows[1]!, devList.values[1]!, gnss?.model);
        devList.rows[2]!.hidden = !gnss?.state;
        if (gnss?.state) {
            modStateBadge.update({
                text: gnss.state,
                tone: gnss.state === "failed" ? "danger" : gnss.state === "running" ? "primary" : "warn",
                shape: gnss.state === "running" ? "check" : gnss.state === "failed" ? "dash" : "ring",
            });
        }
        setOptionalRow(devList.rows[3]!, devList.values[3]!, gnss?.fw);
        const serial = config["factory.sn"];
        setOptionalRow(devList.rows[4]!, devList.values[4]!, typeof serial === "string" ? serial : undefined);
        setOptionalRow(devList.rows[5]!, devList.values[5]!,
            typeof dev?.uptime_s === "number" && dev.uptime_s >= 0 ? formatUptime(dev.uptime_s) : undefined);
        const hasFree = typeof dev?.heap_free === "number" && dev.heap_free >= 0;
        const hasMin = typeof dev?.heap_min === "number" && dev.heap_min >= 0;
        setOptionalRow(devList.rows[6]!, devList.values[6]!,
            hasFree ? (hasMin ? formatKb(dev!.heap_free) + " · min " + formatKb(dev!.heap_min) : formatKb(dev!.heap_free)) : undefined);
        setOptionalRow(devList.rows[7]!, devList.values[7]!, hello?.bt_name);
        setOptionalRow(devList.rows[8]!, devList.values[8]!, t(lang, "wifiMode"));
    }

    for (const key of ["status", "config", "hello", "conn", "caps"] as const) scope.add(store.subscribe(key, update));
    update();
    return {
        el: h("div", { attrs: { class: "overview-stack" } }, [
            strip,
            failure.el,
            h("div", { attrs: { class: "overview-cards" } }, panels.map((panel) => panel.el)),
        ]),
        local: true,
        headerExtra: headerMeta,
    };
}

/** Mounts the Overview body element directly for unit tests. */
export function overview(store: Store, lang: Language, scope: Lifecycle): HTMLElement {
    return overviewPage(store, lang, scope).el;
}
