// @vitest-environment happy-dom
import { afterEach, expect, it, vi } from "vitest";
import { HttpClient } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import type { Caps, Catalog } from "../../src/core/protocol";
import type { Route } from "../../src/core/router";
import { Store } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { mountB } from "../../src/pages/routes-b";
import {
    createCatalogFetcher, formatCsq, formatMacInput, isValidMac, orderEnableLast, planPreset, planRestoreDefaults,
    queryDiagnostic, runSerialBatch,
} from "../../src/services/config-service";
import { shell } from "../../src/ui/shell";
import { ManualClock } from "../fixtures/manual-clock";

const FULL_CAPS: Caps = {
    "gnss.rate": [1, 2, 5, 10, 20],
    "gnss.const.gps": [0, 1],
    "gnss.const.bds": [0, 1],
    "gnss.const.glo": [0, 1],
    "gnss.const.gal": [0, 1],
    "gnss.cutoff": { min: 0, max: 90 },
    "gnss.gga_gate.enabled": [0, 1],
    "gnss.gga_gate.min_sats": { min: 0, max: 40 },
    "bt.wl.add": { min: 17, max: 17 },
    "bt.wl.del": { min: 17, max: 17 },
    "bt.pair_next": [0, 1],
};

const CELL_CAPS: Caps = {
    "net.enable": [0, 1],
    "net.apn": { maxLen: 31 },
    "net.user": { maxLen: 31 },
    "net.pass": { maxLen: 31 },
    "net.auth": { min: 0, max: 3 },
    "ntrip.enable": [0, 1],
    "ntrip.host": { maxLen: 63 },
    "ntrip.port": { min: 1, max: 65535 },
    "ntrip.mount": { maxLen: 31 },
    "ntrip.user": { maxLen: 16 },
    "ntrip.pass": { maxLen: 16 },
    "ntrip.gga_interval": { min: 0, max: 60 },
    "rtcm.source": ["auto", "phone", "ntrip"],
};

const SAMPLE_CATALOG: Catalog = {
    model: "UM980",
    ignored: 2,
    periods: [0, 200, 500, 1000, 5000],
    rows: {
        GGA: [200, 500, 200, 0b11110], // 不允许 Off (bit 0 = 0)
        RMC: [300, 500, 500, 0b01101], // 300 ms 为历史非法值
        RTCM1005: [-1, 1000, 0, 0b11001],
    },
};

afterEach(() => { document.body.textContent = ""; });

/** Creates an isolated session harness with an in-memory WebSocket port. */
function harness() {
    const store = new Store();
    const clock = new ManualClock();
    const sent: Record<string, unknown>[] = [];
    let events: SocketEvents | undefined;
    const transport = new Transport("ws://127.0.0.1/ws", (_url, cb) => {
        events = cb;
        return {
            send(raw) { sent.push(JSON.parse(raw) as Record<string, unknown>); return true; },
            close() {},
        };
    }, clock, store);
    const http = new HttpClient<Blob>(() => ({}) as never, clock);
    transport.start();
    const emit = (frame: Record<string, unknown>) => events?.message(JSON.stringify(frame));
    emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", bt_name: "P2-TEST", console: "dev", factory: false, caps: FULL_CAPS });
    emit({ t: "caps", cellular: true, caps: CELL_CAPS });
    emit({
        t: "config",
        "gnss.rate": 10, "gnss.const.gps": 1, "gnss.const.bds": 1, "gnss.const.glo": 0, "gnss.const.gal": 1,
        "gnss.cutoff": 15, gga_gate: { enabled: true, min_sats: 8 }, "bt.pair_next": 0,
        "net.enable": true, "net.apn": "cmnet", "net.user": "", "net.pass": { set: true }, "net.auth": 0,
        "ntrip.enable": false, "ntrip.host": "caster.test", "ntrip.port": 2101, "ntrip.mount": "",
        "ntrip.user": "", "ntrip.pass": { set: false }, "ntrip.gga_interval": 10, "rtcm.source": "auto",
    });
    emit({
        t: "status",
        dev: { uptime_s: 3661, heap_free: 49152, heap_min: 40960, heap_largest: 32768, heap_int_free: 45056, heap_int_min: 38912, reset: "poweron" },
        gnss: { state: "running", model: "UM980", fw: "1.2.3", fix: "fixed", sats: 18, hacc_mm: 12, hz: 10 },
        bt: { whitelist: ["AA:BB:CC:DD:EE:01", "AA:BB:CC:DD:EE:02"] },
        cellular: { phase: "ready", sim: "ready", csq: 99, ip: "10.0.0.2", ntrip: "idle", enable_pending: true },
    });
    return { store, clock, transport, http, sent, emit };
}

it("runs serial batches in order, stops on error or timeout, and orders net.enable last", async () => {
    const { transport, sent, emit, clock } = harness();
    const raw = [
        { key: "net.enable", label: "Enable 4G", request: { t: "set", key: "net.enable", value: "1" } as const },
        { key: "net.apn", label: "APN", request: { t: "set", key: "net.apn", value: "internet" } as const },
        { key: "net.user", label: "User", request: { t: "set", key: "net.user", value: "u1" } as const },
    ];
    const ordered = orderEnableLast(raw, "net.enable");
    expect(ordered.map((x) => x.key)).toEqual(["net.apn", "net.user", "net.enable"]);

    const progress: number[] = [];
    const promise = runSerialBatch(transport.requests, ordered, (done) => progress.push(done));
    expect(sent).toHaveLength(1);
    expect(sent[0]!.key).toBe("net.apn");
    emit({ t: "ack", id: sent[0]!.id, ok: true });
    await Promise.resolve();
    await Promise.resolve();
    expect(sent).toHaveLength(2);
    expect(sent[1]!.key).toBe("net.user");
    emit({ t: "ack", id: sent[1]!.id, ok: false, err: "bad_value" });
    const report = await promise;
    expect(progress).toEqual([0, 1]);
    expect(report.applied.map((x) => x.item.key)).toEqual(["net.apn"]);
    expect(report.failedOrUnknown.map((x) => x.item.key)).toEqual(["net.user"]);
    expect(report.notExecuted.map((x) => x.key)).toEqual(["net.enable"]);
    expect(report.hasUnknown).toBe(false);

    // 超时走 unknown，不自动重发
    const tmoPromise = runSerialBatch(transport.requests, [ordered[0]!]);
    const id = sent[sent.length - 1]!.id;
    clock.advance(3000);
    const tmoReport = await tmoPromise;
    expect(tmoReport.hasUnknown).toBe(true);
    expect(tmoReport.failedOrUnknown[0]!.result).toEqual({ kind: "unknown" });
    expect(sent.filter((m) => m.id === id)).toHaveLength(1);
});

it("formats MAC/CSQ, plans catalog presets/defaults, coalesces catalog fetcher, and narrows diag replies", async () => {
    expect(formatMacInput("aa-bb-cc-dd-ee-ff")).toBe("AA:BB:CC:DD:EE:FF");
    expect(isValidMac("AA:BB:CC:DD:EE:FF")).toBe(true);
    expect(isValidMac("AA:BB:CC")).toBe(false);
    expect(formatCsq(18)).toBe("18");
    expect(formatCsq(99)).toBe("--");
    expect(formatCsq(undefined)).toBe("--");

    const planned = planPreset(SAMPLE_CATALOG, { GGA: 1000, GSV: 1000, RMC: 0 });
    expect(planned.skipped).toEqual(["GSV"]);
    expect(planned.items.map((x) => x.request)).toEqual([
        { t: "set", key: "gnss.out.gga", value: "1" },
        { t: "set", key: "gnss.out.rmc", value: "0" },
    ]);
    const restored = planRestoreDefaults(SAMPLE_CATALOG);
    expect(restored.map((x) => x.request)).toEqual([
        { t: "set", key: "gnss.out.gga", value: "default" },
        { t: "set", key: "gnss.out.rmc", value: "default" },
    ]);

    const { transport, sent, emit } = harness();
    const fetcher = createCatalogFetcher();
    const states: string[] = [];
    const p1 = fetcher.refresh(transport.requests, (s) => states.push(s));
    void fetcher.refresh(transport.requests, (s) => states.push(s));
    expect(sent).toHaveLength(1);
    emit({ t: "ack", id: sent[0]!.id, ok: true, model: "UM980", periods: [0, 500], rows: { GGA: [-1, 500, 500, 3] } });
    await p1;
    expect(sent).toHaveLength(2);
    emit({ t: "ack", id: sent[1]!.id, ok: true, model: "UM980", periods: [0, 500], rows: { GGA: [-1, 500, 500, 3] } });
    await Promise.resolve();
    expect(states.filter((s) => s === "ok").length).toBeGreaterThanOrEqual(1);

    const dq = queryDiagnostic(transport.requests, "diag");
    const diagId = sent[sent.length - 1]!.id;
    emit({ t: "diag", id: diagId, heap_8bit: { free: 4096 }, truncated: true });
    const dRes = await dq;
    expect(dRes.kind).toBe("ok");
    if (dRes.kind === "ok") expect(dRes.reply.truncated).toBe(true);
});

it("mounts all six P4b pages without leaking subscriptions or timers across 50 switches", () => {
    const { store, clock, transport, http } = harness();
    const query = { matches: false, addListener: vi.fn(), removeListener: vi.fn() };
    const media = vi.spyOn(window, "matchMedia").mockReturnValue(query as unknown as MediaQueryList);
    const view = shell(store, clock, (route, supported, lang, scope, announce) => {
        const page = mountB({ route: route as Route, supported, lang, scope, announce, store, clock, transport, http });
        if (page) return page;
        return { el: document.createElement("div"), local: true };
    });
    document.body.appendChild(view.el);
    const go = (path: string) => {
        history.replaceState(null, "", "#/" + path);
        window.dispatchEvent(new Event("hashchange"));
    };
    try {
        view.start();
        // P4a 路由应返回 null
        expect(mountB({ route: "firmware", supported: true, lang: "en", scope: new Lifecycle(), announce: () => {}, store, clock, transport, http })).toBeNull();
        expect(mountB({ route: "system", supported: true, lang: "en", scope: new Lifecycle(), announce: () => {}, store, clock, transport, http })).toBeNull();

        go("overview");
        const baseSubs = store.subscriptionCount;
        const p4bRoutes = ["gnss", "output", "network", "ntrip", "bluetooth", "diagnostics"] as const;
        for (let i = 0; i < 50; i++) {
            go(p4bRoutes[i % p4bRoutes.length]!);
        }
        go("overview");
        expect(store.subscriptionCount).toBe(baseSubs);
    } finally {
        view.destroy();
        view.el.remove();
        media.mockRestore();
    }
    expect(store.subscriptionCount).toBe(0);
});

it("renders Data Output catalog warnings, illegal history values, and Diagnostics snapshots cleanly", async () => {
    const { store, clock, transport, http } = harness();
    store.applyCatalog(SAMPLE_CATALOG, 999);
    const scope = new Lifecycle();
    const out = mountB({ route: "output", supported: true, lang: "en", scope, announce: () => {}, store, clock, transport, http })!;
    expect(out.el.textContent).toContain("Ignored outputs: 2");
    expect(out.el.textContent).toContain("RTCM applies in Base mode only.");
    const ggaSelect = out.el.querySelector<HTMLSelectElement>('select[aria-label="GGA"]') ??
        Array.from(out.el.querySelectorAll("select")).find((s) => s.closest("tr")?.textContent?.includes("GGA"))!;
    expect(Array.from(ggaSelect.options, (o) => o.value)).not.toContain("0");
    const rmcSelect = Array.from(out.el.querySelectorAll("select")).find((s) => s.closest("tr")?.textContent?.includes("RMC"))!;
    const badOpt = Array.from(rmcSelect.options).find((o) => o.value === "0.3");
    expect(badOpt?.disabled).toBe(true);
    scope.dispose();

    const d = harness();
    const dScope = new Lifecycle();
    const diag = mountB({ route: "diagnostics", supported: true, lang: "en", scope: dScope, announce: () => {}, store: d.store, clock: d.clock, transport: d.transport, http: d.http })!;
    document.body.appendChild(diag.el);
    expect(diag.el.textContent).toContain("48.0 KB");
    expect(diag.el.textContent).toContain("poweron");
    const btns = Array.from(diag.el.querySelectorAll("button")).filter((b) => b.textContent?.includes("Query"));
    btns[0]!.click();
    const diagReq = d.sent[d.sent.length - 1]!;
    d.emit({
        t: "diag", id: diagReq.id, truncated: true,
        heap_8bit: { free: 49152, allocated: 16384, min: 40960, largest: 32768, free_blocks: 12, allocated_blocks: 40, total_blocks: 52 },
        heap_internal: { free: 45056, allocated: 12288, min: 38912, largest: 32768, free_blocks: 10, allocated_blocks: 35, total_blocks: 45 },
        arena: { req: 20480, actual: 21504, web: { req: 8192, actual: 8192 } },
    });
    await Promise.resolve();
    await Promise.resolve();
    expect(diag.el.textContent).toContain("1024 B limit");
    expect(diag.el.textContent).toContain("web");

    btns[1]!.click();
    const taskReq = d.sent[d.sent.length - 1]!;
    d.emit({ t: "diag.tasks", id: taskReq.id, task_count: 14, tasks: { web_srv: { stack: 6144, hwm: 1280 } } });
    await Promise.resolve();
    await Promise.resolve();
    expect(diag.el.textContent).toContain("14");
    expect(diag.el.textContent).toContain("web_srv");
    expect(diag.el.textContent).toContain("6144 B");
    dScope.dispose();
    diag.el.remove();
});

it("handles NTRIP 33s source table timeout with disabled fetch button and GNSS elevation 700ms coalesce", async () => {
    const { store, clock, transport, http, sent, emit } = harness();
    const nScope = new Lifecycle();
    const ntrip = mountB({ route: "ntrip", supported: true, lang: "en", scope: nScope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(ntrip.el);
    const fetchBtn = Array.from(ntrip.el.querySelectorAll("button")).find((b) => b.textContent?.includes("Fetch mountpoints"))!;
    fetchBtn.click();
    expect(fetchBtn.disabled).toBe(true);
    expect(sent[sent.length - 1]?.name).toBe("ntrip.table");
    clock.advance(33_000);
    await Promise.resolve();
    await Promise.resolve();
    expect(fetchBtn.disabled).toBe(false);
    expect(ntrip.el.textContent).toContain("timed out");
    const retryBtn = Array.from(ntrip.el.querySelectorAll("button")).find((b) => b.textContent === "Retry")!;
    retryBtn.click();
    const retryReq = sent[sent.length - 1]!;
    expect(retryReq.name).toBe("ntrip.table");
    emit({ t: "ack", id: retryReq.id, ok: true, mounts: ["RTCM32_GGB"] });
    await Promise.resolve();
    await Promise.resolve();
    expect(ntrip.el.textContent).toContain("RTCM32_GGB");
    nScope.dispose();
    ntrip.el.remove();

    const gScope = new Lifecycle();
    const gnss = mountB({ route: "gnss", supported: true, lang: "en", scope: gScope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(gnss.el);
    const before = sent.length;
    const plusBtn = Array.from(gnss.el.querySelectorAll("button")).find((b) => b.textContent === "+")!;
    plusBtn.click();
    plusBtn.click();
    clock.advance(500);
    expect(sent.length).toBe(before);
    clock.advance(250);
    expect(sent.length).toBe(before + 1);
    expect(sent[sent.length - 1]?.key).toBe("gnss.cutoff");
    expect(sent[sent.length - 1]?.value).toBe("17");
    const elevInput = gnss.el.querySelector<HTMLInputElement>('input[inputmode="numeric"]')!;
    elevInput.value = "95";
    elevInput.dispatchEvent(new Event("change"));
    clock.advance(800);
    expect(sent.length).toBe(before + 1);
    gScope.dispose();
    gnss.el.remove();
});
