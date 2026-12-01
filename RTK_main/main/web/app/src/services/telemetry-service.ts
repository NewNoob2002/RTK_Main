// 两个遥测页共用一个连接级订阅，页面切换时合并同步释放和获取。
import type { Clock } from "../core/lifecycle";
import { hasTelemetry } from "../core/protocol";
import type { RequestQueue } from "../core/request-queue";
import type { Store } from "../core/store";

type Session = {
    subscribed: boolean | undefined;
    pending: boolean;
    unsupported: boolean;
};

export class TelemetryService {
    private refs = 0;
    private retry?: number;
    private session?: Session;
    private readonly listeners = new Set<() => void>();

    constructor(private readonly store: Store, private readonly requests: Pick<RequestQueue, "request">,
        private readonly clock: Clock) {
        store.subscribe("conn", () => this.syncSession());
        store.subscribe("op", () => this.schedule());
        this.syncSession();
    }

    /** Keeps streaming while a mounted page has a reference. */
    acquire(): () => void {
        this.refs++;
        this.schedule();
        let released = false;
        return () => {
            if (released) return;
            released = true;
            this.refs--;
            this.schedule();
        };
    }

    /** Reports whether this hello and the receiver's command handler support the stream. */
    supports(stream: "sats" | "pos"): boolean {
        return this.session?.unsupported !== true && hasTelemetry(this.store.get("hello")?.caps, stream);
    }

    /** Notifies mounted views when firmware rejects the subscription command. */
    subscribe(listener: () => void): () => void {
        this.listeners.add(listener);
        return () => { this.listeners.delete(listener); };
    }

    /** A new hello starts with no subscription, irrespective of any previous reply. */
    private syncSession(): void {
        if (this.retry !== undefined) this.clock.clear(this.retry);
        this.retry = undefined;
        this.session = this.store.get("conn").state === "online"
            ? { subscribed: false, pending: false, unsupported: false } : undefined;
        this.schedule();
    }

    /** Lets a route release and acquire its references before comparing desired state. */
    private schedule(): void {
        void Promise.resolve().then(() => this.reconcile());
    }

    /** Serializes subscription changes and retries when an ACK may have been lost. */
    private async reconcile(): Promise<void> {
        const session = this.session;
        const want = this.refs > 0;
        if (!session || session.pending || session.subscribed === want || this.retry !== undefined ||
            this.store.get("op") !== "idle" || (!this.supports("sats") && !this.supports("pos"))) return;

        session.pending = true;
        const result = await this.requests.request({ t: "cmd", name: want ? "tele.on" : "tele.off" });
        if (this.session !== session) return;
        session.pending = false;
        if (result.kind === "ok") {
            session.subscribed = want;
            this.schedule();
            return;
        }
        if (want && result.kind === "error" && result.err !== "busy") {
            session.unsupported = true;
            this.listeners.forEach((listener) => listener());
            return;
        }
        if (result.kind === "unknown") session.subscribed = undefined;
        this.retry = this.clock.set(1000, () => {
            this.retry = undefined;
            this.schedule();
        });
    }
}
