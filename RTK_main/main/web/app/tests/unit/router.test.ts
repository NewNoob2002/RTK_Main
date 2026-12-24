import { expect, it, vi } from "vitest";
import { Router, type HashPort, type Route } from "../../src/core/router";
import { Store } from "../../src/core/store";
import { ManualClock } from "../fixtures/manual-clock";

it("guards routes and releases page resources, forwarding heading focus and visibility", () => {
    const store = new Store();
    const clock = new ManualClock();
    let hash = "#/invalid";
    let handler: (() => void) | undefined;
    const port: HashPort = {
        read: () => hash,
        write: (next) => { hash = next; handler?.(); },
        subscribe: (callback) => { handler = callback; return () => { handler = undefined; }; },
    };
    const mounted: [Route, boolean][] = [];
    const focusHeading = vi.fn();
    const setVisible = vi.fn();
    const disconnect = vi.fn();
    const fire = vi.fn();
    const router = new Router(port, store, (route, supported, scope) => {
        mounted.push([route, supported]);
        scope.observe({ disconnect });
        scope.delay(clock, 100, fire);
        scope.add(store.subscribe("status", () => {}));
        return { focusHeading, setVisible };
    });
    router.start();
    router.go("ntrip");
    expect(router.available()).not.toContain("ntrip");
    store.applyCaps({ "net.enable": [0, 1] }, true);
    expect(router.available()).toContain("ntrip");
    expect(mounted).toEqual([["overview", true], ["ntrip", false], ["ntrip", true]]);
    expect(focusHeading).toHaveBeenCalledTimes(3);
    expect(disconnect).toHaveBeenCalledTimes(2);
    expect(store.get("ui").route).toBe("ntrip");
    router.setVisible(false);
    expect(setVisible).toHaveBeenLastCalledWith(false);
    router.stop();
    expect(disconnect).toHaveBeenCalledTimes(3);
    expect(store.subscriptionCount).toBe(0);
    clock.advance(100);
    expect(fire).not.toHaveBeenCalled();
});

it("opens the factory page by default only while the receiver asks for first configuration", () => {
    const store = new Store();
    let hash = "";
    let handler: (() => void) | undefined;
    const port: HashPort = {
        read: () => hash,
        write: (next) => { hash = next; handler?.(); },
        subscribe: (callback) => { handler = callback; return () => { handler = undefined; }; },
    };
    const mounted: Route[] = [];
    const router = new Router(port, store, (route) => { mounted.push(route); return { focusHeading: () => {} }; });
    store.beginSession({ t: "hello", proto: 1, setup: "empty" });
    router.start();
    router.go("overview");
    router.stop();
    store.beginSession({ t: "hello", proto: 1 });
    hash = "";
    router.start();
    router.stop();
    expect(mounted).toEqual(["system/factory", "overview", "overview"]);
});
