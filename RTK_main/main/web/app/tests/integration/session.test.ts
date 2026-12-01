import { afterEach, describe, expect, it, vi } from "vitest";
import { once } from "node:events";
import { WebSocket, WebSocketServer } from "ws";
import type { Request } from "../../src/core/protocol";
import { Store } from "../../src/core/store";
import { Transport, type OpenSocket } from "../../src/core/transport";
import { ManualClock } from "../fixtures/manual-clock";

type Wire = Request & { id: number };
let activeServer: WebSocketServer | undefined;
let activeTransport: Transport | undefined;

afterEach(async () => {
    activeTransport?.leave();
    activeTransport = undefined;
    const server = activeServer;
    activeServer = undefined;
    if (server) {
        for (const socket of server.clients) socket.terminate();
        await new Promise<void>((resolve) => { server.close(() => resolve()); });
    }
});

/** Routes the real loopback WebSocket events through the production transport port. */
const openSocket: OpenSocket = (url, events) => {
    const socket = new WebSocket(url);
    socket.on("message", (raw, binary) => events.message(binary ? raw : raw.toString()));
    socket.on("close", events.close);
    socket.on("error", events.error);
    return {
        send(raw) {
            if (socket.readyState !== WebSocket.OPEN) return false;
            socket.send(raw);
            return true;
        },
        close: () => socket.close(),
    };
};

/** Starts an isolated Node WS server with a virtual client timer. */
async function fixture() {
    const server = new WebSocketServer({ host: "127.0.0.1", port: 0, path: "/ws" });
    activeServer = server;
    await once(server, "listening");
    const address = server.address();
    if (typeof address === "string" || !address) throw new Error("Missing WS server address");
    const clock = new ManualClock();
    const store = new Store();
    const transport = new Transport("ws://127.0.0.1:" + address.port + "/ws", openSocket, clock, store);
    activeTransport = transport;
    const peers: WebSocket[] = [];
    const received: Wire[] = [];
    server.on("connection", (socket) => {
        peers.push(socket);
        socket.on("message", (raw) => { received.push(JSON.parse(raw.toString()) as Wire); });
    });
    transport.start();
    return {
        clock, store, transport, received,
        peer: (index: number) => vi.waitFor(() => {
            const socket = peers[index];
            if (!socket) throw new Error("Waiting for client " + index);
            return socket;
        }),
    };
}

/** Sends one JSON value over the test device socket. */
function send(socket: WebSocket, payload: object): void {
    socket.send(JSON.stringify(payload));
}

/** Sends the V1 handshake with separate GNSS and cellular domains. */
function handshake(socket: WebSocket): void {
    send(socket, { t: "hello", proto: 1, bt_name: "RTK-01", factory: true, caps: { "gnss.rate": [1, 5] } });
    send(socket, { t: "caps", cellular: true, caps: { "net.enable": [0, 1], "net.apn": { maxLen: 31 } } });
    send(socket, { t: "config", "gnss.rate": 1, "net.apn": "initial" });
    send(socket, { t: "status", gnss: { state: "running", fix: "float" } });
}

/** Waits for the server to receive a request at the specified index. */
function wireAt(received: Wire[], index: number): Promise<Wire> {
    return vi.waitFor(() => {
        const wire = received[index];
        if (!wire) throw new Error("Waiting for request " + index);
        return wire;
    });
}

const SAVE = { t: "cmd", name: "save" } as const;

describe("real WebSocket integration", () => {
    it("follows 1/2/4/8/8 backoff and resets it only after hello", async () => {
        const { transport, store, clock, peer } = await fixture();
        for (const [index, delay] of [1000, 2000, 4000, 8000, 8000].entries()) {
            (await peer(index)).close();
            await vi.waitFor(() => expect(store.get("conn")).toEqual({ state: "offline", retryMs: delay }));
            clock.advance(delay - 1);
            expect(transport.stats.sockets).toBe(0);
            clock.advance(1);
            expect(transport.stats.reconnects).toBe(index + 1);
        }
        const ready = await peer(5);
        handshake(ready);
        await vi.waitFor(() => expect(store.get("conn").state).toBe("online"));
        ready.close();
        await vi.waitFor(() => expect(store.get("conn")).toEqual({ state: "offline", retryMs: 1000 }));
    });

    it("applies hello, caps, config and status in order and preserves cellular caps on GNSS changes", async () => {
        const { store, peer } = await fixture();
        const changes: string[] = [];
        store.subscribe("hello", (hello) => { if (hello) changes.push("hello"); });
        store.subscribe("caps", (caps) => { if (caps["net.enable"]) changes.push("caps"); });
        store.subscribe("config", (config) => { if (config["gnss.rate"]) changes.push("config"); });
        store.subscribe("status", (status) => { if (status.gnss) changes.push("status"); });
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("status").gnss?.fix).toBe("float"));
        expect(changes).toEqual(["hello", "caps", "config", "status"]);
        expect(store.get("hello")?.bt_name).toBe("RTK-01");
        expect(store.get("config")["gnss.rate"]).toBe(1);
        store.editDraft("gnss.rate", "5");
        store.editDraft("net.apn", "edited");
        send(socket, { t: "caps", caps: { "gnss.rate": [1] } });
        await vi.waitFor(() => expect(store.get("drafts")["gnss.rate"]).toMatchObject({ invalidated: true }));
        expect(store.get("drafts")["net.apn"]).toMatchObject({ value: "edited" });
        expect(store.get("caps")["net.enable"]).toEqual([0, 1]);
    });

    it("settles a disconnect once, retains drafts and never replays queued or sent work", async () => {
        const { store, transport, clock, peer, received } = await fixture();
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("config")["net.apn"]).toBe("initial"));
        store.editDraft("net.apn", "edited");
        const active = transport.requests.request(SAVE);
        const queued = transport.requests.request({ t: "unlock", token: "token" });
        await wireAt(received, 0);
        socket.close();
        expect(await active).toEqual({ kind: "unknown" });
        expect(await queued).toEqual({ kind: "cancelled" });
        expect(store.get("status")).toEqual({});
        expect(store.get("factory")).toBe(false);
        clock.advance(1000);
        const second = await peer(1);
        handshake(second);
        await vi.waitFor(() => expect(store.get("status").gnss?.fix).toBe("float"));
        expect(store.get("drafts")["net.apn"]).toMatchObject({ value: "edited", deviceChanged: false });
        const fresh = transport.requests.request({ t: "cmd", name: "diag" });
        const wire = await wireAt(received, 1);
        expect(wire).toMatchObject({ t: "cmd", name: "diag" });
        send(second, { t: "diag", id: wire.id, arena: {} });
        expect((await fresh).kind).toBe("ok");
        expect(received).toHaveLength(2);
    });

    it("refreshes the catalog after an interrupted output edit without replaying the edit", async () => {
        const { store, transport, clock, peer, received } = await fixture();
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("status").gnss?.fix).toBe("float"));
        const catalog = transport.requests.request({ t: "cmd", name: "gnss.catalog" });
        const first = await wireAt(received, 0);
        send(socket, { t: "ack", id: first.id, ok: true, rows: { GGA: [-1, 1000, 1000, 3] }, periods: [0, 1000] });
        expect((await catalog).kind).toBe("ok");
        const edit = transport.requests.request({ t: "set", key: "gnss.out.gga", value: "0" });
        expect(await wireAt(received, 1)).toMatchObject({ t: "set", key: "gnss.out.gga" });
        socket.close();
        expect(await edit).toEqual({ kind: "unknown" });
        clock.advance(1000);
        const next = await peer(1);
        handshake(next);
        const refresh = await wireAt(received, 2);
        expect(refresh).toMatchObject({ t: "cmd", name: "gnss.catalog" });
        send(next, { t: "ack", id: refresh.id, ok: true, rows: { GGA: [0, 1000, 0, 3] }, periods: [0, 1000] });
        await vi.waitFor(() => expect(store.get("catalog")?.rows.GGA?.[0]).toBe(0));
        expect(received).toHaveLength(3);
    });

    it("aborts a batch on device error and lists the three exact outcome groups", async () => {
        const { transport, peer, store, received } = await fixture();
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("config")["gnss.rate"]).toBe(1));
        const first = { t: "set", key: "gnss.rate", value: "5" } as const;
        const second = { t: "set", key: "net.apn", value: "edited" } as const;
        const last = { t: "set", key: "net.enable", value: "1" } as const;
        const result = transport.requests.batch([first, second, last]);
        const firstWire = await wireAt(received, 0);
        expect(firstWire).toMatchObject(first);
        send(socket, { t: "ack", id: firstWire.id, ok: true });
        const secondWire = await wireAt(received, 1);
        expect(secondWire).toMatchObject(second);
        send(socket, { t: "ack", id: secondWire.id, ok: false, err: "failed" });
        expect(await result).toMatchObject({
            applied: [{ request: first, result: { kind: "ok" } }],
            failedOrUnknown: [{ request: second, result: { kind: "error", err: "failed" } }],
            notExecuted: [{ request: last, result: { kind: "cancelled" } }],
        });
        expect(received).toHaveLength(2);
    });

    it("does not send the final batch entry when the second request has no reply", async () => {
        const { transport, peer, store, received, clock } = await fixture();
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("conn").state).toBe("online"));
        const batch = transport.requests.batch([SAVE, SAVE, SAVE]);
        const first = await wireAt(received, 0);
        send(socket, { t: "ack", id: first.id, ok: true });
        const second = await wireAt(received, 1);
        // 真机每 1 s 下发 status；保持心跳，避免静默看门狗先于 ACK 超时断开
        for (let t = 0; t < 7500; t += 1500) {
            send(socket, { t: "status", dev: { uptime_s: t } });
            await vi.waitFor(() => expect(store.get("status").dev?.uptime_s).toBe(t));
            clock.advance(1500);
        }
        expect(await batch).toMatchObject({
            applied: [{ result: { kind: "ok" } }],
            failedOrUnknown: [{ result: { kind: "unknown" } }],
            notExecuted: [{ result: { kind: "cancelled" } }],
        });
        send(socket, { t: "ack", id: second.id, ok: true });
        await vi.waitFor(() => expect(transport.requests.stats.late).toBe(1));
        expect(received).toHaveLength(2);
    });

    it("allows ordinary work while a source table waits and stops on terminal bye", async () => {
        const { transport, peer, store, clock, received } = await fixture();
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("conn").state).toBe("online"));
        const table = transport.requests.request({ t: "cmd", name: "ntrip.table" });
        const tableWire = await wireAt(received, 0);
        const save = transport.requests.request(SAVE);
        const saveWire = await wireAt(received, 1);
        send(socket, { t: "ack", id: saveWire.id, ok: true });
        expect((await save).kind).toBe("ok");
        send(socket, { t: "ack", id: tableWire.id, ok: true, mounts: ["Office"] });
        expect((await table).kind).toBe("ok");
        expect(store.get("table")).toEqual(["Office"]);
        send(socket, { t: "bye", reason: "idle" });
        await vi.waitFor(() => expect(store.get("conn")).toEqual({ state: "left", reason: "idle" }));
        transport.reconnect();
        clock.advance(60000);
        expect(transport.stats).toMatchObject({ reconnects: 0, sockets: 0 });
        expect(clock.count).toBe(0);
    });

    it("stops on an accepted restart and cancels the remaining local work", async () => {
        const { transport, peer, store, clock, received } = await fixture();
        const socket = await peer(0);
        handshake(socket);
        await vi.waitFor(() => expect(store.get("conn").state).toBe("online"));
        const reboot = transport.requests.request({ t: "cmd", name: "exit" });
        const queued = transport.requests.request(SAVE);
        const request = await wireAt(received, 0);
        send(socket, { t: "ack", id: request.id, ok: true });
        expect((await reboot).kind).toBe("ok");
        expect(await queued).toEqual({ kind: "cancelled" });
        expect(store.get("op")).toBe("rebooting");
        expect(store.get("conn")).toEqual({ state: "left", reason: "exit" });
        clock.advance(60000);
        expect(received).toHaveLength(1);
        expect(transport.stats.sockets).toBe(0);
    });
});
