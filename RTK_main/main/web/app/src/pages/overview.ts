// 概览只订阅已确认的接收机状态。
import type { Lifecycle } from "../core/lifecycle";
import type { Language, Store } from "../core/store";
import { t } from "../i18n";
import { badge, card, type BadgeState } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { h } from "../ui/dom";
import { fixBadge, gateState, knownFix } from "../ui/receiver-status";

export const OVERVIEW_CARDS = ["positioning", "corrections", "receiver", "device"] as const;

/** Builds a definition list and exposes stable elements for updates. */
function readouts(labels: readonly string[], className: string) {
    const fields = labels.map((label) => ({ label, value: h("dd") }));
    const el = h("dl", { attrs: { class: className } }, fields.map(({ label, value }) =>
        h("div", {}, [h("dt", { text: label }), value])));
    return { el, values: fields.map(({ value }) => value) };
}

/** Displays a numeric reading only when a non-negative observation was reported. */
function reading(value?: number, unit = ""): string {
    return value === undefined || value < 0 ? "--" : value + unit;
}

/** Converts receiver uptime into day, hour, minute and second units. */
function uptime(value?: number): string {
    if (value === undefined || value < 0) return "--";
    const days = Math.floor(value / 86400);
    return (days ? days + " d " : "") + Math.floor(value / 3600) % 24 + " h " +
        Math.floor(value / 60) % 60 + " min " + value % 60 + " s";
}

/** Changes reading text only when its value changed. */
function renderText(el: Element, text: string | number | undefined, missing = "--"): void {
    const value = text === undefined || text === "" ? missing : String(text);
    if (el.textContent !== value) el.textContent = value;
}

/** Mounts the read-only overview and subscribes to its four source slices. */
export function overview(store: Store, lang: Language, scope: Lifecycle): HTMLElement {
    const unavailable = t(lang, "unavailable");
    const solution = badge(fixBadge(lang));
    const fixValidity = h("small", { attrs: { class: "muted", id: "fix-validity" } });
    const fix = h("div", { attrs: { class: "solution", id: "overview-fix" } }, [solution.el, fixValidity]);
    const metrics = readouts([t(lang, "hacc"), t(lang, "satsUsed"), t(lang, "observedRate")], "measurements");
    const accuracy = h("span", { attrs: { id: "hacc" } });
    metrics.values[0]!.appendChild(accuracy);
    metrics.values[0]!.appendChild(h("small", { text: t(lang, "estimate"), attrs: { class: "muted" } }));

    const connections = readouts([t(lang, "cellular"), t(lang, "ntrip"), t(lang, "ggaGate"), t(lang, "minSatellites")], "readouts");
    const gga = badge({ text: unavailable, shape: "dash" });
    const cellular = badge({ text: unavailable, shape: "dash" });
    const pending = badge({ text: t(lang, "enablePending"), tone: "warn", shape: "ring" });
    const ntrip = badge({ text: unavailable, shape: "dash" });
    connections.values[0]!.appendChild(cellular.el);
    connections.values[0]!.appendChild(pending.el);
    connections.values[1]!.appendChild(ntrip.el);
    connections.values[2]!.appendChild(gga.el);

    const receiver = readouts([t(lang, "moduleState"), t(lang, "model"), t(lang, "receiverFirmware")], "readouts");
    const state = badge({ text: unavailable, shape: "dash" });
    receiver.values[0]!.appendChild(state.el);
    const failure = alert({ title: t(lang, "moduleFailure"), tone: "danger" });
    const device = readouts([t(lang, "board"), t(lang, "firmware"), t(lang, "serial"), t(lang, "uptime"), t(lang, "mode")],
        "readouts device-readouts");

    const [positionId, correctionsId, receiverId, deviceId] = OVERVIEW_CARDS;
    const panels = [
        card({ title: t(lang, "positioning"), icon: "satellite", memory: { store, id: positionId },
            body: h("div", { attrs: { class: "positioning" } }, [fix, metrics.el]) }),
        card({ title: t(lang, "corrections"), icon: "radio", memory: { store, id: correctionsId }, body: connections.el }),
        card({ title: t(lang, "receiver"), icon: "settings", memory: { store, id: receiverId },
            body: h("div", {}, [failure.el, receiver.el]) }),
        card({ title: t(lang, "device"), icon: "monitor", memory: { store, id: deviceId }, body: device.el }),
    ];
    for (const panel of panels) if (panel.destroy) scope.add(panel.destroy);

    /** Reads only a live session for settings and telemetry, preserving handshake device identity. */
    function update(): void {
        const online = store.get("conn").state === "online";
        const status = store.get("status");
        const config = online ? store.get("config") : {};
        const { gnss, dev } = status;
        const hello = store.get("hello");
        const fix = gnss?.fix;
        solution.update(fixBadge(lang, fix));
        renderText(fixValidity, knownFix(fix) ? t(lang, fix === "none" ? "fixInvalid" : "fixValid") : unavailable);
        const millimeters = gnss?.hacc_mm;
        renderText(accuracy, millimeters !== undefined && millimeters >= 1000
            ? (millimeters / 1000).toFixed(2) + " m" : reading(millimeters, " mm"));
        renderText(metrics.values[1]!, reading(gnss?.sats));
        renderText(metrics.values[2]!, reading(gnss?.hz, " Hz"));

        const phase = status.cellular?.phase;
        const link = status.cellular?.ntrip;
        const caps = store.get("caps");
        const hasCellular = Object.prototype.hasOwnProperty.call(caps, "net.enable") && caps["net.enable"] !== false;
        const missingLink = t(lang, online && !hasCellular && Object.keys(config).length ? "notSupported" : "unavailable");
        /** Gives known link states a redundant visual cue while preserving the protocol string. */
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
        cellular.update(linkState(phase, "ready"));
        pending.el.hidden = status.cellular?.enable_pending !== true;
        ntrip.update(linkState(link, "streaming"));
        const gate = gateState(config, gnss);
        gga.update({ text: t(lang, gate), tone: gate === "gateHolding" ? "warn" : gate === "gatePassing" ? "primary" : "neutral",
            shape: gate === "gatePassing" ? "check" : gate === "gateHolding" ? "square" : "dash" });
        const threshold = config["gnss.gga_gate.min_sats"];
        renderText(connections.values[3]!, typeof threshold === "number" ? threshold : undefined);

        state.update({ text: gnss?.state || unavailable, tone: gnss?.state === "failed" ? "danger" :
            gnss?.state === "running" ? "primary" : gnss?.state ? "warn" : "neutral",
        shape: gnss?.state === "running" ? "check" : gnss?.state === "failed" ? "dash" : "ring" });
        failure.el.hidden = gnss?.state !== "failed";
        renderText(receiver.values[1]!, gnss?.model);
        renderText(receiver.values[2]!, gnss?.fw);
        renderText(device.values[0]!, hello?.board);
        renderText(device.values[1]!, hello?.fw);
        const serial = config["factory.sn"];
        renderText(device.values[2]!, typeof serial === "string" ? serial : undefined);
        renderText(device.values[3]!, uptime(dev?.uptime_s));
        renderText(device.values[4]!, t(lang, "wifiMode"));
    }
    for (const key of ["status", "config", "hello", "conn", "caps"] as const) scope.add(store.subscribe(key, update));
    update();
    return h("div", { attrs: { class: "overview-grid" } }, panels.map((panel) => panel.el));
}
