// Network 页面：Wi-Fi 热点只读信息与按 caps 显示的 4G 状态、MQTT 状态及带保存条表单（FM-47–51、FM-53–57）。
import type { Language } from "../core/store";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import { capOptions, configBool, configString, formatCsq } from "../services/config-service";
import { badge, type BadgeState } from "../ui/components/display";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    addCard, buildDraftForm, buildProfileBar, capOn, copyButton, createPageHost, headerBadge, muted, readoutList,
    setTexts, stateBadge, watch,
} from "./p4b-shared";

const AUTH = ["NONE", "PAP", "CHAP", "PAP/CHAP"] as const;
const MQTT_ERR: Readonly<Record<string, MessageKey>> = {
    "-1": "mqttE_1", "-100": "mqttE_100", "-101": "mqttE_101", "-102": "mqttE_102",
    "-103": "mqttE_103", "-104": "mqttE_104", "-105": "mqttE_105", "-106": "mqttE_106",
    "1": "mqttE1", "2": "mqttE2", "3": "mqttE3", "4": "mqttE4", "5": "mqttE5",
    "6": "mqttE6", "7": "mqttE7", "8": "mqttE8", "128": "mqttE128",
};

/** Formats firmware status.mqtt.err with a localized human-readable explanation. */
export function formatMqttErr(lang: Language, err: number | undefined): string | undefined {
    if (err === undefined) return undefined;
    if (err === 0) return "0 · " + t(lang, "mqttW0");
    const key = Object.prototype.hasOwnProperty.call(MQTT_ERR, String(err)) ? MQTT_ERR[String(err)] : undefined;
    return key ? err + " · " + t(lang, key) : String(err);
}

/** Maps an MQTT link state string to a semantic badge with distinct tone, shape and text. */
function mqttBadgeState(lang: Language, value: string | undefined): BadgeState {
    if (value === "online") return { text: t(lang, "mqttOnline"), tone: "primary", shape: "check" };
    if (value === "connecting") return { text: t(lang, "mqttConn"), tone: "warn", shape: "ring" };
    if (value === "backoff") return { text: t(lang, "mqttBackoff"), tone: "danger", shape: "square" };
    if (value === "closing") return { text: t(lang, "mqttClose"), tone: "warn", shape: "ring" };
    if (value === "idle") return { text: t(lang, "mqttIdle"), shape: "dash" };
    if (value === "off") return { text: t(lang, "outOff"), shape: "dash" };
    return value ? { text: value, tone: "warn", shape: "ring" } : { text: t(lang, "unavailable"), shape: "dash" };
}

/** Maps a server warning code (0/1/2) to a semantic badge with color, shape and text. */
function mqttWarnState(lang: Language, warn: number | undefined): BadgeState {
    if (warn === 1) return { text: t(lang, "mqttW1"), tone: "danger", shape: "diamond" };
    if (warn === 2) return { text: t(lang, "mqttW2"), tone: "primary", shape: "check" };
    if (warn === 0) return { text: t(lang, "mqttW0"), shape: "dash" };
    return { text: "--", shape: "dash" };
}

/** Mounts the Network page with read-only SoftAP details and caps-gated 4G/MQTT settings. */
export function networkPage(ctx: PageContext): ShellPage {
    const { lang, store } = ctx;
    const host = createPageHost(ctx);

    const topGrid = h("div", { attrs: { class: "pb-two" } });
    const wifi = readoutList(["SSID", t(lang, "netAddr"), t(lang, "mode")]);
    wifi.values[0]!.classList.add("pb-m");
    wifi.values[1]!.classList.add("pb-m");
    addCard(ctx, topGrid, "n-wf", t(lang, "netWifi"), "wifi", wifi.el);

    const unsupCard = addCard(ctx, topGrid, "n-un", t(lang, "cellular"), "signal", muted(t(lang, "notSupported")));
    const phaseBadge = headerBadge();
    const pendBadge = badge({ text: t(lang, "enablePending"), tone: "warn", shape: "ring" });
    pendBadge.el.hidden = true;
    let cellIp = "";
    const copyIpBtn = copyButton(ctx, () => cellIp);
    copyIpBtn.el.hidden = true;
    const cellInfo = readoutList([t(lang, "netPh"), "SIM", "CSQ", "IP"]);
    cellInfo.values[3]!.classList.add("pb-m");
    const cellStatCard = addCard(ctx, topGrid, "n-st", t(lang, "cellular"), "signal", cellInfo.el,
        { status: phaseBadge.el, actions: h("div", { attrs: { class: "pb-a" } }, [pendBadge.el, copyIpBtn.el]) });
    host.controls.appendChild(topGrid);

    const cellForm = buildDraftForm(ctx, host, [
        ["net.enable", t(lang, "netOn"), "switch", { full: true }],
        ["net.apn", "APN", "text"],
        ["net.auth", t(lang, "netAuth"), "select", {
            choices: (caps) => capOptions(caps, "net.auth").map((v) => ({ value: v, label: AUTH[Number(v)] ?? v })),
        }],
        ["net.user", t(lang, "netUsr"), "text"],
        ["net.pass", t(lang, "netPwd"), "password"],
    ], { enableLastKey: "net.enable", enableOkMessage: t(lang, "netEnOk") });
    const cellFormCard = addCard(ctx, host.controls, "n-fg", t(lang, "configuration"), "sliders-horizontal", cellForm.el,
        { flush: true });

    const mqttBadge = headerBadge();
    const mqttWarnBadge = badge({ text: "--", shape: "dash" });
    const mqttInfo = readoutList([t(lang, "mqttErr"), t(lang, "mqttPub"), t(lang, "mqttRx"), t(lang, "mqttWarn")]);
    mqttInfo.values[3]!.appendChild(mqttWarnBadge.el);
    const mqtt = buildDraftForm(ctx, host, [
        ["mqtt.enable", t(lang, "mqttOn"), "switch"],
        ["mqtt.tls", "TLS 1.2", "switch"],
        ["mqtt.host", t(lang, "mqttHost"), "text"],
        ["mqtt.port", t(lang, "ntripP"), "number"],
        ["mqtt.client_id", "Client ID", "text", { hint: t(lang, "mqttSnFallback") }],
        ["mqtt.user", t(lang, "mqttUser"), "text", { hint: t(lang, "mqttSnFallback") }],
        ["mqtt.pass", t(lang, "netPwd"), "password"],
        ["mqtt.interval", t(lang, "mqttEvery"), "number"],
    ], { enableLastKey: "mqtt.enable" });
    const mqttPortHint = h("p", { attrs: { class: "muted", "data-tone": "warn", hidden: true } });
    const mqttCertLink = h("a", { text: t(lang, "caNav") + " →", attrs: { class: "button button-ghost", href: "#/system/certs" } });
    const mqttProfiles = buildProfileBar(ctx, host, "mqtt");
    const mqttCard = addCard(ctx, host.controls, "n-mq", "MQTT", "signal",
        h("div", {}, [h("div", { attrs: { class: "pb-s pb-form-pad" } }, [mqttInfo.el, muted(t(lang, "mqttPlain")), mqttPortHint]), mqttProfiles, mqtt.el]),
        { status: mqttBadge.el, actions: mqttCertLink, flush: true });

    /** Updates read-only SoftAP info, cellular visibility and 4G/MQTT live status. */
    function sync(): void {
        setTexts(wifi.values, [store.get("hello")?.bt_name, typeof location !== "undefined" ? location.host : undefined, t(lang, "netAp")]);
        const caps = store.get("caps");
        const hasCell = capOn(caps, "net.enable");
        const hasMqtt = hasCell && capOn(caps, "mqtt.enable");
        unsupCard.el.hidden = hasCell;
        cellStatCard.el.hidden = cellFormCard.el.hidden = !hasCell;
        mqttCard.el.hidden = !hasMqtt;
        if (!hasCell) return;
        const st = store.get("status");
        const c = st.cellular;
        phaseBadge.update(stateBadge(lang, c?.phase, "ready"));
        pendBadge.el.hidden = c?.enable_pending !== true;
        cellIp = c?.ip && c.ip !== "--" ? c.ip : "";
        copyIpBtn.el.hidden = !cellIp;
        copyIpBtn.update({ disabled: !cellIp });
        setTexts(cellInfo.values, [c?.phase, c?.sim, formatCsq(c?.csq), c?.ip]);
        if (!hasMqtt) return;
        const m = st.mqtt;
        mqttBadge.update(mqttBadgeState(lang, m?.state));
        setTexts(mqttInfo.values.slice(0, 3), [
            formatMqttErr(lang, m?.err),
            m?.pub_ok !== undefined || m?.pub_fail !== undefined ? (m?.pub_ok ?? 0) + " / " + (m?.pub_fail ?? 0) : undefined,
            m?.rx,
        ]);
        mqttWarnBadge.update(mqttWarnState(lang, m?.warn));
        const cfg = store.get("config");
        const drafts = store.get("drafts");
        const td = drafts["mqtt.tls"];
        const pd = drafts["mqtt.port"];
        const tlsOn = td && !td.invalidated ? td.value === "1" : configBool(cfg["mqtt.tls"]) === true;
        const port = pd && !pd.invalidated ? pd.value : configString(cfg["mqtt.port"]) ?? "";
        const warnKey = tlsOn && port === "1883" ? "mqttPortTls" : !tlsOn && port === "8883" ? "mqttPortPlain" : "";
        mqttPortHint.hidden = !warnKey;
        if (warnKey) mqttPortHint.textContent = t(lang, warnKey);
    }

    watch(ctx, ["hello", "caps", "status", "conn", "config", "drafts"], sync);
    sync();
    return host.finish();
}
