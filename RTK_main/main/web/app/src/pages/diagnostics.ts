// Diagnostics 页面：常驻 status.dev、前端计数与 cmd diag / diag.tasks 快照（FM-68–71、E-18）。
import type { Lifecycle } from "../core/lifecycle";
import { t } from "../i18n";
import { buildDiagReport, fileStamp, safeTag } from "../services/config-backup";
import { queryDiagnostic, type DiagReply, type DiagTasksReply } from "../services/config-service";
import { button } from "../ui/components/controls";
import { errorState, loadingState, table } from "../ui/components/display";
import { alert } from "../ui/components/feedback";
import { downloadJson, h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";
import {
    addCard, createPageHost, errorText, formatKb, formatUptime, mono, muted, num, readoutList, setTexts, stack,
    swapPanel, watch,
} from "./p4b-shared";

const HEAP_METRICS = "free,allocated,min,largest,free_blocks,allocated_blocks,total_blocks".split(",");

/** Mounts the Diagnostics page with live device/session counters and on-demand snapshots. */
export function diagnosticsPage(ctx: PageContext): ShellPage {
    const { lang, scope, store, transport } = ctx;
    const host = createPageHost(ctx);
    let lastDiag: DiagReply | undefined;
    let lastTasks: DiagTasksReply | undefined;

    const exportBtn = button({ label: t(lang, "diagExp"), icon: "download", onClick: () => {
        const hello = store.get("hello");
        const report = buildDiagReport({
            hello,
            conn: store.get("conn"),
            status: store.get("status"),
            config: store.get("config"),
            caps: store.get("caps"),
            frontend: { transport: transport.stats, requests: transport.requests.stats },
            diag: lastDiag,
            tasks: lastTasks,
        });
        downloadJson("rtk-diag-" + safeTag(hello?.bt_name) + "-" + fileStamp() + ".json", report);
        host.notify(t(lang, "diagExpOk"));
    } });
    scope.add(exportBtn.destroy);

    const fr = t(lang, "diagFr");
    const mn = t(lang, "diagMn");
    const intr = t(lang, "diagInt");
    const runtime = readoutList([
        t(lang, "uptime"), "8-bit " + fr, "8-bit " + mn, t(lang, "diagHL"),
        intr + " " + fr, intr + " " + mn, t(lang, "diagRst"),
    ]);
    const frontend = readoutList([
        t(lang, "diagDr"), t(lang, "diagTr"), t(lang, "diagLt"), t(lang, "diagTm"), t(lang, "diagRc"),
    ]);

    /** Builds a reusable on-demand diagnostic snapshot card. */
    function diagCard<T extends "diag" | "diag.tasks">(
        id: string, title: string, cmdName: T,
        render: (reply: T extends "diag" ? DiagReply : DiagTasksReply, body: HTMLDivElement) => void,
    ): void {
        let busy = false;
        let snapScope: Lifecycle | undefined;
        scope.add(() => snapScope?.dispose());
        const body = stack([muted(t(lang, "noData"))]);
        const btn = button({ label: t(lang, "diagQ"), icon: "refresh-cw", onClick: () => { void run(); } });
        scope.add(btn.destroy);

        /** Queries the receiver and renders loading, data, error, cancelled or unknown states. */
        async function run(): Promise<void> {
            if (busy || !host.alive()) return;
            busy = true;
            btn.update({ loading: true });
            snapScope = swapPanel(body, snapScope, loadingState({ lang, description: title }), host.alive);
            const res = await queryDiagnostic(transport.requests, cmdName);
            busy = false;
            if (!host.alive()) return;
            btn.update({ loading: false });
            syncCounters();
            if (res.kind === "ok") {
                snapScope?.dispose();
                snapScope = undefined;
                body.textContent = "";
                render(res.reply as T extends "diag" ? DiagReply : DiagTasksReply, body);
                return;
            }
            if (res.kind === "cancelled") {
                snapScope = swapPanel(body, snapScope, errorState({
                    lang, title: t(lang, "offline"), description: t(lang, "diagCn"), retry: () => { void run(); },
                }), host.alive);
                return;
            }
            const isErr = res.kind === "error" || res.kind === "rejected";
            const msg = isErr ? errorText(lang, res.err) : t(lang, "cfgUnkD");
            if (isErr) host.notify(msg, true);
            else host.unknown(title);
            snapScope = swapPanel(body, snapScope, errorState({
                lang, title: isErr ? undefined : t(lang, "cfgUnk"), description: msg, retry: () => { void run(); },
            }), host.alive);
        }
        addCard(ctx, host.controls, id, title, "activity", body, { actions: btn.el });
    }

    const topGrid = h("div", { attrs: { class: "pb-two" } });
    addCard(ctx, topGrid, "d-rn", t(lang, "diagRun"), "cpu", runtime.el);
    addCard(ctx, topGrid, "d-fe", t(lang, "diagFe"), "activity", frontend.el);
    host.controls.appendChild(topGrid);

    diagCard("d-hp", t(lang, "diagHp"), "diag", (reply, body) => {
        lastDiag = reply;
        if (reply.truncated) body.appendChild(alert({ title: t(lang, "diagTr"), description: t(lang, "diagTrD"), tone: "warn" }).el);
        const fmt = (v: number | undefined, i: number) => typeof v !== "number" ? "--" : i < 4 ? formatKb(v) : String(v);
        body.appendChild(table({
            label: t(lang, "diagHp"), columns: [t(lang, "diagMet"), "8-bit", t(lang, "diagInt")],
            rows: HEAP_METRICS.map((m, i) => [mono(m), num(fmt(reply.heap_8bit?.[m], i)), num(fmt(reply.heap_internal?.[m], i))]),
            empty: t(lang, "noData"),
        }).el);
        if (reply.arena) {
            const rows: (readonly (string | Node)[])[] = [];
            const n = (v: unknown) => typeof v === "number" ? v : undefined;
            if (n(reply.arena.req) !== undefined || n(reply.arena.actual) !== undefined) {
                rows.push([h("strong", { text: t(lang, "diagTot") }), num(formatKb(n(reply.arena.req))), num(formatKb(n(reply.arena.actual)))]);
            }
            for (const [reg, val] of Object.entries(reply.arena)) {
                if (typeof val === "object" && val !== null) rows.push([mono(reg), num(formatKb(val.req)), num(formatKb(val.actual))]);
            }
            body.appendChild(table({ label: "BootArena", columns: [t(lang, "diagReg"), t(lang, "diagReq"), t(lang, "diagAct")], rows, empty: t(lang, "noData") }).el);
        }
    });
    diagCard("d-tk", t(lang, "diagTk"), "diag.tasks", (reply, body) => {
        lastTasks = reply;
        body.appendChild(h("p", { text: t(lang, "diagTk") + ": " + (reply.task_count ?? "--"), attrs: { class: "pb-n muted" } }));
        const bytes = (v: number | undefined) => typeof v === "number" ? v + " B" : "--";
        body.appendChild(table({
            label: t(lang, "diagTk"), columns: [t(lang, "diagTN"), t(lang, "diagSk"), "HWM"],
            rows: Object.entries(reply.tasks ?? {}).map(([name, info]) => [mono(name), num(bytes(info.stack)), num(bytes(info.hwm))]),
            empty: t(lang, "noData"),
        }).el);
    });

    /** Updates status.dev readouts and core transport/queue counters. */
    function syncCounters(): void {
        const d = store.get("status").dev;
        setTexts(runtime.values, [formatUptime(d?.uptime_s), formatKb(d?.heap_free), formatKb(d?.heap_min),
            formatKb(d?.heap_largest), formatKb(d?.heap_int_free), formatKb(d?.heap_int_min), d?.reset]);
        const ts = transport.stats;
        const qs = transport.requests.stats;
        setTexts(frontend.values, [ts.dropped, ts.truncated, qs.late, qs.timeouts, ts.reconnects]);
    }

    watch(ctx, ["status", "conn", "config", "pending", "caps"], syncCounters);
    syncCounters();
    return host.finish(h("div", { attrs: { class: "page-head-end" } }, [exportBtn.el]));
}
