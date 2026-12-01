// @vitest-environment happy-dom
import { afterEach, expect, it, vi } from "vitest";
import { HttpClient, type HttpResult, type OtaInfo, type RestartReply, type UploadProgress, type XhrPort } from "../../src/core/http";
import { RequestQueue } from "../../src/core/request-queue";
import { Store } from "../../src/core/store";
import { bootConfirmed, bootTarget, checkImage, firmwareOperation } from "../../src/services/firmware-service";

import { ManualClock } from "../fixtures/manual-clock";

const info: OtaInfo = { project: "rtk_main", running: "v2", part: "ota_1", state: "valid", max: 4096, busy: false };

it("requires a fresh version handshake, a changed slot and valid boot state, even for an equal version", () => {
    const target = { device: "Test-Receiver", project: "rtk_main", previousPart: "ota_0", version: "v2" };
    const hello = { fw: "v2", bt_name: target.device };
    expect(bootConfirmed(target, info, hello)).toBe(true);
    expect(bootConfirmed(target, info)).toBe(false);
    expect(bootConfirmed(target, info, { ...hello, fw: "old" })).toBe(false);
    expect(bootConfirmed(target, info, { ...hello, bt_name: "Another-Receiver" })).toBe(false);
    for (const override of [
        { running: "old" }, { project: "different" }, { part: "ota_0" },
        { part: undefined }, { state: "pending_verify" }, { busy: true },
    ]) expect(bootConfirmed(target, { ...info, ...override }, hello)).toBe(false);
});

it("checks exact project bytes and bounds the version field at 32 bytes", () => {
    const header = new Uint8Array(288);
    header[0] = 0xe9;
    new DataView(header.buffer).setUint32(32, 0xabcd5432, true);
    header.fill(0x56, 48, 80);
    header.set(new TextEncoder().encode(info.project), 80);
    expect(checkImage(info, 4096, header.buffer)).toEqual({ version: "V".repeat(32) });
    expect(checkImage(info, 4097, header.buffer)).toBe("fwLarge");
    expect(checkImage(info, 288, header.buffer)).toBe("fwShort");
    expect(checkImage(info, 289, header.buffer.slice(0, 287))).toBe("fwShort");
    expect(checkImage({ ...info, project: "\ufeffrtk_main" }, 4096, header.buffer)).toBe("fwWrongProject");
    expect(checkImage({ ...info, project: "\ud800" }, 4096, header.buffer)).toBe("fwWrongProject");
    new DataView(header.buffer).setUint32(32, 0, true);
    expect(checkImage(info, 4096, header.buffer)).toBe("fwBadFile");
});

it.each([
    [[0xff, 0x31, 0x2e, 0x32], "�1.2"],
    [[0x76, 0x31, 0xe2, 0x82], "v1�"],
    [[0xe2, 0x82, 0x41], "�A"],
    [[0xf0, 0x9f, 0x98], "�"],
    [[0xf0, 0x9f, 0x2e, 0x31], "�.1"],
    [[0xf0, 0x9f, 0xe2, 0x82, 0xac], "�€"],
    [[0xe0, 0x80, 0x80], "���"],
    [[0xed, 0xa0, 0x80], "���"],
    [[0xf4, 0x90, 0x80, 0x80], "����"],
    [[0xef, 0xbb, 0xbf, 0xc3, 0xa9, 0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x9a, 0x80], "\ufeffé中🚀"],
])("decodes the version bytes %j with the V1 replacement policy", (bytes, version) => {
    const header = new Uint8Array(288);
    header[0] = 0xe9;
    new DataView(header.buffer).setUint32(32, 0xabcd5432, true);
    header.set(bytes, 48);
    header.set(new TextEncoder().encode(info.project), 80);
    expect(checkImage(info, 289, header.buffer)).toEqual({ version });
});

it("rejects an image project with a leading BOM even when the rest matches", () => {
    const header = new Uint8Array(288);
    header[0] = 0xe9;
    new DataView(header.buffer).setUint32(32, 0xabcd5432, true);
    header.set(new TextEncoder().encode("\ufeff" + info.project), 80);
    expect(checkImage(info, 289, header.buffer)).toBe("fwWrongProject");
});

/** Creates a manually driven OTA operation and its exclusive session ports. */
function operationFixture() {
    const store = new Store();
    store.beginSession({ t: "hello", proto: 1, bt_name: "Test-Receiver", fw: "v2" });
    const transport = { suspend: vi.fn(), resume: vi.fn(), leave: vi.fn() };
    let finish!: (result: HttpResult<RestartReply>) => void;
    const response = new Promise<HttpResult<RestartReply>>((resolve) => { finish = resolve; });
    const upload = vi.fn((_file: Blob, _onProgress: (event: UploadProgress) => void) => response);
    const rollback = vi.fn(() => response);
    const operation = firmwareOperation(store, { upload, rollback }, transport);
    const file = new File([new Uint8Array(512)], "test.bin");
    return { operation, store, transport, upload, rollback, file, finish };
}

afterEach(() => {
    vi.restoreAllMocks();
    window.sessionStorage.clear();
});

it("suspends at upload, reports each intermediate phase, and leaves only after acceptance", async () => {
    const { operation, store, transport, upload, file, finish } = operationFixture();
    const stages = [operation.state.stage];
    operation.subscribe(() => stages.push(operation.state.stage));
    const first = operation.run(info, "v3", file);
    expect(transport.suspend).toHaveBeenCalledOnce();
    expect(operation.state).toEqual({ stage: "uploading", loaded: 0, total: 512 });
    expect(store.get("op")).toBe("ota.uploading");
    expect(window.dispatchEvent(new Event("beforeunload", { cancelable: true }))).toBe(false);

    const onProgress = upload.mock.calls[0]![1];
    for (const loaded of [64, 128, 256, 384]) {
        onProgress({ loaded, total: 512, lengthComputable: true });
        expect(operation.state).toEqual({ stage: "uploading", loaded, total: 512 });
    }
    onProgress({ loaded: 512, total: 512, lengthComputable: true });
    expect(operation.state).toEqual({ stage: "verifying" });
    expect(store.get("op")).toBe("ota.verifying");
    expect(transport.leave).not.toHaveBeenCalled();
    expect(bootTarget()).toBeUndefined();

    finish({ kind: "ok", value: { rebootMs: 1500, version: "v3" } });
    await first;
    expect(stages).toEqual(["idle", "uploading", "uploading", "uploading", "uploading", "uploading", "verifying", "accepted"]);
    expect(store.get("op")).toBe("rebooting");
    expect(transport.leave).toHaveBeenCalledOnce();
    expect(transport.resume).not.toHaveBeenCalled();
    expect(window.dispatchEvent(new Event("beforeunload", { cancelable: true }))).toBe(true);
    expect(bootTarget()).toEqual({ device: "Test-Receiver", project: "rtk_main", previousPart: "ota_1", version: "v3" });
});

it.each(["busy", "state", "length", "too_large", "bad_image", "validate", "timeout", "aborted", "flash", "disconnected"])
("releases upload ownership and resumes transport for %s", async (err) => {
    const { operation, store, transport, upload, file, finish } = operationFixture();
    const running = operation.run(info, "v3", file);
    const error = { kind: "error", err } as const;
    finish(error);
    await running;
    expect(operation.state).toEqual({ stage: "failed", error });
    expect(store.get("op")).toBe("idle");
    expect(upload).toHaveBeenCalledOnce();
    expect(transport.resume).toHaveBeenCalledOnce();
    expect(transport.leave).not.toHaveBeenCalled();
    expect(window.dispatchEvent(new Event("beforeunload", { cancelable: true }))).toBe(true);
});

it("rejects offline, device busy and concurrent OTA without a second POST", async () => {
    const { operation, store, upload, rollback, file, finish } = operationFixture();
    store.endSession({ state: "offline" });
    await operation.run(info, "v3", file);
    store.beginSession({ t: "hello", proto: 1 });
    await operation.run({ ...info, busy: true }, "v3", file);
    expect(operation.state).toEqual({ stage: "idle" });
    expect(upload).not.toHaveBeenCalled();
    const running = operation.run(info, "v3", file);
    await operation.run(info, "v3", file);
    await operation.run(info, "old");
    expect(upload).toHaveBeenCalledOnce();
    expect(rollback).not.toHaveBeenCalled();
    finish({ kind: "error", err: "aborted" });
    await running;
});

it("uses rollback without upload progress or suspension and drops mismatched boot evidence", async () => {
    const accepted = operationFixture();
    const first = accepted.operation.run(info, "v3");
    expect(accepted.operation.state).toEqual({ stage: "rollback" });
    expect(accepted.transport.suspend).not.toHaveBeenCalled();
    accepted.finish({ kind: "ok", value: { rebootMs: 1500, version: "v3" } });
    await first;
    expect(bootTarget()?.version).toBe("v3");

    const mismatched = operationFixture();
    const second = mismatched.operation.run(info, "v4");
    mismatched.finish({ kind: "ok", value: { rebootMs: 1500, version: "other" } });
    await second;
    expect(mismatched.operation.state.stage).toBe("accepted");
    expect(mismatched.transport.leave).toHaveBeenCalledOnce();
    expect(bootTarget()).toBeUndefined();
});

it("keeps the accepted reboot outcome when sessionStorage is inaccessible", async () => {
    vi.spyOn(window, "sessionStorage", "get").mockImplementation(() => { throw new Error("storage-off"); });
    const { operation, file, finish, transport } = operationFixture();
    const running = operation.run(info, "v3", file);
    finish({ kind: "ok", value: { rebootMs: 1500 } });
    await running;
    expect(bootTarget()).toBeUndefined();
    expect(operation.state.stage).toBe("accepted");
    expect(transport.leave).toHaveBeenCalledOnce();
});

it("honors native 180 s timeout while forward progress keeps resetting the stall deadline", async () => {
    const clock = new ManualClock();
    const listeners = new Map<string, () => void>();
    let advanceBytes!: (event: UploadProgress) => void;
    const abort = vi.fn();
    const xhr: XhrPort<Blob> = {
        timeout: 0, status: 0, responseText: "", open: vi.fn(), send: vi.fn(), setRequestHeader: vi.fn(), abort,
        addEventListener: (type, callback) => { listeners.set(type, callback); },
        upload: { addEventListener: (_type, callback) => { advanceBytes = callback; } },
    };
    const store = new Store();
    store.beginSession({ t: "hello", proto: 1 });
    const transport = { suspend: vi.fn(), resume: vi.fn(), leave: vi.fn() };
    const operation = firmwareOperation(store, new HttpClient(() => xhr, clock), transport);
    const running = operation.run(info, "v3", new File([new Uint8Array(512)], "test.bin"));
    expect(xhr.timeout).toBe(180000);
    for (const loaded of [8, 16, 24, 32]) {
        clock.advance(40000);
        advanceBytes({ loaded, total: 512, lengthComputable: true });
    }
    clock.advance(20000);
    expect(operation.state.stage).toBe("uploading");
    listeners.get("timeout")!();
    await running;
    expect(operation.state).toEqual({ stage: "failed", error: { kind: "error", err: "timeout" } });
    expect(abort).not.toHaveBeenCalled();
    expect(transport.resume).toHaveBeenCalledOnce();
    expect(clock.count).toBe(0);
});

it("blocks GNSS, GGA gate and Bluetooth settings from writing during an OTA", async () => {
    const { operation, store, file, finish } = operationFixture();
    const send = vi.fn(() => true);
    const queue = new RequestQueue(store, new ManualClock(), send);
    queue.connect();
    const running = operation.run(info, "v3", file);
    for (const [key, value] of [
        ["gnss.rate", "10"], ["gnss.gga_gate.enabled", "1"], ["bt.pair_next", "1"],
    ] as const) {
        expect(await queue.request({ t: "set", key, value })).toEqual({ kind: "rejected", err: "busy" });
    }
    expect(send).not.toHaveBeenCalled();
    finish({ kind: "error", err: "aborted" });
    await running;
});
