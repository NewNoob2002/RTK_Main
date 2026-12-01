// Wi-Fi 断开时 TCP 不报错：静默看门狗须在 STALE_MS 内把 Connected 改为离线并重连（HIL 2026-12-01）。
import { describe, expect, it } from "vitest";
import { Store } from "../../src/core/store";
import { STALE_MS, Transport, type SocketEvents } from "../../src/core/transport";
import { ManualClock } from "../fixtures/manual-clock";

function harness() {
    const clock = new ManualClock();
    const store = new Store();
    const sockets: SocketEvents[] = [];
    let closed = 0;
    const transport = new Transport("ws://device/ws", (_url, events) => {
        sockets.push(events);
        return { send: () => true, close: () => { closed++; } };
    }, clock, store);
    return { clock, store, sockets, transport, closed: () => closed };
}

const HELLO = JSON.stringify({ t: "hello", proto: 1 });
const STATUS = JSON.stringify({ t: "status", dev: { uptime_s: 1 } });

describe("Transport silence watchdog", () => {
    it("stays online while status frames keep arriving", () => {
        const { clock, store, sockets, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        for (let i = 0; i < 20; i++) { clock.advance(1000); sockets[0]?.message(STATUS); }
        expect(store.get("conn").state).toBe("online");
        expect(sockets).toHaveLength(1);
    });

    it("goes offline and reconnects after STALE_MS of silence", () => {
        const { clock, store, sockets, transport, closed } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        clock.advance(STALE_MS - 1);
        expect(store.get("conn").state).toBe("online");
        clock.advance(1);
        expect(store.get("conn").state).toBe("offline");
        expect(closed()).toBe(1);
        clock.advance(1000);
        expect(sockets).toHaveLength(2);
    });

    it("ignores silence while an upload suspends the transport", () => {
        const { clock, store, sockets, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        transport.suspend();
        clock.advance(STALE_MS * 10);
        expect(store.get("conn").state).toBe("online");
        transport.resume();
        clock.advance(STALE_MS);
        expect(store.get("conn").state).toBe("offline");
    });

    it("leaves no watchdog timer after a terminal departure", () => {
        const { clock, sockets, transport } = harness();
        transport.start();
        sockets[0]?.message(HELLO);
        transport.leave();
        expect(clock.count).toBe(0);
    });
});
