// OTA 上传期间暂停重连（V1 otaUploading 等价行为）的单元测试。
import { describe, expect, it } from "vitest";
import { Store } from "../../src/core/store";
import { Transport, type SocketEvents } from "../../src/core/transport";
import { ManualClock } from "../fixtures/manual-clock";

/** Builds a transport whose sockets are recorded for manual event injection. */
function harness() {
    const clock = new ManualClock();
    const store = new Store();
    const sockets: SocketEvents[] = [];
    const transport = new Transport("ws://device/ws", (_url, events) => {
        sockets.push(events);
        return { send: () => true, close: () => undefined };
    }, clock, store);
    return { clock, store, sockets, transport };
}

const HELLO = JSON.stringify({ t: "hello", proto: 1 });

describe("Transport suspension for exclusive uploads", () => {
    it("does not reconnect while suspended and reconnects at once on resume", () => {
        const { clock, sockets, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        transport.suspend();
        sockets[0]?.close();
        clock.advance(60_000);
        expect(sockets).toHaveLength(1);
        expect(clock.count).toBe(0);
        transport.resume();
        expect(sockets).toHaveLength(2);
    });

    it("cancels a pending backoff timer when suspension starts", () => {
        const { clock, sockets, transport } = harness();
        transport.start();
        sockets[0]?.close();
        expect(clock.count).toBe(1);
        transport.suspend();
        expect(clock.count).toBe(0);
        clock.advance(60_000);
        expect(sockets).toHaveLength(1);
    });

    it("treats bye during suspension as a recoverable loss, not a terminal departure", () => {
        const { sockets, store, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        transport.suspend();
        sockets[0]?.message(JSON.stringify({ t: "bye", reason: "idle" }));
        expect(store.get("conn").state).toBe("offline");
        transport.resume();
        expect(sockets).toHaveLength(2);
    });

    it("keeps an open socket during suspension and resume is then a no-op", () => {
        const { sockets, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        transport.suspend();
        transport.resume();
        expect(sockets).toHaveLength(1);
    });

    it("stays terminal when an accepted upload leaves during suspension", () => {
        const { clock, sockets, store, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        transport.suspend();
        transport.leave("ota");
        transport.resume();
        clock.advance(60_000);
        expect(sockets).toHaveLength(1);
        expect(store.get("conn").state).toBe("left");
    });
});
