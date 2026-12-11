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
    formatCsq, formatMacInput, isValidMac, orderEnableLast, planPreset, planRestoreDefaults,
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
    "ntrip.tls": [0, 1],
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
    const drop = () => events?.close();
    emit({ t: "hello", proto: 1, board: "P2", fw: "1.0.0", bt_name: "P2-TEST", console: "dev", factory: false, caps: FULL_CAPS });
    emit({ t: "caps", cellular: true, caps: CELL_CAPS });
    emit({
        t: "config",
        "gnss.rate": 10, "gnss.const.gps": 1, "gnss.const.bds": 1, "gnss.const.glo": 0, "gnss.const.gal": 1,
        "gnss.cutoff": 15, gga_gate: { enabled: true, min_sats: 8 }, "bt.pair_next": 0,
        "net.enable": true, "net.apn": "cmnet", "net.user": "", "net.pass": { set: true }, "net.auth": 0,
        "ntrip.enable": false, "ntrip.tls": false, "ntrip.host": "caster.test", "ntrip.port": 2101, "ntrip.mount": "",
        "ntrip.user": "", "ntrip.pass": { set: false }, "ntrip.gga_interval": 10, "rtcm.source": "auto",
    });
    emit({
        t: "status",
        dev: { uptime_s: 3661, heap_free: 49152, heap_min: 40960, heap_largest: 32768, heap_int_free: 45056, heap_int_min: 38912, reset: "poweron" },
        gnss: { state: "running", model: "UM980", fw: "1.2.3", fix: "fixed", sats: 18, hacc_mm: 12, hz: 10 },
        bt: { whitelist: ["AA:BB:CC:DD:EE:01", "AA:BB:CC:DD:EE:02"] },
        cellular: { phase: "ready", sim: "ready", csq: 99, ip: "10.0.0.2", ntrip: "idle", enable_pending: true },
    });
    return { store, clock, transport, http, sent, emit, drop };
}

it("runs serial batches via core generation protection, stops on error/timeout, and orders net.enable last", async () => {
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

    // 复用核心 generation 保护：ACK 后、续步微任务前断线并重连，不向新会话续发余项
    const beforeGen = sent.length;
    const genPromise = runSerialBatch(transport.requests, ordered);
    emit({ t: "ack", id: sent[beforeGen]!.id, ok: true });
    transport.requests.disconnect();
    transport.requests.connect();
    const genReport = await genPromise;
    expect(genReport.applied).toHaveLength(1);
    expect(genReport.notExecuted).toHaveLength(2);
    expect(sent).toHaveLength(beforeGen + 1);

    // 超时走 unknown，不自动重发
    const tmoPromise = runSerialBatch(transport.requests, [ordered[0]!]);
    const id = sent[sent.length - 1]!.id;
    clock.advance(3000);
    const tmoReport = await tmoPromise;
    expect(tmoReport.hasUnknown).toBe(true);
    expect(tmoReport.failedOrUnknown[0]!.result).toEqual({ kind: "unknown" });
    expect(sent.filter((m) => m.id === id)).toHaveLength(1);
});

it("formats MAC/CSQ, plans catalog presets/defaults, coalesces catalog refresh, and narrows diag replies", async () => {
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
    const p1 = transport.requests.refreshCatalog(false);
    const p2 = transport.requests.refreshCatalog(false);
    expect(sent).toHaveLength(1);
    emit({ t: "ack", id: sent[0]!.id, ok: true, model: "UM980", periods: [0, 500], rows: { GGA: [-1, 500, 500, 3] } });
    expect((await p1).kind).toBe("ok");
    expect(sent).toHaveLength(2);
    emit({ t: "ack", id: sent[1]!.id, ok: true, model: "UM980", periods: [0, 500], rows: { GGA: [-1, 500, 500, 3] } });
    expect((await p2).kind).toBe("ok");

    const dq = queryDiagnostic(transport.requests, "diag");
    const diagId = sent[sent.length - 1]!.id;
    emit({ t: "diag", id: diagId, heap_8bit: { free: 4096 }, truncated: true });
    const dRes = await dq;
    expect(dRes.kind).toBe("ok");
    if (dRes.kind === "ok") expect(dRes.reply.truncated).toBe(true);
});

it("mounts all six P4b pages without leaking subscriptions or timers across 50 switches", () => {
    const { store, clock, transport, http, sent, emit } = harness();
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
        expect(mountB({ route: "firmware", supported: true, lang: "en", scope: new Lifecycle(), announce: () => {}, store, clock, transport, http })).toBeNull();
        expect(mountB({ route: "system", supported: true, lang: "en", scope: new Lifecycle(), announce: () => {}, store, clock, transport, http })).toBeNull();

        go("overview");
        const baseSubs = store.subscriptionCount;
        const baseTimers = clock.count;
        const p4bRoutes = ["gnss", "output", "network", "ntrip", "bluetooth", "diagnostics"] as const;
        for (let i = 0; i < 50; i++) {
            go(p4bRoutes[i % p4bRoutes.length]!);
            // 回复挂起的目录请求避免定时器堆积
            while (sent.length) {
                const req = sent.shift()!;
                if (req.name === "gnss.catalog") {
                    emit({ t: "ack", id: req.id, ok: true, model: "UM980", periods: [0, 500], rows: { GGA: [-1, 500, 500, 3] } });
                }
            }
        }
        go("overview");
        expect(store.subscriptionCount).toBe(baseSubs);
        expect(clock.count).toBe(baseTimers);
    } finally {
        view.destroy();
        transport.leave();
        view.el.remove();
        media.mockRestore();
    }
    expect(store.subscriptionCount).toBe(0);
    expect(clock.count).toBe(0);
});

it("refreshes catalog on cross-client config and same-content caps without duplicating own output refresh", async () => {
    const { store, clock, transport, http, sent, emit } = harness();
    const scope = new Lifecycle();
    const out = mountB({ route: "output", supported: true, lang: "en", scope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(out.el);
    // 初始挂载发 1 次目录
    expect(sent.filter((m) => m.name === "gnss.catalog")).toHaveLength(1);
    emit({ t: "ack", id: sent[0]!.id, ok: true, model: "UM980", ignored: 2, periods: [0, 500, 1000], rows: { GGA: [-1, 500, 500, 0b110], RMC: [300, 500, 500, 0b111] } });
    await Promise.resolve();
    await Promise.resolve();
    expect(out.el.textContent).toContain("Ignored outputs: 2");

    // 跨客户端 config 广播立即触发目录回查，刷新 Applied
    emit({ t: "config", "gnss.rate": 10 });
    const afterCfg = sent.filter((m) => m.name === "gnss.catalog");
    expect(afterCfg).toHaveLength(2);
    emit({ t: "ack", id: afterCfg[1]!.id, ok: true, model: "UM980", ignored: 0, periods: [0, 500, 1000], rows: { GGA: [1000, 500, 1000, 0b110] } });
    await Promise.resolve();
    await Promise.resolve();
    expect(out.el.textContent).toContain("1 s");

    // 同内容普通 caps 到达也回查目录（蜂窝 caps 不触发）
    emit({ t: "caps", cellular: true, caps: CELL_CAPS });
    expect(sent.filter((m) => m.name === "gnss.catalog")).toHaveLength(2);
    emit({ t: "caps", cellular: false, caps: { ...FULL_CAPS } });
    const afterCaps = sent.filter((m) => m.name === "gnss.catalog");
    expect(afterCaps).toHaveLength(3);
    emit({ t: "ack", id: afterCaps[2]!.id, ok: true, model: "UM980", ignored: 0, periods: [0, 500, 1000], rows: { GGA: [1000, 500, 1000, 0b110] } });
    await Promise.resolve();

    // 本页单条修改 + 紧随的 config 广播合并为 1 次目录回查，不重复
    const beforeOwn = sent.filter((m) => m.name === "gnss.catalog").length;
    const ggaSelect = out.el.querySelector<HTMLSelectElement>('select[aria-label="GGA"]') ??
        Array.from(out.el.querySelectorAll("select")).find((s) => s.closest("tr")?.textContent?.includes("GGA"))!;
    ggaSelect.value = "0.5";
    ggaSelect.dispatchEvent(new Event("change"));
    const setReq = sent[sent.length - 1]!;
    expect(setReq.key).toBe("gnss.out.gga");
    emit({ t: "ack", id: setReq.id, ok: true });
    emit({ t: "config", "gnss.rate": 10 });
    await Promise.resolve();
    await Promise.resolve();
    const ownCats = sent.filter((m) => m.name === "gnss.catalog");
    expect(ownCats).toHaveLength(beforeOwn + 1);
    emit({ t: "ack", id: ownCats[ownCats.length - 1]!.id, ok: true, model: "UM980", ignored: 3, periods: [0, 500], rows: {} });
    await Promise.resolve();
    await Promise.resolve();
    // 空目录且 ignored>0 时仍显示 ignored 警告
    expect(out.el.textContent).toContain("Ignored outputs: 3");
    expect(out.el.textContent).toContain("No data");
    scope.dispose();
    out.el.remove();
});

it.each([
    ["UM982", "SATSINFOA", 3000],
    ["UM982", "BASEINFOA", 5000],
    ["ZED-F9P", "NAV-SAT", 1000],
] as const)("shows and can turn off %s %s", async (model, name, period) => {
    const { store, clock, transport, http, sent, emit } = harness();
    const scope = new Lifecycle();
    const out = mountB({ route: "output", supported: true, lang: "en", scope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(out.el);
    try {
        emit({ t: "ack", id: sent[0]!.id, ok: true, model, periods: [0, period],
            rows: { [name]: [-1, period, period, 3] } });
        await Promise.resolve();
        await Promise.resolve();
        expect(out.el.textContent).toContain(period / 1000 + " s");
        const select = Array.from(out.el.querySelectorAll("select"))
            .find((control) => control.closest("tr")?.textContent?.includes(name));
        expect(select).toBeDefined();
        select!.value = "0";
        select!.dispatchEvent(new Event("change"));
        expect(sent.at(-1)).toMatchObject({ t: "set", key: "gnss.out." + name.toLowerCase(), value: "0" });
    } finally {
        scope.dispose();
        out.el.remove();
        transport.leave();
    }
});

it("keeps newer draft on stale ACK, shows saveFailed with item lists on first failure, and wipes revoked password input", async () => {
    const { store, clock, transport, http, sent, emit } = harness();
    const scope = new Lifecycle();
    const net = mountB({ route: "network", supported: true, lang: "en", scope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(net.el);

    const apnInp = net.el.querySelectorAll<HTMLInputElement>("input[type='text']")[0]!;
    const userInp = net.el.querySelectorAll<HTMLInputElement>("input[type='text']")[1]!;
    const passInp = net.el.querySelector<HTMLInputElement>("input[type='password']")!;
    const saveBtn = Array.from(net.el.querySelectorAll("button")).find((b) => b.textContent === "Save")!;

    // 1. 首条明确失败：同时改 APN 和 Username，第一条返回 bad_value -> 显示 Save failed + 失败项与未执行项
    apnInp.value = "bad.apn";
    apnInp.dispatchEvent(new Event("input"));
    userInp.value = "u2";
    userInp.dispatchEvent(new Event("input"));
    saveBtn.click();
    const firstReq = sent[sent.length - 1]!;
    expect(firstReq.key).toBe("net.apn");
    emit({ t: "ack", id: firstReq.id, ok: false, err: "bad_value" });
    await vi.waitFor(() => expect(net.el.textContent).toContain("Save failed"));
    expect(net.el.textContent).not.toContain("Partially saved or outcome unknown");
    expect(net.el.textContent).toContain("Failed or unknown");
    expect(net.el.textContent).toContain("Not applied");
    expect(net.el.textContent).toContain("Username");

    // 2. 旧 ACK 不删新草稿：保存期间外部把草稿改为新值，旧 ACK 回来保留新草稿
    store.discardDraft("net.user");
    apnInp.value = "old.apn";
    apnInp.dispatchEvent(new Event("input"));
    saveBtn.click();
    const oldReq = sent[sent.length - 1]!;
    expect(oldReq.key).toBe("net.apn");
    expect(oldReq.value).toBe("old.apn");
    store.editDraft("net.apn", "newer.apn");
    emit({ t: "ack", id: oldReq.id, ok: true });
    await vi.waitFor(() => expect(saveBtn.disabled).toBe(false));
    expect(store.get("drafts")["net.apn"]?.value).toBe("newer.apn");
    expect(apnInp.value).toBe("newer.apn");

    // 3. caps 撤销 net.pass 时清空密码输入并销毁该 input
    passInp.value = "topsecret";
    passInp.dispatchEvent(new Event("input"));
    const reducedCaps = Object.fromEntries(Object.entries(CELL_CAPS).filter(([k]) => k !== "net.pass"));
    emit({ t: "caps", cellular: true, caps: reducedCaps });
    expect(passInp.value).toBe("");
    expect(net.el.querySelector("input[type='password']")).toBeNull();
    scope.dispose();
    net.el.remove();
});

it("suppresses all side effects after unmount and preserves NTRIP source table loading across navigation", async () => {
    const { store, clock, transport, http, sent, emit, drop } = harness();
    const announcements: string[] = [];
    const scope1 = new Lifecycle();
    const ntrip1 = mountB({ route: "ntrip", supported: true, lang: "en", scope: scope1, announce: (m) => announcements.push(m), store, clock, transport, http })!;
    document.body.appendChild(ntrip1.el);

    // 发起源表查询后立刻卸载切页
    const fetchBtn1 = Array.from(ntrip1.el.querySelectorAll("button")).find((b) => b.textContent?.includes("Fetch mountpoints"))!;
    fetchBtn1.click();
    const tblReq = sent[sent.length - 1]!;
    expect(tblReq.name).toBe("ntrip.table");
    scope1.dispose();
    ntrip1.el.remove();

    // 重新切回 NTRIP：共享状态仍为 Loading 且按钮禁用
    const scope2 = new Lifecycle();
    const ntrip2 = mountB({ route: "ntrip", supported: true, lang: "en", scope: scope2, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(ntrip2.el);
    const fetchBtn2 = Array.from(ntrip2.el.querySelectorAll("button")).find((b) => b.textContent?.includes("Fetch mountpoints"))!;
    expect(fetchBtn2.disabled).toBe(true);
    expect(ntrip2.el.textContent).toContain("Loading");

    // 旧页已卸载不会发任何 announce，新页收到成功回包渲染选点下拉
    const mounts = Array.from({ length: 32 }, (_, i) => "M" + String(i).padStart(15, "0"));
    emit({ t: "ack", id: tblReq.id, ok: true, mounts });
    await Promise.resolve();
    await Promise.resolve();
    expect(announcements).toHaveLength(0);
    const options = Array.from(ntrip2.el.querySelectorAll("option"), (option) => option.value);
    expect(options.filter((option) => mounts.includes(option))).toEqual(mounts);

    // 源表查询中设备返回 err:"timeout" 走错误态而非本地 33 s 超时文案
    fetchBtn2.click();
    const devTmoReq = sent[sent.length - 1]!;
    emit({ t: "ack", id: devTmoReq.id, ok: false, err: "timeout" });
    await Promise.resolve();
    await Promise.resolve();
    expect(ntrip2.el.textContent).toContain("(timeout)");
    expect(ntrip2.el.textContent).not.toContain("33 s");

    // 源表查询中断线不误报 caster 变化
    fetchBtn2.click();
    drop();
    await Promise.resolve();
    await Promise.resolve();
    expect(ntrip2.el.textContent).toContain("Disconnected during fetch");
    expect(ntrip2.el.textContent).not.toContain("Caster changed");
    scope2.dispose();
    ntrip2.el.remove();

    // 诊断页卸载后回包不产生 toast 定时器与 announce，不更新旧 DOM
    const d = harness();
    const dAnn: string[] = [];
    const dScope = new Lifecycle();
    const diag = mountB({ route: "diagnostics", supported: true, lang: "en", scope: dScope, announce: (m) => dAnn.push(m), store: d.store, clock: d.clock, transport: d.transport, http: d.http })!;
    document.body.appendChild(diag.el);
    const qBtn = Array.from(diag.el.querySelectorAll("button")).find((b) => b.textContent?.includes("Query"))!;
    // 传输层静默看门狗是常驻定时器；回包后应只剩查询前已有的定时器
    const timersBefore = d.clock.count;
    qBtn.click();
    const diagReq = d.sent[d.sent.length - 1]!;
    const htmlBefore = diag.el.innerHTML;
    dScope.dispose();
    diag.el.remove();
    d.emit({ t: "diag", id: diagReq.id, truncated: true, heap_8bit: { free: 49152 }, arena: { req: 1024, actual: 1024 } });
    await Promise.resolve();
    await Promise.resolve();
    expect(dAnn).toHaveLength(0);
    expect(d.clock.count).toBe(timersBefore);
    expect(diag.el.innerHTML).toBe(htmlBefore);

    // 诊断请求排队被断线取消时撤掉 Loading 并显示重试
    const d2 = harness();
    const d2Scope = new Lifecycle();
    const diag2 = mountB({ route: "diagnostics", supported: true, lang: "en", scope: d2Scope, announce: () => {}, store: d2.store, clock: d2.clock, transport: d2.transport, http: d2.http })!;
    document.body.appendChild(diag2.el);
    void d2.transport.requests.request({ t: "cmd", name: "save" }); // 占住普通槽
    const qBtn2 = Array.from(diag2.el.querySelectorAll("button")).find((b) => b.textContent?.includes("Query"))!;
    qBtn2.click();
    d2.drop();
    await Promise.resolve();
    await Promise.resolve();
    expect(diag2.el.textContent).toContain("Query cancelled");
    expect(diag2.el.textContent).toContain("Retry");
    d2Scope.dispose();
    diag2.el.remove();
});

it("disables GGA gate and Bluetooth pairing switches on unsupported until next caps and coalesces GNSS cutoff", async () => {
    const { store, clock, transport, http, sent, emit } = harness();
    const bScope = new Lifecycle();
    const bt = mountB({ route: "bluetooth", supported: true, lang: "en", scope: bScope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(bt.el);
    const pairInp = bt.el.querySelector<HTMLInputElement>('input[role="switch"]')!;
    pairInp.click();
    emit({ t: "ack", id: sent[sent.length - 1]!.id, ok: false, err: "unsupported" });
    await Promise.resolve();
    await Promise.resolve();
    expect(pairInp.disabled).toBe(true);
    emit({ t: "caps", cellular: false, caps: FULL_CAPS });
    expect(pairInp.disabled).toBe(false);
    bScope.dispose();
    bt.el.remove();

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

it("renders MQTT status badge, error code, publish/rx counters and server alarm in English and Chinese", () => {
    const { store, clock, transport, http, emit } = harness();
    emit({
        t: "caps", cellular: true, caps: {
            ...CELL_CAPS,
            "mqtt.enable": [0, 1], "mqtt.host": { maxLen: 63 }, "mqtt.port": { min: 1, max: 65535 },
            "mqtt.tls": [0, 1], "mqtt.pass": { maxLen: 63 }, "mqtt.interval": { min: 1, max: 3600 },
            "mqtt.client_id": { maxLen: 63 }, "mqtt.user": { maxLen: 63 },
        },
    });
    emit({ t: "status", mqtt: { state: "online", err: 0, pub_ok: 12, pub_fail: 1, rx: 4, warn: 1 } });

    const enScope = new Lifecycle();
    const enPage = mountB({ route: "network", supported: true, lang: "en", scope: enScope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(enPage.el);
    const mqttCard = enPage.el.querySelector<HTMLElement>('[data-card="n-mq"]')!;
    expect(mqttCard.hidden).toBe(false);
    expect(mqttCard.textContent).toContain("Client ID");
    expect(mqttCard.textContent).toContain("Username");
    expect(mqttCard.textContent).toContain("Leave blank to use the device SN");
    const headerBadge = mqttCard.querySelector<HTMLElement>(".card-header .badge")!;
    expect(headerBadge.textContent).toBe("Online");
    expect(headerBadge.dataset.tone).toBe("primary");
    expect(headerBadge.dataset.shape).toBe("check");
    expect(mqttCard.textContent).toContain("12 / 1");
    expect(mqttCard.textContent).toContain("Alarm");

    emit({ t: "status", mqtt: { state: "backoff", err: -5, pub_ok: 12, pub_fail: 3, rx: 4, warn: 2 } });
    expect(headerBadge.textContent).toBe("Backoff");
    expect(headerBadge.dataset.tone).toBe("danger");
    expect(headerBadge.dataset.shape).toBe("square");
    expect(mqttCard.textContent).toContain("-5");
    expect(mqttCard.textContent).toContain("12 / 3");
    expect(mqttCard.textContent).toContain("Cleared");
    enScope.dispose();
    enPage.el.remove();

    const zhScope = new Lifecycle();
    const zhPage = mountB({ route: "network", supported: true, lang: "zh", scope: zhScope, announce: () => {}, store, clock, transport, http })!;
    document.body.appendChild(zhPage.el);
    const zhCard = zhPage.el.querySelector<HTMLElement>('[data-card="n-mq"]')!;
    expect(zhCard.textContent).toContain("退避重试");
    expect(zhCard.textContent).toContain("最后错误码");
    expect(zhCard.textContent).toContain("留空则使用设备 SN");
    expect(zhCard.textContent).toContain("发布成功 / 失败");
    expect(zhCard.textContent).toContain("收到消息");
    expect(zhCard.textContent).toContain("服务器报警");
    expect(zhCard.textContent).toContain("已解除");
    expect(zhCard.querySelector<HTMLAnchorElement>('a[href="#/system/certs"]')).not.toBeNull();

    // TLS ↔ port mismatch advisory hint (TLS on 1883 / plaintext on 8883) without mutating inputs.
    store.editDraft("mqtt.tls", "1");
    store.editDraft("mqtt.port", "1883");
    const warnEl = zhCard.querySelector<HTMLElement>('p.muted[data-tone="warn"]')!;
    expect(warnEl.hidden).toBe(false);
    expect(warnEl.textContent).toContain("8883");
    store.editDraft("mqtt.tls", "0");
    store.editDraft("mqtt.port", "8883");
    expect(warnEl.hidden).toBe(false);
    expect(warnEl.textContent).toContain("1883");
    store.editDraft("mqtt.port", "1883");
    expect(warnEl.hidden).toBe(true);
    zhScope.dispose();
    zhPage.el.remove();
});
