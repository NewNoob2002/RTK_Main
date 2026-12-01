import { describe, expect, it } from "vitest";
import { Store } from "../../src/core/store";

describe("store", () => {
    it("replaces whole status groups, including empty updates, and clears both on new hello and disconnect", () => {
        const store = new Store();
        store.applyStatus({ gnss: { sats: 9, state: "running" }, dev: { uptime_s: 2 } });
        store.applyStatus({ gnss: { state: "failed" } });
        expect(store.get("status")).toEqual({ gnss: { state: "failed" }, dev: { uptime_s: 2 } });
        store.applyStatus({ gnss: {} });
        expect(store.get("status").gnss).toEqual({});
        store.beginSession({ t: "hello", proto: 1, factory: true });
        expect(store.get("status")).toEqual({});
        expect(store.get("factory")).toBe(true);
        store.applyStatus({ bt: { whitelist: [] } });
        store.endSession({ state: "offline" });
        expect(store.get("status")).toEqual({});
        expect(store.get("factory")).toBe(false);
    });

    it("keeps capability buckets independently replaceable", () => {
        const store = new Store();
        store.beginSession({ t: "hello", proto: 1, caps: { "gnss.rate": [1, 2], "gnss.cutoff": [0, 8] } });
        store.applyCaps({ "net.enable": [0, 1], "net.apn": { maxLen: 31 } }, true);
        store.applyCaps({ "gnss.rate": [1] }, false);
        expect(store.get("caps")).toEqual({ "gnss.rate": [1], "net.enable": [0, 1], "net.apn": { maxLen: 31 } });
        store.applyCaps({}, true);
        expect(store.get("caps")).toEqual({ "gnss.rate": [1] });
    });

    it("retains correction capabilities and replaces supplied correction status as a group", () => {
        const store = new Store();
        const caps = { "corr.links": ["bt", "cell"] };
        store.beginSession({ t: "hello", proto: 1, caps });
        store.applyCaps({ "net.enable": [0, 1] }, true);
        expect(store.get("caps")["corr.links"]).toEqual(["bt", "cell"]);
        store.applyCaps(caps, false);
        expect(store.get("caps")["corr.links"]).toEqual(["bt", "cell"]);

        const streaming = { mode: "auto", active: "phone", link: "bt", age_ms: 20, rx: { phone: 250 } };
        store.applyStatus({ corr: streaming });
        store.applyStatus({ dev: { uptime_s: 2 } });
        expect(store.get("status").corr).toEqual(streaming);
        store.applyStatus({ corr: { active: "none", link: "none", rx: { phone: 250 } } });
        expect(store.get("status").corr).toEqual({ active: "none", link: "none", rx: { phone: 250 } });
        store.beginSession({ t: "hello", proto: 1, caps: { "corr.links": ["bt"] } });
        expect(store.get("caps")["corr.links"]).toEqual(["bt"]);
        expect(store.get("status").corr).toBeUndefined();
    });

    it("confirms or rolls back pending settings against their four independent sources", () => {
        const store = new Store();
        store.applyConfig({ "gnss.rate": 1, "net.pass": { set: false } });
        store.beginPending("gnss.rate", "5", 1, "config");
        store.finishPending("gnss.rate", 1, true);
        expect(store.displayValue("gnss.rate")).toBe("5");
        store.applyConfig({ "net.pass": { set: false } });
        expect(store.displayValue("gnss.rate")).toBe("5");
        store.applyConfig({ "gnss.rate": 5, "net.pass": { set: false } });
        expect(store.get("pending")["gnss.rate"]).toBeUndefined();

        const mac = "aa:bb:cc:dd:ee:ff";
        store.beginPending("bt.wl.add", mac, 2, "status:bt");
        store.applyStatus({ bt: { whitelist: [] } });
        expect(store.get("pending")["bt.wl.add"]).toBeDefined();
        store.finishPending("bt.wl.add", 2, true);
        store.applyStatus({ bt: {} });
        expect(store.get("pending")["bt.wl.add"]).toBeDefined();
        store.applyStatus({ bt: { whitelist: [mac.toUpperCase()] } });
        expect(store.get("pending")["bt.wl.add"]).toBeUndefined();

        store.beginPending("gnss.out.gga", "1", 3, "catalog");
        store.finishPending("gnss.out.gga", 3, true);
        store.beginCatalog(4);
        store.beginPending("gnss.out.rmc", "1", 5, "catalog");
        const catalog = { periods: [1000], rows: { GGA: [1000, 1000, 1000, 1] as const } };
        store.applyCatalog(catalog, 4);
        expect(store.get("pending")["gnss.out.gga"]).toBeUndefined();
        expect(store.get("pending")["gnss.out.rmc"]).toBeDefined();
        expect(store.get("catalog")).toEqual(catalog);

        store.beginPending("net.pass", "password", 6, "ack");
        expect(JSON.stringify(store.get("pending"))).not.toContain("password");
        expect(store.displayValue("net.pass")).toEqual({ set: false });
        store.finishPending("net.pass", 6, true);
        expect(store.get("pending")["net.pass"]).toBeUndefined();
        store.beginPending("gnss.rate", "2", 7, "config");
        store.finishPending("gnss.rate", 7, false);
        expect(store.displayValue("gnss.rate")).toBe(5);
    });

    it("keeps a newer config edit pending when the preceding request's config arrives first", () => {
        const store = new Store();
        const key = "gnss.rate";
        store.applyConfig({ [key]: 1 });
        store.beginPending(key, "5", 1, "config");
        store.finishPending(key, 1, true);
        store.beginPending(key, "10", 2, "config");
        store.applyConfig({ [key]: 5 });
        expect(store.get("config")[key]).toBe(5);
        expect(store.get("pending")[key]).toMatchObject({ reqId: 2, value: "10" });
        expect(store.displayValue(key)).toBe("10");
        store.finishPending(key, 2, true);
        store.applyConfig({ [key]: 10 });
        expect(store.get("pending")[key]).toBeUndefined();
        expect(store.displayValue(key)).toBe(10);
    });

    it.each(["bt.wl.add", "bt.wl.del"])("confirms %s on ACK when the whitelist already reflects the edit", (key) => {
        const store = new Store();
        const mac = "aa:bb:cc:dd:ee:ff";
        const before = key === "bt.wl.add" ? [] : [mac.toUpperCase()];
        const after = key === "bt.wl.add" ? [mac.toUpperCase()] : [];
        store.applyStatus({ bt: { whitelist: before } });
        store.beginPending(key, mac, 1, "status:bt");
        store.applyStatus({ bt: { whitelist: after } });
        expect(store.get("pending")[key]).toBeDefined();
        store.finishPending(key, 1, true);
        expect(store.get("pending")[key]).toBeUndefined();

        store.beginPending(key, mac, 2, "status:bt");
        store.finishPending(key, 2, true);
        expect(store.get("pending")[key]).toBeUndefined();
    });

    it("retains dirty drafts across refreshes and invalidates stale source tables", () => {
        const store = new Store();
        store.beginSession({ t: "hello", proto: 1 });
        store.applyCaps({ "ntrip.host": { maxLen: 63 } }, true);
        store.applyConfig({ "ntrip.host": "old" });
        const fetch = store.tableRevision;
        store.applyTable(["Office"], fetch);
        store.editDraft("ntrip.host", "edited");
        expect(store.get("table")).toBeUndefined();
        store.applyTable(["Stale"], fetch);
        expect(store.get("table")).toBeUndefined();
        store.applyConfig({ "ntrip.host": "new" });
        expect(store.get("drafts")["ntrip.host"]).toMatchObject({ value: "edited", deviceChanged: true });
    });

    it("degrades to in-memory preferences if storage fails and enforces operation ownership", () => {
        const store = new Store({
            get: () => { throw new Error("denied"); },
            set: () => { throw new Error("denied"); },
            remove: () => { throw new Error("denied"); },
        });
        expect(store.get("ui").theme).toBe("system");
        store.setTheme("dark");
        store.setLanguage("zh");
        store.setCard("gnss", true);
        expect(store.cardOpen("gnss", false)).toBe(true);
        store.setCard("gnss");
        expect(store.cardOpen("gnss", false)).toBe(false);
        expect(store.get("ui")).toMatchObject({ theme: "dark", lang: "zh" });
        const owner = store.beginOperation("ota.uploading");
        expect(owner).toBeDefined();
        expect(store.beginOperation("resetting")).toBeUndefined();
        expect(store.setOperation(Symbol(), "idle")).toBe(false);
        expect(store.setOperation(owner!, "ota.verifying")).toBe(true);
        expect(store.get("op")).toBe("ota.verifying");
        expect(store.setOperation(owner!, "idle")).toBe(true);
        expect(store.beginOperation("rebooting")).toBeDefined();
    });

    it("only persists UI keys, keeping credentials and factory state in the session", () => {
        const persisted = new Map<string, string>();
        const prefs = {
            get: (key: string) => persisted.get(key) ?? null,
            set: (key: string, value: string) => { persisted.set(key, value); },
            remove: (key: string) => { persisted.delete(key); },
        };
        const store = new Store(prefs);
        store.setTheme("light");
        store.setLanguage("zh");
        store.setCard("network", false);
        store.editDraft("net.pass", "write-only");
        store.setFactory(true);
        expect([...persisted.keys()]).toEqual(["rtk.theme", "rtk.lang", "rtk.card.network"]);
        const reload = new Store(prefs);
        expect(reload.get("ui")).toMatchObject({ theme: "light", lang: "zh" });
        expect(reload.cardOpen("network", true)).toBe(false);
        expect(reload.get("factory")).toBe(false);
        expect(reload.get("drafts")).toEqual({});
    });
});

it("retains in-progress invalid text when capabilities are identical and revokes removed cellular keys", () => {
    const store = new Store();
    const hello = { t: "hello", proto: 1 } as const;
    const cellular = { "net.enable": [0, 1], "net.apn": { maxLen: 31 } } as const;
    store.beginSession(hello);
    store.applyCaps(cellular, true);
    store.applyConfig({ "net.apn": "initial" });
    store.editDraft("net.apn", "still typing");
    store.endSession({ state: "offline" });
    store.beginSession(hello);
    store.applyCaps(cellular, true);
    store.applyConfig({ "net.apn": "initial" });
    expect(store.get("drafts")["net.apn"]).toMatchObject({ value: "still typing" });
    store.beginSession(hello);
    store.applyConfig({});
    expect(store.get("drafts")["net.apn"]).toMatchObject({ invalidated: true });
});
