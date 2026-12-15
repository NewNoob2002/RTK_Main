// @vitest-environment happy-dom
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";
import { expect, it, vi } from "vitest";
import { HttpClient, type XhrPort } from "../../src/core/http";
import { Lifecycle } from "../../src/core/lifecycle";
import { Store } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { validWebPassword, webAccount } from "../../src/pages/web-account";
import { ManualClock } from "../fixtures/manual-clock";

function fixture() {
    const clock = new ManualClock();
    const store = new Store();
    const sockets: SocketEvents[] = [];
    const onUnauthorized = vi.fn();
    const transport = new Transport("ws://device/ws", (_url, events) => {
        sockets.push(events);
        return { send: () => true, close: () => {} };
    }, clock, store, onUnauthorized);
    const prepare: { method?: string; path?: string; body?: Blob | string; type?: string } = {};
    const events = new Map<string, () => void>();
    const xhr: XhrPort<Blob> & { status: number; responseText: string } = {
        status: 0, responseText: "", timeout: 0,
        upload: { addEventListener: () => {} },
        open: (method, path) => { Object.assign(prepare, { method, path, type: undefined }); },
        send: (body) => { prepare.body = body; },
        setRequestHeader: (_key, value) => { prepare.type = value; },
        addEventListener: (event, callback) => { events.set(event, callback); },
        abort: () => {},
    };
    const http = new HttpClient<Blob>(() => xhr, clock, onUnauthorized);
    const reply = (status: number, body: unknown) => {
        xhr.status = status;
        xhr.responseText = JSON.stringify(body);
        events.get("load")?.();
    };
    return { http, transport, store, clock, sockets, prepare, reply, onUnauthorized };
}

it("handles account queries, password JSON and idempotent logout through the shared HTTP client", async () => {
    const { http, prepare, reply, onUnauthorized } = fixture();
    const me = http.getAuthMe();
    expect(prepare).toMatchObject({ method: "GET", path: "/auth/me" });
    reply(200, { ok: true, user: "admin", default_pw: true, safe_defaults: false });
    expect(await me).toEqual({ kind: "ok", value: { user: "admin", defaultPassword: true, safeDefaults: false } });
    const changed = http.changePassword('old"word', "new\\word");
    expect(prepare).toMatchObject({ method: "POST", path: "/auth/password", type: "application/json",
        body: JSON.stringify({ old: 'old"word', new: "new\\word" }) });
    reply(429, { ok: false, err: "locked", retry_after: 30 });
    expect(await changed).toMatchObject({ kind: "error", err: "locked", status: 429, retryAfter: 30 });
    const logout = http.logout();
    expect(prepare).toMatchObject({ method: "POST", path: "/auth/logout", body: undefined });
    reply(200, { ok: true });
    expect(await logout).toEqual({ kind: "ok", value: true });
    expect(onUnauthorized).not.toHaveBeenCalled();
});

it("redirects via the shared callback on HTTP 401, including an upload, and WS 4401 stops retries", async () => {
    const { http, reply, onUnauthorized, transport, clock, sockets, store } = fixture();
    const upload = http.upload(new Blob(["fixture"]), () => {});
    reply(401, { ok: false, err: "unauthorized" });
    expect(await upload).toMatchObject({ kind: "error", status: 401, err: "unauthorized" });
    expect(onUnauthorized).toHaveBeenCalledTimes(1);
    transport.start();
    sockets[0]?.close(4401);
    sockets[0]?.close(4401);
    clock.advance(60_000);
    transport.reconnect();
    expect(onUnauthorized).toHaveBeenCalledTimes(2);
    expect(sockets).toHaveLength(1);
    expect(clock.count).toBe(0);
    expect(store.get("conn")).toMatchObject({ state: "left", reason: "unauthorized" });
});

it("gates the password form on safe defaults and resets fields after submitting a valid change", async () => {
    const { http, prepare, reply, store, clock, transport } = fixture();
    const scope = new Lifecycle();
    const ctx = { route: "system", lang: "en", supported: true, announce: vi.fn(),
        scope, store, clock, transport, http } as const;
    const account = webAccount(ctx);
    expect(account.el.querySelector("fieldset")?.disabled).toBe(true);
    reply(200, { ok: true, user: "admin", default_pw: true, safe_defaults: true });
    await Promise.resolve();
    expect(account.el.querySelector("fieldset")?.disabled).toBe(true);
    expect(account.el.textContent).toContain("uses safe defaults");

    const view = webAccount(ctx);
    reply(200, { ok: true, user: "admin", default_pw: true, safe_defaults: false });
    await Promise.resolve();
    expect(view.el.textContent).toContain("uses the default password");
    const [old, next] = Array.from(view.el.querySelectorAll("input"));
    const form = view.el.querySelector("form")!;
    old!.value = "old word";
    next!.value = "new word";
    form.dispatchEvent(new Event("submit", { cancelable: true }));
    expect(prepare.body).toBe(JSON.stringify({ old: "old word", new: "new word" }));
    expect([old?.value, next?.value]).toEqual(["", ""]);
    reply(200, { ok: true });
    await Promise.resolve();
    expect(view.el.querySelector("fieldset")?.disabled).toBe(false);
    expect(view.el.querySelector('[role="status"]')?.textContent).toBe("Password changed.");
    expect(validWebPassword(" abc ~")).toBe(true);
    for (const password of ["12345", "a".repeat(64), "password\n", "pass🔒word"]) {
        expect(validWebPassword(password)).toBe(false);
    }
    scope.dispose();
    account.destroy?.();
    view.destroy?.();
});

it("runs the standalone login script with password reveal, server lock countdown and navigation", async () => {
    vi.useFakeTimers();
    const html = readFileSync("../ui/login.html", "utf8");
    const script = /<script>([\s\S]+)<\/script>/.exec(html)![1]!;
    const fetch = vi.fn()
        .mockResolvedValueOnce({ ok: false, json: async () => ({ ok: false, err: "locked", retry_after: 2 }) })
        .mockResolvedValueOnce({ ok: true, json: async () => ({ ok: true }) });
    const replace = vi.fn();
    document.body.innerHTML = /<body>([\s\S]+)<script>/.exec(html)![1]!;
    try {
        runInNewContext(script, { document, navigator: { language: "en" }, fetch,
            location: { replace }, setTimeout, clearTimeout, Date });
        const user = document.querySelector<HTMLInputElement>("#user")!;
        const pass = document.querySelector<HTMLInputElement>("#pass")!;
        const submit = document.querySelector<HTMLButtonElement>("#submit")!;
        const form = document.querySelector("form")!;
        document.querySelector<HTMLButtonElement>("#reveal")!.click();
        expect(pass.type).toBe("text");
        user.value = "admin";
        pass.value = "test password";
        form.dispatchEvent(new Event("submit", { cancelable: true }));
        await vi.advanceTimersByTimeAsync(0);
        expect(fetch).toHaveBeenCalledWith("/auth/login", {
            method: "POST", headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ user: "admin", pass: "test password" }),
        });
        expect(submit.disabled).toBe(true);
        expect(document.querySelector("#status")?.textContent).toContain("2 s");
        await vi.advanceTimersByTimeAsync(2000);
        expect(submit.disabled).toBe(false);
        form.dispatchEvent(new Event("submit", { cancelable: true }));
        await vi.advanceTimersByTimeAsync(0);
        expect(replace).toHaveBeenCalledWith("/");
        expect(pass.value).toBe("");
    } finally {
        document.body.textContent = "";
        vi.useRealTimers();
    }
});
