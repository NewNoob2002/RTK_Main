// Network 页面：Wi-Fi 热点只读信息与按 caps 显示的 4G 状态和表单（FM-47–51、FM-53–57）。
import { t } from "../i18n";
import { capOptions, formatCsq } from "../services/config-service";
import { badge } from "../ui/components/display";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import { addCard, buildDraftForm, capOn, createPageHost, headerBadge, muted, readoutList, setTexts, stateBadge, watch } from "./p4b-shared";

const AUTH = ["NONE", "PAP", "CHAP", "PAP/CHAP"] as const;

/** Mounts the Network page with read-only SoftAP details and caps-gated 4G settings. */
export function networkPage(ctx: PageContext): ShellPage {
    const { lang, store } = ctx;
    const host = createPageHost(ctx);

    const wifi = readoutList(["SSID", t(lang, "netAddr"), t(lang, "mode")]);
    wifi.values[0]!.classList.add("pb-m");
    wifi.values[1]!.classList.add("pb-m");
    addCard(ctx, host.controls, "n-wf", t(lang, "netWifi"), "wifi", wifi.el);

    const unsupCard = addCard(ctx, host.controls, "n-un", t(lang, "cellular"), "radio", muted(t(lang, "notSupported")));
    const phaseBadge = headerBadge();
    const pendBadge = badge({ text: t(lang, "enablePending"), tone: "warn", shape: "ring" });
    pendBadge.el.hidden = true;
    const cellInfo = readoutList([t(lang, "netPh"), "SIM", "CSQ", "IP"]);
    cellInfo.values[3]!.classList.add("pb-m");
    const cellStatCard = addCard(ctx, host.controls, "n-st", t(lang, "cellular"), "radio", cellInfo.el,
        { status: phaseBadge.el, actions: pendBadge.el });

    const cellForm = buildDraftForm(ctx, host, [
        ["net.enable", t(lang, "netOn"), "switch", { full: true }],
        ["net.apn", "APN", "text"],
        ["net.user", t(lang, "netUsr"), "text"],
        ["net.pass", t(lang, "netPwd"), "password"],
        ["net.auth", t(lang, "netAuth"), "select", {
            choices: (caps) => capOptions(caps, "net.auth").map((v) => ({ value: v, label: AUTH[Number(v)] ?? v })),
        }],
    ], { enableLastKey: "net.enable", enableOkMessage: t(lang, "netEnOk"), hintText: t(lang, "netEnH") });
    const cellFormCard = addCard(ctx, host.controls, "n-fg", t(lang, "configuration"), "settings", cellForm.el);

    /** Updates read-only SoftAP info, cellular visibility and 4G live status. */
    function sync(): void {
        setTexts(wifi.values, [store.get("hello")?.bt_name, typeof location !== "undefined" ? location.host : undefined, t(lang, "netAp")]);
        const hasCell = capOn(store.get("caps"), "net.enable");
        unsupCard.el.hidden = hasCell;
        cellStatCard.el.hidden = cellFormCard.el.hidden = !hasCell;
        if (!hasCell) return;
        const c = store.get("status").cellular;
        phaseBadge.update(stateBadge(lang, c?.phase, "ready"));
        pendBadge.el.hidden = c?.enable_pending !== true;
        setTexts(cellInfo.values, [c?.phase, c?.sim, formatCsq(c?.csq), c?.ip]);
    }

    watch(ctx, ["hello", "caps", "status", "conn"], sync);
    sync();
    return host.finish();
}
