// @vitest-environment happy-dom
import { afterEach, expect, it } from "vitest";
import type { CaInfo, CaTarget, HttpClient, HttpResult } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import type { Route } from "../../src/core/router";
import { Store } from "../../src/core/store";
import type { Transport } from "../../src/core/transport";
import { certs } from "../../src/pages/certs";
import type { PageContext } from "../../src/pages/context";
import { ManualClock } from "../fixtures/manual-clock";

afterEach(() => { document.body.textContent = ""; });

/** Mounts the certificates page on a fake HTTP client whose replies the test releases by hand. */
function mount() {
    const store = new Store();
    const gate: { target: CaTarget; release: () => void }[] = [];
    const order: CaTarget[] = [];
    let open = 0;
    let peak = 0;
    const http = {
        getCaInfo(target: CaTarget): Promise<HttpResult<CaInfo>> {
            order.push(target);
            peak = Math.max(peak, ++open);
            return new Promise((resolve) => {
                gate.push({ target, release: () => { open -= 1; resolve({ kind: "ok", value: { target, state: "none" } }); } });
            });
        },
    } as unknown as HttpClient<Blob>;
    const scope = new Lifecycle();
    const ctx: PageContext = {
        route: { page: "system", sub: "certs" } as unknown as Route, supported: true, lang: "en", scope,
        announce: () => {}, store, clock: new ManualClock(), transport: {} as Transport, http,
    };
    store.setConnection({ state: "online" });
    const page = certs(ctx);
    document.body.append(page.el);
    return { gate, order, store, scope, peak: () => peak };
}

/** Lets promise continuations run. */
async function settle(): Promise<void> {
    for (let i = 0; i < 6; i += 1) await Promise.resolve();
}

it("reads the three CA slots one request at a time so the WebSocket keeps its socket", async () => {
    const m = mount();
    await settle();
    expect(m.gate).toHaveLength(1);
    for (let i = 0; i < 3; i += 1) {
        m.gate[i]!.release();
        await settle();
    }
    expect(m.order).toEqual(["mqtt", "ntrip", "http"]);
    expect(m.peak()).toBe(1);
    m.scope.dispose();
});

it("collapses overlapping refresh triggers into one follow-up pass without parallel requests", async () => {
    const m = mount();
    await settle();
    m.store.setConnection({ state: "online" });
    m.store.setConnection({ state: "online" });
    await settle();
    expect(m.peak()).toBe(1);
    while (m.gate.length > 0 && m.order.length < 6) {
        m.gate.shift()!.release();
        await settle();
    }
    while (m.gate.length > 0) {
        m.gate.shift()!.release();
        await settle();
    }
    expect(m.peak()).toBe(1);
    expect(m.order.length).toBeLessThanOrEqual(6);
    m.scope.dispose();
});
