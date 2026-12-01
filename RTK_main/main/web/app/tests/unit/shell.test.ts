// @vitest-environment happy-dom
import { expect, it, vi } from "vitest";
import { Lifecycle } from "../../src/core/lifecycle";
import { HttpClient } from "../../src/core/http";
import { Store } from "../../src/core/store";
import { Transport } from "../../src/core/transport";
import { ntripPage } from "../../src/pages/ntrip";
import { overview } from "../../src/pages/overview";
import { shell } from "../../src/ui/shell";
import { ManualClock } from "../fixtures/manual-clock";

it("keeps route guards, focus, titles and subscription/listener counts correct across 50 real page mounts", () => {
    const store = new Store();
    const clock = new ManualClock();
    const transport = new Transport("ws://test/ws", () => { throw new Error("unexpected socket"); }, clock, store);
    const http = new HttpClient<Blob>(() => { throw new Error("unexpected HTTP request"); }, clock);
    const query = { matches: true, addListener: vi.fn(), removeListener: vi.fn() };
    const media = vi.spyOn(window, "matchMedia").mockReturnValue(query as unknown as MediaQueryList);
    const view = shell(store, clock, (route, supported, lang, scope, announce) => {
        if (route === "overview") return { el: overview(store, lang, scope), local: true };
        return ntripPage({ route, supported, lang, scope, announce, store, clock, transport, http });
    });
    document.body.appendChild(view.el);
    /** Updates the hash and synchronously invokes the router port. */
    function go(path: string): void {
        history.replaceState(null, "", "#/" + path);
        window.dispatchEvent(new Event("hashchange"));
    }
    try {
        view.start();
        expect(document.activeElement?.textContent).toBe("Overview");
        const initial = store.subscriptionCount;
        for (let i = 0; i < 25; i++) {
            go("ntrip");
            expect(view.el.querySelector("main")?.textContent).toContain("This device does not support this page");
            expect(view.el.querySelector('nav a[href="#/ntrip"]')).toBeNull();
            go("overview");
        }
        expect(store.subscriptionCount).toBe(initial);
        expect(query.addListener.mock.calls.length - query.removeListener.mock.calls.length).toBe(1);
        expect(query.removeListener.mock.calls.map(([listener]) => listener))
            .toEqual(query.addListener.mock.calls.slice(0, -1).map(([listener]) => listener));
        go("ntrip");
        store.applyCaps({ "net.enable": [0, 1] }, true);
        expect(view.el.querySelector('nav a[href="#/ntrip"]')).not.toBeNull();
        expect(document.activeElement?.textContent).toBe("Correction");
        expect(document.title).toBe("Correction | SingularXYZ RTK");
        go("correction");
        expect(document.activeElement?.textContent).toBe("Correction");
        expect(view.el.querySelector("fieldset")?.disabled).toBe(true);
        store.setConnection({ state: "online" });
        expect(view.el.querySelector("fieldset")?.disabled).toBe(false);
        expect(clock.count).toBeLessThanOrEqual(1);
    } finally {
        view.destroy();
        view.el.remove();
        media.mockRestore();
    }
    expect(query.addListener).toHaveBeenCalledTimes(query.removeListener.mock.calls.length);
    expect(store.subscriptionCount).toBe(0);
    expect(clock.count).toBe(0);
});

it("announces connection and fix changes only after the throttle window", () => {
    const store = new Store();
    const clock = new ManualClock();
    const view = shell(store, clock, (_route, _supported, lang, scope) => ({ el: overview(store, lang, scope), local: true }));
    document.body.appendChild(view.el);
    try {
        view.start();
        const live = view.el.querySelector('[aria-live="polite"]');
        expect(live?.textContent).toBe("Connecting");
        store.setConnection({ state: "online" });
        store.applyStatus({ gnss: { fix: "single", sats: 9 } });
        clock.advance(4999);
        expect(live?.textContent).toBe("Connecting");
        clock.advance(1);
        expect(live?.textContent).toBe("Connected. Fix SINGLE");
        store.applyStatus({ gnss: { fix: "single", sats: 10 } });
        clock.advance(5000);
        expect(live?.textContent).toBe("Connected. Fix SINGLE");
        expect(clock.count).toBe(0);
        store.applyStatus({ gnss: { fix: "fixed", sats: 11 } });
        expect(live?.textContent).toBe("Fix FIXED");
    } finally {
        view.destroy();
        view.el.remove();
    }
});

it("uses a dash for unavailable or inactive links and highlights cellular power faults", () => {
    const store = new Store();
    const scope = new Lifecycle();
    const view = overview(store, "en", scope);
    const links = [
        view.querySelector<HTMLElement>('[data-card="cellular"] .badge')!,
        // 差分卡第 3 行是 4G NTRIP（前两行为当前来源与龄期）。
        view.querySelector<HTMLElement>('[data-card="corrections"] .readouts > div:nth-child(3) .badge')!,
    ];
    const ntripRow = links[1]!.closest<HTMLElement>(".readouts > div")!;
    const cellCard = view.querySelector<HTMLElement>('[data-card="cellular"]')!;
    try {
        expect(links.map((link) => [link.textContent, link.dataset.shape])).toEqual([
            ["Unavailable", "dash"], ["Unavailable", "dash"],
        ]);
        store.setConnection({ state: "online" });
        store.applyConfig({ "gnss.gga_gate.enabled": false });
        expect(links.map((link) => [link.textContent, link.dataset.shape])).toEqual([
            ["Not supported", "dash"], ["Not supported", "dash"],
        ]);
        // 无 4G 能力时隐藏 4G 卡与 NTRIP 行，而不是展示"不支持"。
        expect(cellCard.closest<HTMLElement>("[hidden]")).not.toBeNull();
        expect(ntripRow.hidden).toBe(true);
        store.applyCaps({ "net.enable": [0, 1] }, true);
        store.applyStatus({ cellular: { phase: "off", ntrip: "idle" } });
        expect(links.map((link) => [link.textContent, link.dataset.shape])).toEqual([["off", "dash"], ["idle", "dash"]]);
        expect(ntripRow.hidden).toBe(false);
        store.applyStatus({ cellular: { phase: "power-fault", ntrip: "error" } });
        expect(links.map((link) => [link.textContent, link.dataset.tone])).toEqual([
            ["power-fault", "danger"], ["error", "danger"],
        ]);
    } finally {
        scope.dispose();
    }
});

it("shows the arbitrated correction source and age, hiding the row without status.corr", () => {
    const store = new Store();
    const scope = new Lifecycle();
    const view = overview(store, "en", scope);
    const srcRow = view.querySelector<HTMLElement>('[data-card="corrections"] .readouts > div:nth-child(1)')!;
    const ageRow = view.querySelector<HTMLElement>('[data-card="corrections"] .readouts > div:nth-child(2)')!;
    try {
        store.setConnection({ state: "online" });
        expect(srcRow.hidden).toBe(true);
        expect(ageRow.hidden).toBe(true);
        store.applyStatus({ corr: { mode: "auto", active: "phone", link: "bt", age_ms: 420 } });
        expect(srcRow.textContent).toContain("Handheld app");
        expect(ageRow.textContent).toContain("0.4 s");
        store.applyStatus({ corr: { mode: "auto", active: "none", link: "none" } });
        expect(srcRow.textContent).toContain("No correction");
        expect(ageRow.hidden).toBe(true);
    } finally {
        scope.dispose();
    }
});
