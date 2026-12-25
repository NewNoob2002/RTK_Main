// 应用级连接。浏览器 WebSocket 由启动代码适配为此接口。
import type { Clock } from "./lifecycle";
import { decodeFrame, type Frame } from "./protocol";
import { RequestQueue } from "./request-queue";
import { hasCap } from "./caps";
import type { Store } from "./store";

const UNAUTHORIZED_CLOSE = 4401;
const BACKOFF_MS = [1000, 2000, 4000, 8000] as const;
// 设备每 1 s 下发 status（HIL 最大间隔约 1.1 s，含源表/写模块期间）。Wi-Fi 断开时 TCP 不会及时报错，
// 浏览器会一直停在 Connected；超过此时长无任何下行帧即判定掉线并重连。
export const STALE_MS = 5000;

export interface SocketEvents {
    message(raw: unknown): void;
    close(code?: number): void;
    error(): void;
}
export interface SocketPort {
    send(raw: string): boolean;
    close(): void;
}
export type OpenSocket = (url: string, events: SocketEvents) => SocketPort;

/** Builds the same-origin WebSocket endpoint. */
export function socketUrl(protocol: string, host: string): string {
    return (protocol === "https:" ? "wss://" : "ws://") + host + "/ws";
}

export class Transport {
    readonly requests: RequestQueue;
    private socket?: SocketPort;
    private retryTimer?: number;
    private staleTimer?: number;
    private attempt = 0;
    private online = false;
    private terminal = false;
    // OTA 上传期间暂停自动重连：单线程 httpd 写 Flash 时重连会抢占 socket（沿用 V1 otaUploading 行为）。
    private suspended = false;
    private connection = 0;
    private dropped = 0;
    private truncated = 0;
    private reconnects = 0;

    /** Binds the singleton connection to its runtime ports. */
    constructor(private readonly url: string, private readonly openSocket: OpenSocket,
        private readonly clock: Clock, private readonly store: Store,
        private readonly onUnauthorized?: () => void) {
        this.requests = new RequestQueue(store, clock, (raw) => this.send(raw), (request) => {
            if (request.t !== "cmd") return;
            if (request.name === "exit" || request.name === "freset") {
                store.beginOperation(request.name === "exit" ? "rebooting" : "resetting");
                this.leave(request.name);
            }
        });
    }

    /** Reports diagnostics without retaining device payloads. */
    get stats(): Readonly<{ dropped: number; truncated: number; reconnects: number; sockets: number }> {
        return { dropped: this.dropped, truncated: this.truncated, reconnects: this.reconnects, sockets: Number(!!this.socket) };
    }

    /** Starts a single connection or leaves an existing attempt in place. */
    start(): void {
        if (this.terminal || this.socket || this.retryTimer !== undefined) return;
        this.open();
    }

    /** Starts a fresh handshake without replaying old requests. */
    reconnect(): void {
        if (this.terminal) return;
        this.closeSocket();
        this.attempt = 0;
        this.store.endSession({ state: "connecting" });
        this.open();
    }

    /** Stops reconnects after a device departure or an accepted OTA restart. */
    leave(reason = "reboot"): void {
        if (this.terminal) return;
        this.terminal = true;
        this.closeSocket();
        this.store.endSession({ state: "left", reason });
    }

    /** Pauses automatic reconnects while an exclusive HTTP upload owns the device; an open socket is kept. */
    suspend(): void {
        if (this.terminal) return;
        this.suspended = true;
        this.disarmStale();
        if (this.retryTimer !== undefined) {
            this.clock.clear(this.retryTimer);
            this.retryTimer = undefined;
        }
    }

    /** Ends a suspension and reconnects at once when the socket was lost during it. */
    resume(): void {
        if (!this.suspended) return;
        this.suspended = false;
        if (this.socket) this.armStale();
        if (this.terminal || this.socket || this.retryTimer !== undefined) return;
        this.attempt = 0;
        this.open();
    }

    /** Sends one serialized frame while the handshake is current. */
    private send(raw: string): boolean {
        try { return this.online && this.socket?.send(raw) === true; } catch { return false; }
    }

    /** Owns a connection attempt and ignores callbacks from earlier sockets. */
    private open(): void {
        const connection = ++this.connection;
        this.store.setConnection({ state: "connecting" });
        if (connection !== this.connection) return;
        try {
            this.socket = this.openSocket(this.url, {
                message: (raw) => { if (connection === this.connection) this.receive(raw); },
                close: (code) => {
                    if (connection !== this.connection) return;
                    if (code === UNAUTHORIZED_CLOSE) {
                        this.leave("unauthorized");
                        this.onUnauthorized?.();
                    } else this.retry();
                },
                error: () => { if (connection === this.connection) this.retry(); },
            });
        } catch { this.retry(); }
    }

    /** Invalidates event handlers before closing a socket and old requests. */
    private closeSocket(): void {
        this.connection++;
        this.online = false;
        if (this.retryTimer !== undefined) {
            this.clock.clear(this.retryTimer);
            this.retryTimer = undefined;
        }
        const socket = this.socket;
        this.socket = undefined;
        this.disarmStale();
        this.requests.disconnect();
        try { socket?.close(); } catch { /* 连接已不可用。 */ }
    }

    /** Schedules the next attempt using capped exponential backoff. */
    private retry(): void {
        this.closeSocket();
        if (this.terminal) return;
        if (this.suspended) {
            // 暂停期间不排重连；由 resume() 或 leave() 决定后续。
            this.store.endSession({ state: "offline" });
            return;
        }
        const delay = BACKOFF_MS[Math.min(this.attempt, BACKOFF_MS.length - 1)] ?? 8000;
        this.attempt++;
        this.retryTimer = this.clock.set(delay, () => {
            this.retryTimer = undefined;
            this.reconnects++;
            this.open();
        });
        this.store.endSession({ state: "offline", retryMs: delay });
    }

    /** Restarts the silence watchdog; OTA suspension owns the socket and is exempt. */
    private armStale(): void {
        this.disarmStale();
        if (this.suspended || this.terminal) return;
        const connection = this.connection;
        this.staleTimer = this.clock.set(STALE_MS, () => {
            this.staleTimer = undefined;
            if (connection === this.connection && !this.suspended) this.retry();
        });
    }

    /** Cancels the silence watchdog. */
    private disarmStale(): void {
        if (this.staleTimer === undefined) return;
        this.clock.clear(this.staleTimer);
        this.staleTimer = undefined;
    }

    /** Counts malformed frames and dispatches the validated protocol events. */
    private receive(raw: unknown): void {
        this.armStale();
        const decoded = decodeFrame(raw);
        this.dropped += decoded.dropped;
        this.truncated += decoded.truncated;
        if (decoded.frame) this.apply(decoded.frame);
    }

    /** Applies session events and ignores application frames before hello. */
    private apply(frame: Frame): void {
        if (frame.t === "bye") {
            // 上传期间的 bye 不设终态：上传失败后仍需 resume() 恢复会话，成功受理则由 leave() 结束。
            if (this.suspended) { this.retry(); return; }
            this.leave(frame.reason ?? "bye");
            return;
        }
        if (frame.t === "hello") {
            if (this.online) this.requests.disconnect();
            this.attempt = 0;
            this.online = true;
            this.requests.connect();
            this.store.beginSession(frame);
            // 围栏固件需要浏览器时间做改动记录；静默发送，失败不打扰用户。
            if (frame.caps && hasCap(frame.caps, "fence")) void this.requests.request({ t: "cmd", name: "time.sync", args: { epoch_ms: Date.now() } });
            return;
        }
        if (!this.online) return;
        switch (frame.t) {
            case "caps": this.store.applyCaps(frame.caps, frame.cellular); break;
            case "config":
                this.store.applyConfig(frame.values);
                this.requests.synchronized();
                break;
            case "status": this.store.applyStatus(frame.groups); break;
            case "ack":
            case "diag":
            case "diag.tasks":
            case "fence.list":
            case "fence.get":
            case "fence.log":
            case "alarm.profile":
            case "factory.pins": this.requests.receive(frame); break;
            case "sats":
            case "pos": this.store.applyTelemetry(frame); break;
        }
    }
}
