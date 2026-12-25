import { describe, expect, it } from "vitest";
import { decodeFrame, utf8Bytes } from "../../src/core/protocol";

/** Decodes a test value as it would appear on the wire. */
function decode(value: unknown) {
    return decodeFrame(JSON.stringify(value));
}

describe("protocol decoder", () => {
    it("rejects invalid JSON, non-objects, unsupported protocol versions and malformed ACKs", () => {
        for (const raw of ["{", "[]", "null", "1", '{}', new Uint8Array(), '{"t":"hello","proto":2}',
            '{"t":"ack","id":0,"ok":true}', '{"t":"ack","id":65536,"ok":true}', '{"t":"ack","id":1,"ok":1}']) {
            expect(decodeFrame(raw)).toEqual(expect.objectContaining({ dropped: 1 }));
        }
        expect(decode({ t: "future" })).toEqual({ dropped: 0, truncated: 0, frame: undefined });
    });

    it("limits actual UTF-8 frame bytes instead of UTF-16 units", () => {
        expect(utf8Bytes("a测😀\ud800")).toBe(11);
        const raw = JSON.stringify({ t: "hello", proto: 1, unused: "测".repeat(331) });
        expect(raw.length).toBeLessThan(1024);
        expect(decodeFrame(raw).dropped).toBe(1);
        const padded = '{"t":"status"}'.padEnd(1024, " ");
        expect(decodeFrame(padded).frame?.t).toBe("status");
        expect(decodeFrame(padded + " ").dropped).toBe(1);
    });

    it("omits malformed fields, preserves empty known groups and ignores unknown groups", () => {
        expect(decode({
            t: "status", unknown: { fix: 4 }, dev: null, gnss: { state: "running", sats: "12", fw: "x".repeat(129) },
            bt: {}, cellular: { csq: 2147483648, ip: "<img src=x>" },
        }).frame).toEqual({ t: "status", groups: { gnss: { state: "running" }, bt: {}, cellular: { ip: "<img src=x>" } } });
        expect(decode({ t: "hello", proto: 1, board: 17, bt_name: "x".repeat(128) }).frame)
            .toEqual({ t: "hello", proto: 1, bt_name: "x".repeat(128) });
    });

    it("decodes correction links and preserves unsigned counters and omitted ages", () => {
        const caps = { "corr.links": ["bt", "cell"] };
        expect(decode({ t: "hello", proto: 1, caps }).frame).toMatchObject({ caps });
        expect(decode({ t: "caps", caps }).frame).toMatchObject({ caps });
        const streaming = {
            mode: "auto", active: "ntrip", link: "cell", age_ms: 0,
            rx: { ntrip: 4294967295, phone: 0 }, drop: 2147483648,
        };
        expect(decode({ t: "status", corr: streaming }).frame)
            .toEqual({ t: "status", groups: { corr: streaming } });
        expect(decode({ t: "status", corr: {
            active: "none", link: "none", age_ms: -1, rx: { phone: 4294967296, ntrip: "1" }, drop: 0.5,
        } }).frame).toEqual({ t: "status", groups: { corr: { active: "none", link: "none", rx: {} } } });
    });

    it("decodes mqtt status group, preserves signed error and unsigned counters, and bounds warn to 0..2", () => {
        const online = { state: "online", err: -5, pub_ok: 4294967295, pub_fail: 0, rx: 12, warn: 1 };
        expect(decode({ t: "status", mqtt: online }).frame)
            .toEqual({ t: "status", groups: { mqtt: online } });
        expect(decode({ t: "status", mqtt: {
            state: "backoff", err: 2147483648, pub_ok: -1, pub_fail: 4294967296, rx: "2", warn: 3,
        } }).frame).toEqual({ t: "status", groups: { mqtt: { state: "backoff" } } });
    });

    it("decodes hw status group, allows omitted pn and bounds flags to uint8", () => {
        const ok = {
            pn: "1221160311112", flags: 128,
            cellular: "running", oled: "fault", radio: "not_installed", tilt: "not_built",
        };
        expect(decode({ t: "status", hw: ok }).frame).toEqual({ t: "status", groups: { hw: ok } });
        expect(decode({ t: "status", hw: {
            flags: 256, pn: 123, cellular: "running", oled: "running",
        } }).frame).toEqual({ t: "status", groups: { hw: { cellular: "running", oled: "running" } } });
        expect(decode({ t: "status", hw: {
            flags: 129, cellular: "not_installed", oled: "not_installed", radio: "not_installed", tilt: "not_installed",
        } }).frame).toEqual({ t: "status", groups: { hw: {
            flags: 129, cellular: "not_installed", oled: "not_installed", radio: "not_installed", tilt: "not_installed",
        } } });
    });

    it("bounds catalog rows and periods without shifting entries in a period mask", () => {
        const names = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_".split("").concat("AA", "BB");
        const rows = Object.fromEntries(names.map((name) => [name, [0, 0, 0, 0]]));
        const response = decode({ t: "ack", id: 1, ok: true, rows, periods: [] });
        expect(response.truncated).toBe(1);
        const frame = response.frame;
        expect(frame?.t === "ack" && Object.keys(frame.catalog?.rows ?? {})).toHaveLength(64);
        const periods = decode({ t: "ack", id: 2, ok: true, rows: { GGA: [0, 0, 0, 7] },
            periods: Array<number>(25).fill(0) });
        expect(periods.truncated).toBe(1);
        expect(periods.frame?.t === "ack" && periods.frame.catalog?.periods).toHaveLength(24);
        expect(decode({ t: "ack", id: 1, ok: true, rows: {}, periods: [0, "x", 2] }).frame)
            .toEqual({ t: "ack", id: 1, ok: true, catalog: undefined });
    });

    it("decodes a full source table whose escaped array would exceed the frame budget", () => {
        const mounts = Array<string>(32).fill("\\".repeat(16));
        const packed = btoa(mounts.join(""));
        expect(decode({ t: "ack", id: 1, ok: true, mounts_b64: packed })).toMatchObject({
            frame: { mounts }, truncated: 0,
        });
        const single = btoa("Office" + "\0".repeat(10));
        expect(decode({ t: "ack", id: 1, ok: true, mounts_b64: single })).toMatchObject({
            frame: { mounts: ["Office"] }, truncated: 0,
        });
        const allEmpty = btoa("\0".repeat(32 * 16));
        expect(decode({ t: "ack", id: 1, ok: true, mounts_b64: allEmpty })).toMatchObject({
            frame: { mounts: [] }, truncated: 0,
        });
        expect(decode({ t: "ack", id: 1, ok: true, mounts_b64: btoa("short") })).toMatchObject({
            frame: { t: "ack", id: 1, ok: true },
        });
        expect(decode({ t: "ack", id: 1, ok: true, mounts_b64: "!!!!" }).frame).toEqual({
            t: "ack", id: 1, ok: true,
        });
        expect(decode({ t: "ack", id: 1, ok: true, mounts_b64: "AA=A" }).frame).toEqual({
            t: "ack", id: 1, ok: true,
        });
    });

    it("bounds whitelist and mount arrays and ignores the superseded draft satellite frame", () => {
        const whitelist = decode({ t: "status", bt: { whitelist: ["a", "b", "c", "d", "e"] } });
        expect(whitelist).toMatchObject({ frame: { groups: { bt: { whitelist: ["a", "b", "c", "d"] } } }, truncated: 1 });
        const mounts = Array.from({ length: 32 }, (_, i) => "M" + String(i).padStart(15, "0"));
        expect(decode({ t: "ack", id: 1, ok: true, mounts })).toMatchObject({
            frame: { mounts }, truncated: 0,
        });
        expect(decode({ t: "ack", id: 1, ok: true, mounts: [...mounts, "EXTRA"] })).toMatchObject({
            frame: { mounts }, truncated: 1,
        });
        expect(decode({ t: "ack", id: 1, ok: true, mounts: [] }).frame).toMatchObject({ mounts: [] });
        const sat = decode({ t: "sat", seq: 1, page: 0, pages: 1,
            rows: Array<readonly number[]>(33).fill([0, 1, 2, 3, 4, 1]) });
        expect(sat).toEqual({ frame: undefined, dropped: 0, truncated: 0 });
    });

    it("normalizes GGA gate, strips password contents and preserves historical numeric values", () => {
        expect(decode({
            t: "config", "gnss.rate": 99, "net.pass": { value: "secret", set: true },
            "ntrip.pass": "secret", irrelevant: true, gga_gate: { enabled: false, min_sats: 8 },
        }).frame).toEqual({ t: "config", values: {
            "gnss.rate": 99, "net.pass": { set: true }, "gnss.gga_gate.enabled": false, "gnss.gga_gate.min_sats": 8,
        } });
    });

    it("decodes diagnostic ID and bounded counters without coercion", () => {
        expect(decode({
            t: "diag", id: 42, heap_8bit: { free: 41 }, arena: { req: 20, a: { actual: 32, req: "x" } }, truncated: true,
        }).frame).toMatchObject({ id: 42, heap_8bit: { free: 41 }, arena: { req: 20, a: { actual: 32 } }, truncated: true });
        expect(decode({ t: "diag.tasks", id: 65535, task_count: 3, tasks: { task: { stack: 4096, hwm: 256 } } }).frame)
            .toMatchObject({ id: 65535, task_count: 3, tasks: { task: { stack: 4096, hwm: 256 } } });
    });

    it("decodes factory.pins capabilities, snapshots, error metadata and setup reasons", () => {
        expect(decode({
            t: "hello", proto: 1, setup: "pins_disabled",
            caps: { "factory.pins": { max: 14 }, "gnss.cutoff": { min: 0, max: 90 }, bad: { max: -1 } },
        }).frame).toMatchObject({
            setup: "pins_disabled",
            caps: { "factory.pins": { max: 14 }, "gnss.cutoff": { min: 0, max: 90 } },
        });
        expect(decode({
            t: "factory.pins", id: 9, state: "pending", applied: false,
            items: [{ f: 1, d: 9, v: 10 }, { f: 2, d: 10 }, { f: 12, d: -1 }],
        })).toEqual({
            dropped: 0, truncated: 0,
            frame: {
                t: "factory.pins", id: 9, state: "pending", applied: false,
                items: [{ f: 1, d: 9, v: 10 }, { f: 2, d: 10 }, { f: 12, d: -1 }],
            },
        });
        expect(decode({ t: "factory.pins", id: 10, state: "none", applied: true, items: [] }).frame)
            .toEqual({ t: "factory.pins", id: 10, state: "none", applied: true, items: [] });
        expect(decode({ t: "ack", id: 10, ok: false, err: "pin_conflict", f: 1, gpio: 10 }).frame)
            .toEqual({ t: "ack", id: 10, ok: false, err: "pin_conflict", f: 1, gpio: 10 });
        for (const malformed of [
            { t: "factory.pins", id: 1, state: "bogus", applied: false, items: [] },
            { t: "factory.pins", id: 1, state: "none", applied: 0, items: [] },
            { t: "factory.pins", id: 1, state: "none", applied: false, items: [{ f: 0, d: 9 }] },
            { t: "factory.pins", id: 1, state: "none", applied: false, items: [{ f: 1, d: 9 }, { f: 1, d: 10 }] },
            { t: "factory.pins", id: 1, state: "none", applied: false, items: [{ f: 1, d: -2 }] },
            { t: "factory.pins", id: 1, state: "none", applied: false, items: [{ f: 1, d: 40 }] },
            { t: "factory.pins", id: 1, state: "none", applied: false, items: [{ f: 1, d: 9, v: -1 }] },
            { t: "factory.pins", id: 1, state: "none", applied: false, items: [{ f: 1, d: 9, v: 40 }] },
        ]) {
            expect(decode(malformed)).toEqual({ frame: undefined, dropped: 1, truncated: 0 });
        }
    });
});
