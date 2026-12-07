import { expect, it } from "vitest";
import { HttpClient, type UploadProgress, type XhrPort } from "../../src/core/http";
import { ManualClock } from "../fixtures/manual-clock";

/** Exposes a deterministic XHR port and manual event controls. */
function fixture() {
    const clock = new ManualClock();
    const listeners = new Map<string, () => void>();
    let progressListener: (progress: UploadProgress) => void = () => {};
    const opens: [string, string, boolean][] = [];
    const calls: string[] = [];
    const headers = new Map<string, string>();
    const headerCalls: [string, string][] = [];
    const xhr: XhrPort<string> & { status: number; responseText: string } = {
        status: 0, responseText: "", timeout: 0,
        upload: { addEventListener: (_event, listener) => { progressListener = listener; } },
        open: (method, path, async) => { opens.push([method, path, async]); },
        setRequestHeader: (name, value) => { headers.set(name, value); headerCalls.push([name, value]); },
        addEventListener: (type, listener) => { listeners.set(type, listener); },
        send: (body) => { calls.push(body ?? "empty"); },
        abort: () => { calls.push("abort"); listeners.get("abort")?.(); },
    };
    const client = new HttpClient(() => xhr, clock);
    return {
        clock, xhr, client, opens, headers, headerCalls, calls,
        signal: (type: string) => listeners.get(type)?.(),
        progress: (loaded: number) => progressListener({ loaded, total: 10, lengthComputable: true }),
    };
}

it("bounds OTA info and rollback independently and preserves server error codes", async () => {
    const { client, xhr, signal, opens } = fixture();
    const info = client.getOtaInfo();
    expect(xhr.timeout).toBe(5000);
    xhr.status = 200;
    xhr.responseText = JSON.stringify({ running: "1.2", project: "rtk", max: 524288, other: null, busy: false });
    signal("load");
    expect(await info).toMatchObject({ kind: "ok", value: { project: "rtk", other: null, busy: false } });
    const rollback = client.rollback();
    expect(xhr.timeout).toBe(15000);
    xhr.status = 409;
    xhr.responseText = '{"err":"no_valid_other"}';
    signal("load");
    expect(await rollback).toEqual({ kind: "error", err: "no_valid_other", status: 409 });
    expect(opens).toEqual([["GET", "/ota/info", true], ["POST", "/ota/rollback", true]]);
});

it("resets the 45-second stall timer only for forward progress and honors the native total timeout", async () => {
    const { client, xhr, clock, headers, calls, progress, signal, opens } = fixture();
    const upload = client.upload("binary", () => {});
    expect(xhr.timeout).toBe(180000);
    expect(headers.get("Content-Type")).toBe("application/octet-stream");
    clock.advance(44000);
    progress(4);
    clock.advance(44000);
    progress(4);
    expect(clock.count).toBe(1);
    clock.advance(1000);
    expect(await upload).toEqual({ kind: "error", err: "timeout" });
    expect(clock.count).toBe(0);
    expect(calls).toEqual(["binary", "abort"]);
    const next = client.upload("binary", () => {});
    signal("timeout");
    expect(await next).toEqual({ kind: "error", err: "timeout" });
    expect(clock.count).toBe(0);
    expect(opens).toEqual([["POST", "/ota", true], ["POST", "/ota", true]]);
});

it("waits for device acceptance after upload bytes reach 100 percent", async () => {
    const { client, xhr, clock, progress, signal } = fixture();
    let settled = false;
    const upload = client.upload("binary", () => {});
    void upload.then(() => { settled = true; });
    progress(10);
    await Promise.resolve();
    expect(settled).toBe(false);
    xhr.status = 200;
    xhr.responseText = '{"ok":true,"reboot_ms":1200,"ver":"2.0"}';
    signal("load");
    expect(await upload).toEqual({ kind: "ok", value: { rebootMs: 1200, version: "2.0" } });
    expect(clock.count).toBe(0);
});

it("hashes PEM bytes with the pure SHA-256 fallback used on plain HTTP", async () => {
    const { sha256Hex } = await import("../../src/core/http");
    const encode = (text: string) => new TextEncoder().encode(text);
    expect(sha256Hex(encode(""))).toBe("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    expect(sha256Hex(encode("abc"))).toBe("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    expect(sha256Hex(encode("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")))
        .toBe("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
});

it("reads CA metadata, uploads with a digest header, and keeps rejection codes", async () => {
    const { client, xhr, signal, opens, headers, headerCalls, calls } = fixture();
    const info = client.getCaInfo("mqtt");
    expect(xhr.timeout).toBe(5000);
    xhr.status = 200;
    xhr.responseText = JSON.stringify({ ok: true, target: "mqtt", state: "time_unknown", size: 1284,
        sha256: "ab".repeat(32), not_after: "2036-11-22", cn: "RTK MQTT Test CA" });
    signal("load");
    expect(await info).toEqual({ kind: "ok", value: { target: "mqtt", state: "time_unknown", size: 1284,
        sha256: "ab".repeat(32), notAfter: "2036-11-22", cn: "RTK MQTT Test CA" } });

    const upload = client.uploadCa("ntrip", "pem-body", "cd".repeat(32));
    expect(opens[1]).toEqual(["POST", "/ca?target=ntrip", true]);
    expect(headers.get("Content-Type")).toBe("application/x-pem-file");
    expect(headerCalls.filter(([name]) => name.toLowerCase() === "content-type"))
        .toEqual([["Content-Type", "application/x-pem-file"]]);
    expect(headers.get("X-Ca-Sha256")).toBe("cd".repeat(32));
    expect(calls[calls.length - 1]).toBe("pem-body");
    xhr.status = 400;
    xhr.responseText = '{"ok":false,"err":"not_ca","code":6}';
    signal("load");
    expect(await upload).toEqual({ kind: "error", err: "not_ca", status: 400, code: 6 });

    const none = client.getCaInfo("http");
    xhr.status = 200;
    xhr.responseText = '{"ok":true,"target":"http","state":"none"}';
    signal("load");
    expect(await none).toEqual({ kind: "ok", value: { target: "http", state: "none" } });
});

it("serializes concurrent CA HTTP requests to at most one in flight and recovers after errors", async () => {
    const clock = new ManualClock();
    interface FakeReq {
        method: string;
        path: string;
        finish: (type: "load" | "error" | "timeout", status?: number, body?: string) => void;
    }
    const active: FakeReq[] = [];
    const started: string[] = [];
    let inFlight = 0;
    let maxInFlight = 0;
    let throwNext = false;

    const client = new HttpClient<string>(() => {
        if (throwNext) {
            throwNext = false;
            throw new Error("xhr-factory-failed");
        }
        const listeners = new Map<string, () => void>();
        let method = "";
        let path = "";
        const xhr: XhrPort<string> & { status: number; responseText: string } = {
            status: 0, responseText: "", timeout: 0,
            upload: { addEventListener: () => {} },
            open: (m, p) => { method = m; path = p; },
            setRequestHeader: () => {},
            addEventListener: (type, listener) => { listeners.set(type, listener); },
            send: () => {
                inFlight += 1;
                maxInFlight = Math.max(maxInFlight, inFlight);
                started.push(method + " " + path);
                const req: FakeReq = {
                    method, path,
                    finish: (type, status = 200, body = "") => {
                        inFlight -= 1;
                        xhr.status = status;
                        xhr.responseText = body;
                        listeners.get(type)?.();
                    },
                };
                active.push(req);
            },
            abort: () => {},
        };
        return xhr;
    }, clock);

    const p1 = client.getCaInfo("mqtt");
    const p2 = client.uploadCa("ntrip", "pem", "ab".repeat(32));
    const p3 = client.deleteCa("http");
    const p4 = client.getCaInfo("http");

    expect(active).toHaveLength(1);
    expect(inFlight).toBe(1);
    expect(started).toEqual(["GET /ca/info?target=mqtt"]);

    // First request fails with network error; queue must still advance to uploadCa.
    active.shift()!.finish("error");
    expect(await p1).toEqual({ kind: "error", err: "disconnected" });
    expect(active).toHaveLength(1);
    expect(started).toEqual(["GET /ca/info?target=mqtt", "POST /ca?target=ntrip"]);

    // Next XHR creation throws synchronously inside exchange (handled as disconnected error) and advances to p4.
    throwNext = true;
    active.shift()!.finish("load", 200, '{"ok":true}');
    expect(await p2).toEqual({ kind: "ok", value: { accepted: true } });
    expect(await p3).toEqual({ kind: "error", err: "disconnected" });

    expect(active).toHaveLength(1);
    expect(started).toEqual([
        "GET /ca/info?target=mqtt",
        "POST /ca?target=ntrip",
        "GET /ca/info?target=http",
    ]);
    active.shift()!.finish("load", 200, '{"ok":true,"target":"http","state":"none"}');
    expect(await p4).toEqual({ kind: "ok", value: { target: "http", state: "none" } });
    expect(inFlight).toBe(0);
    expect(maxInFlight).toBe(1);
});
