// NTRIP 页面：状态、五态配置表单与跨页共享的 33 s 独立源表六态查询（FM-52、FM-58–67）。
import type { Lifecycle } from "../core/lifecycle";
import { t } from "../i18n";
import {
    capOptions, casterDirty, configBool, configString, getTableController, isFormSaving, subscribeFormSave,
} from "../services/config-service";
import { button, select } from "../ui/components/controls";
import { emptyState, errorState, loadingState } from "../ui/components/display";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    actions, addCard, buildDraftForm, createPageHost, errorText, headerBadge, muted, readoutList, setTexts, stack,
    stateBadge, swapPanel, watch,
} from "./p4b-shared";

const NTRIP_KEYS = [
    "ntrip.enable", "ntrip.host", "ntrip.port", "ntrip.mount",
    "ntrip.user", "ntrip.pass", "ntrip.gga_interval", "rtcm.source",
] as const;

/** Mounts the NTRIP configuration and source-table query page. */
export function ntripPage(ctx: PageContext): ShellPage {
    const { lang, supported, scope, store, transport } = ctx;
    if (!supported) {
        return { el: h("div", { attrs: { class: "page-stack" } }, [
            emptyState({ lang, title: t(lang, "unsupported"), description: t(lang, "unsupportedHelp") }).el,
        ]) };
    }

    const host = createPageHost(ctx);
    const tableCtrl = getTableController(store);
    const linkBadge = headerBadge();
    const statusList = readoutList([t(lang, "ntrip"), t(lang, "netPh")]);
    addCard(ctx, host.controls, "t-st", t(lang, "ntrip"), "download", statusList.el, { status: linkBadge.el });

    const form = buildDraftForm(ctx, host, [
        ["ntrip.enable", t(lang, "ntripOn"), "switch", { full: true }],
        ["ntrip.host", t(lang, "ntripH"), "text"],
        ["ntrip.port", t(lang, "ntripP"), "number"],
        ["ntrip.mount", t(lang, "ntripM"), "text"],
        ["ntrip.user", t(lang, "netUsr"), "text"],
        ["ntrip.pass", t(lang, "netPwd"), "password"],
        ["ntrip.gga_interval", t(lang, "ntripG"), "number", { unit: "s", hint: "0–60 s" }],
        ["rtcm.source", t(lang, "ntripR"), "select", {
            choices: (caps) => capOptions(caps, "rtcm.source").map((v) => ({ value: v, label: v })),
        }],
    ], { enableLastKey: "ntrip.enable" });
    addCard(ctx, host.controls, "t-fg", t(lang, "configuration"), "settings", form.el);

    let tblScope: Lifecycle | undefined;
    let tblSig = "";
    let pickerCtl: ReturnType<typeof select> | undefined;
    scope.add(() => tblScope?.dispose());

    const fetchBtn = button({ label: t(lang, "ntripF"), icon: "refresh-cw", onClick: () => { void fetchTable(); } });
    scope.add(fetchBtn.destroy);
    const tblBody = stack([]);
    // 前提提示只在无法获取时显示；4G 就绪且已保存主机时不再提示（HIL 2026-12-01）
    const fetchHint = muted(t(lang, "ntripFH"));
    addCard(ctx, host.controls, "t-tb", t(lang, "ntripT"), "download",
        stack([actions([fetchBtn.el]), fetchHint, tblBody]));

    const canFetch = () => {
        if (tableCtrl.loading || isFormSaving(store, NTRIP_KEYS) || store.get("conn").state !== "online" || casterDirty(store)) {
            return false;
        }
        const cfg = store.get("config");
        return store.get("status").cellular?.phase === "ready" &&
            configBool(cfg["net.enable"]) === true && Boolean(configString(cfg["ntrip.host"]));
    };

    /** Triggers the shared 33 s source-table fetch and notifies only if still mounted. */
    async function fetchTable(): Promise<void> {
        if (!canFetch()) return;
        const st = await tableCtrl.fetch(store, transport.requests);
        if (!host.alive()) return;
        if (st.kind === "success") host.notify(t(lang, "ntripT") + ": " + st.mounts.length);
        else if (st.kind === "empty") host.notify(t(lang, "ntripEm"));
        else if (st.kind === "timeout") host.notify(t(lang, "ntripTm"), true);
        else if (st.kind === "disconnected") host.notify(t(lang, "ntripDc"), true);
        else if (st.kind === "error") host.notify(errorText(lang, st.err), true);
    }

    /** Renders the shared source-table state and locks picker while NTRIP form saves. */
    function renderTable(): void {
        if (!host.alive()) return;
        tableCtrl.sync(store);
        const st = tableCtrl.state;
        const formSaving = isFormSaving(store, NTRIP_KEYS);
        const fetchable = canFetch();
        fetchBtn.update({ loading: tableCtrl.loading, disabled: !fetchable });
        fetchHint.hidden = fetchable || tableCtrl.loading;
        const nextSig = st.kind + "|" + (st.kind === "success" ? st.mounts.join(",") : st.kind === "error" ? st.err : "");
        if (nextSig === tblSig) {
            pickerCtl?.update({ value: "", disabled: formSaving });
            return;
        }
        tblSig = nextSig;
        pickerCtl = undefined;
        const retry = () => { void fetchTable(); };
        if (st.kind === "idle" || st.kind === "stale") {
            tblScope?.dispose();
            tblScope = undefined;
            tblBody.textContent = "";
            if (st.kind === "stale") tblBody.appendChild(muted(t(lang, "ntripSl")));
            return;
        }
        if (st.kind === "success") {
            pickerCtl = select({
                label: t(lang, "ntripPk"), value: "", disabled: formSaving,
                choices: [{ value: "", label: t(lang, "ntripPk") }, ...st.mounts.map((m) => ({ value: m, label: m }))],
                onChange: (v) => {
                    if (v && !isFormSaving(store, NTRIP_KEYS)) {
                        store.editDraft("ntrip.mount", v);
                        host.notify(t(lang, "ntripM") + ": " + v);
                    }
                },
            });
            tblScope = swapPanel(tblBody, tblScope, pickerCtl, host.alive);
            return;
        }
        const panel = st.kind === "loading" ? loadingState({ lang, description: t(lang, "ntripF") })
            : st.kind === "empty" ? emptyState({ lang, description: t(lang, "ntripEm"), retry })
                : st.kind === "timeout" ? errorState({ lang, title: t(lang, "cfgUnk"), description: t(lang, "ntripTm"), retry })
                    : st.kind === "disconnected" ? errorState({ lang, title: t(lang, "offline"), description: t(lang, "ntripDc"), retry })
                        : errorState({ lang, description: errorText(lang, st.kind === "error" ? st.err : "failed"), retry });
        tblScope = swapPanel(tblBody, tblScope, panel, host.alive);
    }

    /** Synchronizes NTRIP status and shared source-table view. */
    function sync(): void {
        if (!host.alive()) return;
        const cell = store.get("status").cellular;
        linkBadge.update(stateBadge(lang, cell?.ntrip, "streaming"));
        setTexts(statusList.values, [cell?.ntrip, cell?.phase]);
        renderTable();
    }

    scope.add(tableCtrl.subscribe(renderTable));
    scope.add(subscribeFormSave(store, renderTable));
    watch(ctx, ["status", "config", "drafts", "conn", "caps"], sync);
    sync();
    return host.finish();
}
