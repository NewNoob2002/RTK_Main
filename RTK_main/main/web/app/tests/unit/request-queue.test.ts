import { describe, expect, it } from "vitest";
import type { Reply, Request } from "../../src/core/protocol";
import { RequestQueue } from "../../src/core/request-queue";
import { Store } from "../../src/core/store";
import { ManualClock } from "../fixtures/manual-clock";

type Wire = Request & { id: number };
const SAVE = { t: "cmd", name: "save" } as const;
const TABLE = { t: "cmd", name: "ntrip.table" } as const;
const DIAG = { t: "cmd", name: "diag" } as const;

/** Makes a session with a wire recorder and deterministic time. */
function fixture() {
    const store = new Store();
    const clock = new ManualClock();
    const wire: Wire[] = [];
    const queue = new RequestQueue(store, clock, (raw) => { wire.push(JSON.parse(raw) as Wire); return true; });
    store.beginSession({ t: "hello", proto: 1, caps: { "gnss.rate": [1, 5] } });
    queue.connect();
    return { store, clock, wire, queue };
}

/** Acknowledges the selected wire request. */
function ack(queue: RequestQueue, request: Wire, extra?: Partial<Reply>): void {
    queue.receive({ t: "ack", id: request.id, ok: true, ...extra } as Reply);
}

describe("request queue", () => {
    it("wraps 65535 to 1 without using 0", async () => {
        let id = -1;
        const store = new Store();
        const clock = new ManualClock();
        const seen: number[] = [];
        const cycling = new RequestQueue(store, clock, (raw) => {
            id = (JSON.parse(raw) as Wire).id;
            if (id <= 1 || id >= 65534) seen.push(id);
            return true;
        });
        cycling.connect();
        for (let index = 0; index < 65536; index++) {
            const pending = cycling.request(SAVE);
            cycling.receive({ t: "ack", id, ok: true });
            await pending;
        }
        expect(seen).toEqual([1, 65534, 65535, 1]);
        expect(cycling.stats.late).toBe(0);
        expect(clock.count).toBe(0);
    });

    it("applies ordinary, save, exit, unlock and table timeouts and rejects late ACKs", async () => {
        const { queue, clock, wire } = fixture();
        for (const [request, delay] of [
            [{ t: "set", key: "gnss.rate", value: "5" }, 3000], [SAVE, 7500],
            [{ t: "cmd", name: "exit" }, 3000], [{ t: "unlock", token: "token" }, 3000], [TABLE, 33000],
        ] as const) {
            const result = queue.request(request);
            let finished = false;
            void result.then(() => { finished = true; });
            clock.advance(delay - 1);
            await Promise.resolve();
            expect(finished).toBe(false);
            clock.advance(1);
            expect(await result).toEqual({ kind: "unknown" });
            ack(queue, wire[wire.length - 1]!);
        }
        expect(queue.stats).toEqual({ timeouts: 5, late: 5 });
    });

    it("limits ordinary requests to 32 and has a separate one-entry table slot", async () => {
        const { queue, wire } = fixture();
        const pending = Array.from({ length: 32 }, () => queue.request(SAVE));
        expect(await queue.request(SAVE)).toEqual({ kind: "rejected", err: "queue_full" });
        const table = queue.request(TABLE);
        expect(await queue.request(TABLE)).toEqual({ kind: "rejected", err: "busy" });
        expect(wire.map((request) => request.t === "cmd" && request.name)).toEqual(["save", "ntrip.table"]);
        ack(queue, wire[1]!, { mounts: [] });
        expect((await table).kind).toBe("ok");
        queue.disconnect();
        expect(await pending[0]).toEqual({ kind: "unknown" });
        expect(await Promise.all(pending.slice(1))).toEqual(Array(31).fill({ kind: "cancelled" }));
    });

    it("returns UTF-8 too_long without sending and accepts a frame at exactly 1024 bytes", async () => {
        const { queue, wire } = fixture();
        expect(await queue.request({ t: "unlock", token: "测".repeat(350) })).toEqual({ kind: "rejected", err: "too_long" });
        expect(wire).toHaveLength(0);
        const count = 1024 - JSON.stringify({ t: "unlock", token: "", id: 2 }).length;
        const request = queue.request({ t: "unlock", token: "x".repeat(count) });
        expect(JSON.stringify(wire[0]).length).toBe(1024);
        ack(queue, wire[0]!);
        expect((await request).kind).toBe("ok");
    });

    it("matches diag frames by ID and accepts same-ID error ACKs", async () => {
        const { queue, wire } = fixture();
        const diag = queue.request(DIAG);
        queue.receive({ t: "diag", id: 2 });
        ack(queue, wire[0]!);
        expect(queue.stats.late).toBe(2);
        const frame = { t: "diag", id: 1, arena: { req: 50 } } as const;
        queue.receive(frame);
        expect(await diag).toEqual({ kind: "ok", reply: frame });
        const tasks = queue.request({ t: "cmd", name: "diag.tasks" });
        ack(queue, wire[1]!, { ok: false, err: "busy" });
        expect(await tasks).toEqual({ kind: "error", err: "busy" });
        const taskSuccess = queue.request({ t: "cmd", name: "diag.tasks" });
        queue.receive({ t: "diag.tasks", id: 3, task_count: 2 });
        expect((await taskSuccess).kind).toBe("ok");
    });

    it("rejects local invalid settings and operation contention", async () => {
        const { queue, wire, store } = fixture();
        expect(await queue.request({ t: "set", key: "gnss.rate", value: "2" })).toEqual({ kind: "rejected", err: "bad_value" });
        expect(await queue.request({ t: "set", key: "unknown", value: "2" })).toEqual({ kind: "rejected", err: "unknown_key" });
        store.beginOperation("ota.uploading");
        expect(await queue.request(SAVE)).toEqual({ kind: "rejected", err: "busy" });
        expect(wire).toHaveLength(0);
    });

    it("reverts an unknown output edit and sends one catalog refresh", async () => {
        const { queue, wire, store, clock } = fixture();
        store.applyCatalog({ periods: [0, 1000], rows: { GGA: [-1, 1000, 1000, 3] } }, 0);
        const edit = queue.request({ t: "set", key: "gnss.out.gga", value: "0" });
        expect(store.get("pending")["gnss.out.gga"]).toMatchObject({ value: "0" });
        clock.advance(3000);
        expect(await edit).toEqual({ kind: "unknown" });
        expect(store.get("pending")["gnss.out.gga"]).toBeUndefined();
        expect(wire).toMatchObject([{ t: "set" }, { t: "cmd", name: "gnss.catalog" }]);
        ack(queue, wire[0]!);
        clock.advance(3000);
        expect(wire).toHaveLength(2);
    });

    it("never sends a between-steps batch continuation on a reconnected session", async () => {
        const { queue, wire } = fixture();
        const batch = queue.batch([SAVE, SAVE, SAVE]);
        ack(queue, wire[0]!);
        queue.disconnect();
        queue.connect();
        const result = await batch;
        expect(result.applied).toHaveLength(1);
        expect(result.notExecuted.map((entry) => entry.result.kind)).toEqual(["cancelled", "cancelled"]);
        expect(wire).toHaveLength(1);
    });

    it("completes fence data commands with their data frames and treats an ok ACK or a mismatched frame as late", async () => {
        const { queue, wire } = fixture();
        const cases = [["fence.list", "fence.list"], ["fence.get", "fence.get"], ["fence.log", "fence.log"], ["alarm.profile.get", "alarm.profile"]] as const;
        for (const [name, type] of cases) {
            const pending = queue.request({ t: "cmd", name, args: { slot: 0, page: 0 } });
            const sent = wire[wire.length - 1]!;
            expect(sent).toMatchObject({ t: "cmd", name, args: { slot: 0, page: 0 } });
            queue.receive({ t: "ack", id: sent.id, ok: true });
            queue.receive({ t: "diag", id: sent.id, heap_8bit: { free: 1 } } as Reply);
            const frame = type === "alarm.profile" ? { t: type, id: sent.id, rev: 1, items: [] } : { t: type, id: sent.id, items: [] };
            queue.receive(frame as unknown as Reply);
            const result = await pending;
            expect(result.kind).toBe("ok");
            if (result.kind === "ok") expect(result.reply.t).toBe(type);
        }
        const late = queue.stats.late;
        const failing = queue.request({ t: "cmd", name: "fence.get", args: { slot: 9, page: 0 } });
        queue.receive({ t: "ack", id: wire[wire.length - 1]!.id, ok: false, err: "not_found" });
        expect(await failing).toMatchObject({ kind: "error", err: "not_found" });
        expect(queue.stats.late).toBeGreaterThanOrEqual(late);
    });

    it("completes factory.pins.get with factory.pins data frames and forwards pin error fields", async () => {
        const { queue, wire } = fixture();
        const query = queue.request({ t: "cmd", name: "factory.pins.get" });
        const sent = wire[wire.length - 1]!;
        queue.receive({ t: "ack", id: sent.id, ok: true });
        const snapshot = { t: "factory.pins", id: sent.id, state: "pending", applied: false, items: [{ f: 1, d: 9, v: 10 }] } as const;
        queue.receive(snapshot);
        expect(await query).toEqual({ kind: "ok", reply: snapshot });
        expect(queue.stats.late).toBe(1);

        const setReq = queue.request({ t: "cmd", name: "factory.pins.set", args: { pins: "1=10", confirm: 0 } });
        queue.receive({ t: "ack", id: wire[wire.length - 1]!.id, ok: false, err: "pin_conflict", f: 1, gpio: 10 });
        expect(await setReq).toEqual({ kind: "error", err: "pin_conflict", f: 1, gpio: 10 });
    });
});
