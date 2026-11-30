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
    const xhr: XhrPort<string> & { status: number; responseText: string } = {
        status: 0, responseText: "", timeout: 0,
        upload: { addEventListener: (_event, listener) => { progressListener = listener; } },
        open: (method, path, async) => { opens.push([method, path, async]); },
        setRequestHeader: (name, value) => { headers.set(name, value); },
        addEventListener: (type, listener) => { listeners.set(type, listener); },
        send: (body) => { calls.push(body ?? "empty"); },
        abort: () => { calls.push("abort"); listeners.get("abort")?.(); },
    };
    const client = new HttpClient(() => xhr, clock);
    return {
        clock, xhr, client, opens, headers, calls,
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
