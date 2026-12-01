import { expect, it, vi } from "vitest";
import { PositionHistory, enuStep } from "../../src/charts/position-history";
import { decodeFrame, type Hello } from "../../src/core/protocol";
import type { RequestResult } from "../../src/core/request-queue";
import { Store } from "../../src/core/store";
import { TelemetryService } from "../../src/services/telemetry-service";
import { ManualClock } from "../fixtures/manual-clock";

const hello = (): Hello => ({ t: "hello", proto: 1, caps: { tele: ["sats", "pos"] } });
const ack: RequestResult = { kind: "ok", reply: { t: "ack", id: 1, ok: true } };
const decode = (value: unknown) => decodeFrame(JSON.stringify(value));
const flush = () => new Promise<void>((resolve) => setTimeout(resolve, 0));

it("decodes complete satellite snapshots, signed elevation, and unsigned big-endian azimuth", () => {
    const packed = "830ea6016726000300000000";
    expect(decode({ t: "sats", n: 2, age_ms: 420, d: packed })).toEqual({
        dropped: 0, truncated: 0, frame: { t: "sats", age_ms: 420, rows: [
            { system: 3, prn: 14, elevation: -90, azimuth: 359, cn0: 38, used: true },
            { system: 0, prn: 3, elevation: 0, azimuth: 0, cn0: 0, used: false },
        ] },
    });
    expect(decode({ t: "sats", n: 63, age_ms: 2147483647, d: packed.slice(0, 12).repeat(63) }).dropped).toBe(0);
    expect(decode({ t: "sats", n: 0, d: "" }).frame).toEqual({ t: "sats", rows: [] });
    for (const patch of [{ n: 0 }, { n: 1.1 }, { n: 64 }, { age_ms: -1 }, { age_ms: 2147483648 },
        { age_ms: undefined }, { d: packed.toUpperCase() }, { d: "z" + packed.slice(1) },
        { d: "880ea6016726" + packed.slice(12) }, { d: "930e5b016726" + packed.slice(12) },
        { d: "830e5b016726" + packed.slice(12) }, { d: "830ea6016826" + packed.slice(12) }]) {
        expect(decode({ t: "sats", n: 2, age_ms: 1, d: packed, ...patch })).toMatchObject({ dropped: 1, frame: undefined });
    }
});

it("preserves valid position precision, genuine zeroes and absent fields", () => {
    const pos = {
        t: "pos", fix: "fixed", lat: "-31.234567891", lon: "121.123456789", utc: "08:12:33.200",
        alt_mm: 0, geoid_mm: -9876, hacc_mm: 0, diff_age_ds: 12, hdop: 72, pdop: 130, vdop: 110,
        station: 1234, age_ms: 180, speed_mmps: 5, course_cdeg: 12345, sats: 24,
    };
    expect(decode(pos)).toMatchObject({ dropped: 0, frame: pos });
    expect(decode({ t: "pos", fix: "none" }).frame).toEqual({ t: "pos", fix: "none" });
    for (const patch of [{ lat: "90.000000001" }, { lon: "181.000000000" }, { lat: "1.123456789\n" },
        { lon: 1.2345 }, { utc: "18:59:62.123" }, { utc: "24:00:00.000" }, { utc: "01:23:45.678\n" },
        { fix: "none" }, { fix: "future" }, { hacc_mm: -1 }, { course_cdeg: 65535 },
        { hdop: 65535 }, { station: null }, { altitude: 1, alt_mm: 1.1 }, { sats: 256 }]) {
        expect(decode({ ...pos, ...patch })).toMatchObject({ dropped: 1, frame: undefined });
    }
});

it("replaces each telemetry snapshot and clears both streams on a disconnect", () => {
    const store = new Store();
    store.beginSession(hello());
    store.applyTelemetry({ t: "pos", fix: "fixed", lat: "1.000000000", hacc_mm: 20 });
    store.applyTelemetry({ t: "sats", rows: [] });
    store.applyTelemetry({ t: "pos", fix: "none" });
    expect(store.get("telemetry")).toEqual({ pos: { t: "pos", fix: "none" }, sats: { t: "sats", rows: [] } });
    store.endSession({ state: "offline" });
    expect(store.get("telemetry")).toEqual({});
});

it("retains at most 120 samples and keeps the original ENU reference after eviction", () => {
    const history = new PositionHistory();
    history.push({ atMs: 0 });
    expect(history.snapshot()[0]?.enu).toBeUndefined();
    history.push({ atMs: 1000 }, { latDeg: 0, lonDeg: 0, heightM: 5 });
    for (let index = 0; index < 125; index++) {
        history.push({ atMs: 2000 + index * 1000, hacc: 13, hdop: 70, used: 20 },
            { latDeg: 0, lonDeg: 0, heightM: 6 });
    }
    expect(history.snapshot()).toHaveLength(120);
    expect(history.snapshot()[0]).toEqual({ atMs: 7000, hacc: 13, hdop: 70, used: 20,
        enu: { east: 0, north: 0, up: 1 } });
    history.clear();
    history.push({ atMs: 500000 }, { latDeg: 0, lonDeg: 0, heightM: 6 });
    expect(history.snapshot()[0]?.enu).toEqual({ east: 0, north: 0, up: 0 });
    expect([0, 0.08, 0.13, 5].map(enuStep)).toEqual([0.01, 0.05, 0.1, 5]);
});

it("reference-counts pages, coalesces route changes, and restores the subscription on a new session", async () => {
    const store = new Store();
    const request = vi.fn().mockResolvedValue(ack);
    const service = new TelemetryService(store, { request }, new ManualClock());
    const closeSats = service.acquire();
    store.beginSession({ t: "hello", proto: 1 });
    await flush();
    expect(request).not.toHaveBeenCalled();
    store.beginSession(hello());
    await flush();
    const closePos = service.acquire();
    closeSats();
    closeSats();
    await flush();
    expect(request.mock.calls.map(([req]) => req.name)).toEqual(["tele.on"]);
    store.endSession({ state: "offline" });
    store.beginSession(hello());
    await flush();
    closePos();
    const closeNext = service.acquire();
    await flush();
    expect(request.mock.calls.map(([req]) => req.name)).toEqual(["tele.on", "tele.on"]);
    closeNext();
    await flush();
    expect(request.mock.calls.map(([req]) => req.name)).toEqual(["tele.on", "tele.on", "tele.off"]);
});

it("retires the subscription after an in-flight enable loses its ACK, and recognizes old command handlers", async () => {
    const store = new Store();
    const clock = new ManualClock();
    let finish!: (result: RequestResult) => void;
    const request = vi.fn().mockImplementationOnce(() => new Promise<RequestResult>((resolve) => { finish = resolve; }))
        .mockResolvedValueOnce(ack)
        .mockResolvedValueOnce({ kind: "error", err: "unsupported" });
    const service = new TelemetryService(store, { request }, clock);
    store.beginSession(hello());
    const release = service.acquire();
    await flush();
    release();
    finish({ kind: "unknown" });
    await flush();
    clock.advance(1000);
    await flush();
    expect(request.mock.calls.map(([req]) => req.name)).toEqual(["tele.on", "tele.off"]);
    const releaseNext = service.acquire();
    await flush();
    expect(service.supports("sats")).toBe(false);
    releaseNext();
    clock.advance(3000);
    await flush();
    expect(request).toHaveBeenCalledTimes(3);
});
