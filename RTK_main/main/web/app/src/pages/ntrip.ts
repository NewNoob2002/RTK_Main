// NTRIP 页面：状态、五态配置表单与 33 s 独立源表六态查询（FM-52、FM-58–67）。
import type { Lifecycle } from "../core/lifecycle";
import { t } from "../i18n";
import { capOptions, configBool, configString } from "../services/config-service";
import { button, select } from "../ui/components/controls";
import { emptyState, errorState, loadingState } from "../ui/components/display";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    actions, addCard, buildDraftForm, createPageHost, errorText, headerBadge, muted, readoutList, setTexts, stack,
    stateBadge, swapPanel, watch,
} from "./p4b-shared";

type TableState =
    | { readonly kind: "idle" | "stale" | "loading" | "empty" | "timeout"; readonly err?: undefined; readonly mounts?: undefined }
    | { readonly kind: "success"; readonly mounts: readonly string[]; readonly err?: undefined }
    | { readonly kind: "error"; readonly err: string; readonly mounts?: undefined };

/** Mounts the NTRIP configuration and source-table query page. */
export function ntripPage(ctx: PageContext): ShellPage {
    const { lang, supported, scope, store, transport } = ctx;
    if (!supported) {
        return { el: h("div", { attrs: { class: "page-stack" } }, [
            emptyState({ lang, title: t(lang, "unsupported"), description: t(lang, "unsupportedHelp") }).el,
        ]) };
    }

    const host = createPageHost(ctx);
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

    let fetching = false;
    let fetchedRev = store.tableRevision;
    const cached = store.get("table");
    let tableState: TableState = cached ? (cached.length ? { kind: "success", mounts: cached } : { kind: "empty" }) : { kind: "idle" };
    let tblScope: Lifecycle | undefined;
    scope.add(() => tblScope?.dispose());

    const fetchBtn = button({ label: t(lang, "ntripF"), icon: "refresh-cw", onClick: () => { void fetchTable(); } });
    scope.add(fetchBtn.destroy);
    const tblBody = stack([]);
    addCard(ctx, host.controls, "t-tb", t(lang, "ntripT"), "download",
        stack([actions([fetchBtn.el]), muted(t(lang, "ntripFH")), tblBody]));

    const casterDirty = () => {
        const d = store.get("drafts");
        return Boolean((d["ntrip.host"] && !d["ntrip.host"]!.invalidated) || (d["ntrip.port"] && !d["ntrip.port"]!.invalidated));
    };
    const canFetch = () => {
        if (fetching || store.get("conn").state !== "online" || casterDirty()) return false;
        const cfg = store.get("config");
        return store.get("status").cellular?.phase === "ready" &&
            configBool(cfg["net.enable"]) === true && Boolean(configString(cfg["ntrip.host"]));
    };

    /** Executes cmd ntrip.table on its dedicated 33 s slot. */
    async function fetchTable(): Promise<void> {
        if (!canFetch()) return;
        const rev = store.tableRevision;
        fetching = true;
        tableState = { kind: "loading" };
        renderTable();
        const res = await transport.requests.request({ t: "cmd", name: "ntrip.table" });
        fetching = false;
        if (store.tableRevision !== rev) { tableState = { kind: "stale" }; renderTable(); return; }
        fetchedRev = rev;
        if (res.kind === "ok" && res.reply.t === "ack") {
            const m = res.reply.mounts ?? [];
            tableState = m.length ? { kind: "success", mounts: m } : { kind: "empty" };
            host.notify(m.length ? t(lang, "ntripT") + ": " + m.length : t(lang, "ntripEm"));
        } else if (res.kind === "unknown") { tableState = { kind: "timeout" }; host.notify(t(lang, "ntripTm"), true); }
        else if (res.kind === "error" || res.kind === "rejected") { tableState = { kind: "error", err: res.err }; host.notify(errorText(lang, res.err), true); }
        else tableState = { kind: "idle" };
        renderTable();
    }

    /** Renders the current source-table view state. */
    function renderTable(): void {
        const st = tableState;
        fetchBtn.update({ loading: fetching, disabled: !canFetch() });
        const retry = () => { void fetchTable(); };
        if (st.kind === "idle" || st.kind === "stale") {
            tblScope?.dispose();
            tblBody.textContent = "";
            if (st.kind === "stale") tblBody.appendChild(muted(t(lang, "ntripSl")));
            return;
        }
        const panel = st.kind === "loading" ? loadingState({ lang, description: t(lang, "ntripF") })
            : st.kind === "empty" ? emptyState({ lang, description: t(lang, "ntripEm"), retry })
                : st.kind === "timeout" ? errorState({ lang, title: t(lang, "cfgUnk"), description: t(lang, "ntripTm"), retry })
                    : st.kind === "error" ? errorState({ lang, description: errorText(lang, st.err), retry })
                        : select({
                            label: t(lang, "ntripPk"), value: "",
                            choices: [{ value: "", label: t(lang, "ntripPk") }, ...(st.mounts ?? []).map((m) => ({ value: m, label: m }))],
                            onChange: (v) => { if (v) { store.editDraft("ntrip.mount", v); host.notify(t(lang, "ntripM") + ": " + v); } },
                        });
        tblScope = swapPanel(tblBody, tblScope, panel);
    }

    /** Synchronizes NTRIP status and invalidates cached source tables on caster changes. */
    function sync(): void {
        const cell = store.get("status").cellular;
        linkBadge.update(stateBadge(lang, cell?.ntrip, "streaming"));
        setTexts(statusList.values, [cell?.ntrip, cell?.phase]);
        if ((tableState.kind === "success" || tableState.kind === "empty") &&
            (store.tableRevision !== fetchedRev || casterDirty() || store.get("conn").state !== "online")) {
            tableState = store.tableRevision !== fetchedRev || casterDirty() ? { kind: "stale" } : { kind: "idle" };
            renderTable();
            return;
        }
        fetchBtn.update({ loading: fetching, disabled: !canFetch() });
    }

    watch(ctx, ["status", "config", "drafts", "conn"], sync);
    renderTable();
    sync();
    return host.finish();
}
