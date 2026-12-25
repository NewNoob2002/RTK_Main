// 普通请求串行，NTRIP 源表单独等待。连接更换时丢弃所有旧请求。
import { settingError } from "./caps";
import type { Clock } from "./lifecycle";
import { MAX_FRAME_BYTES, MAX_REQUEST_ID, utf8Bytes, type Request, type Reply } from "./protocol";
import type { Store } from "./store";
import { settingFor } from "../schema/settings";

const MAX_ORDINARY_REQUESTS = 32;
const ACK_MS = 3000;
const SAVE_MS = 7500;
const TABLE_MS = 33000;

export type RequestResult =
    | { readonly kind: "ok"; readonly reply: Reply }
    | { readonly kind: "error"; readonly err: string; readonly f?: number; readonly gpio?: number }
    | { readonly kind: "rejected"; readonly err: string }
    | { readonly kind: "unknown" | "cancelled" };

type Job = {
    readonly request: Request;
    readonly resolve: (result: RequestResult) => void;
};
type Sent = Job & { id: number; timer: number; tableRevision?: number };
type BatchEntry = Readonly<{ request: Request; result: RequestResult }>;
export interface BatchResult {
    readonly applied: readonly BatchEntry[];
    readonly failedOrUnknown: readonly BatchEntry[];
    readonly notExecuted: readonly BatchEntry[];
}
export interface BatchHooks {
    readonly onStep?: (index: number, request: Request) => void;
    readonly onApplied?: (index: number, request: Request, result: RequestResult) => void;
}

/** 只返回数据帧、不以 ack 完成的命令；alarm.profile.get 的回复类型是 alarm.profile。 */
const DATA_REPLY: ReadonlyMap<string, string> = new Map([
    ["diag", "diag"], ["diag.tasks", "diag.tasks"], ["fence.list", "fence.list"], ["fence.get", "fence.get"],
    ["fence.log", "fence.log"], ["alarm.profile.get", "alarm.profile"], ["factory.pins.get", "factory.pins"],
]);

/** Returns the command name when this request is a command. */
function command(request: Request): string | undefined {
    return request.t === "cmd" ? request.name : undefined;
}

export class RequestQueue {
    private lastId = 0;
    private generation = 0;
    private online = false;
    private settling = false;
    private refreshNeeded = false;
    private refreshAfterSync = false;
    private absorbOwnOutConfig = false;
    private catalogWaiters: ((result: RequestResult) => void)[] = [];
    private activeCatalogWaiters: ((result: RequestResult) => void)[] = [];
    private active?: Sent;
    private table?: Sent;
    private readonly waiting: Job[] = [];
    private readonly timedOutIds = new Set<number>();
    private lateCount = 0;
    private timeoutCount = 0;

    /** Binds a queue to one transport and store. */
    constructor(
        private readonly store: Store,
        private readonly clock: Clock,
        private readonly send: (raw: string) => boolean,
        private readonly accepted: (request: Request) => void = () => {},
    ) {}

    /** Exposes counters without retaining request or credential contents. */
    get stats(): Readonly<{ late: number; timeouts: number }> {
        return { late: this.lateCount, timeouts: this.timeoutCount };
    }

    /** Indicates whether a request is still queued or in flight. */
    get busy(): boolean {
        return !!(this.active || this.table || this.waiting.length);
    }

    /** Indicates whether an output catalog query is queued or in flight. */
    get catalogLoading(): boolean {
        return this.refreshNeeded || (this.active !== undefined && command(this.active.request) === "gnss.catalog");
    }

    /** Opens request submission for the established session. */
    connect(): void {
        this.online = true;
        this.absorbOwnOutConfig = false;
    }

    /** Coalesces output catalog refreshes through a single queue-owned slot. */
    refreshCatalog(fromConfig = false): Promise<RequestResult> {
        if (!this.online) return Promise.resolve({ kind: "rejected", err: "disconnected" });
        if (fromConfig && this.absorbOwnOutConfig) {
            this.absorbOwnOutConfig = false;
            if (this.active && command(this.active.request) === "gnss.catalog") {
                return new Promise((resolve) => { this.activeCatalogWaiters.push(resolve); });
            }
            if (this.refreshNeeded) {
                return new Promise((resolve) => { this.catalogWaiters.push(resolve); });
            }
        }
        return new Promise((resolve) => {
            this.catalogWaiters.push(resolve);
            this.refreshNeeded = true;
            this.pump();
        });
    }

    /** Updates the output catalog once a replacement session has received its config. */
    synchronized(): void {
        if (!this.online || !this.refreshAfterSync) return;
        this.refreshAfterSync = false;
        this.refreshNeeded = true;
        this.pump();
    }

    /** Settles old requests once and prevents batch continuations across sessions. */
    disconnect(): void {
        this.online = false;
        const interrupted = this.active?.request;
        if (interrupted?.t === "set" && interrupted.key.startsWith("gnss.out.")) this.refreshAfterSync = true;
        this.refreshNeeded = false;
        this.absorbOwnOutConfig = false;
        this.generation++;
        this.timedOutIds.clear();
        for (const resolve of this.catalogWaiters.splice(0)) resolve({ kind: "cancelled" });
        const sent = [this.active, this.table];
        this.active = this.table = undefined;
        for (const job of this.waiting.splice(0)) job.resolve({ kind: "cancelled" });
        for (const job of sent) {
            if (!job) continue;
            this.clock.clear(job.timer);
            this.settle(job, { kind: "unknown" });
        }
    }

    /** Submits one request and resolves to its wire or local outcome. */
    request(request: Request): Promise<RequestResult> {
        if (!this.online) return Promise.resolve({ kind: "rejected", err: "disconnected" });
        if (this.store.get("op") !== "idle") return Promise.resolve({ kind: "rejected", err: "busy" });
        const isTable = command(request) === "ntrip.table";
        if (isTable && this.table) return Promise.resolve({ kind: "rejected", err: "busy" });
        if (!isTable && this.waiting.length + Number(!!this.active) >= MAX_ORDINARY_REQUESTS) {
            return Promise.resolve({ kind: "rejected", err: "queue_full" });
        }
        // 调用方在等待期间仍能编辑表单，请求使用提交时的值。
        return new Promise((resolve) => {
            const job = { request: { ...request }, resolve };
            if (isTable) this.transmit(job, true);
            else {
                this.waiting.push(job);
                this.pump();
            }
        });
    }

    /** Runs a batch in order and reports exactly which requests were attempted. */
    async batch(requests: readonly Request[], hooks?: BatchHooks): Promise<BatchResult> {
        const generation = this.generation;
        const applied: BatchEntry[] = [];
        const failedOrUnknown: BatchEntry[] = [];
        const notExecuted: BatchEntry[] = [];
        let aborted = false;
        const copies = requests.map((item) => ({ ...item }));
        for (let i = 0; i < copies.length; i++) {
            const request = copies[i]!;
            let result: RequestResult;
            if (aborted || this.generation !== generation) result = { kind: "cancelled" };
            else {
                hooks?.onStep?.(i, request);
                result = await this.request(request);
            }
            const entry = { request, result };
            if (result.kind === "ok") {
                applied.push(entry);
                hooks?.onApplied?.(i, request, result);
            } else {
                aborted = true;
                if (result.kind === "cancelled") notExecuted.push(entry);
                else failedOrUnknown.push(entry);
            }
        }
        return { applied, failedOrUnknown, notExecuted };
    }

    /** Matches an acknowledgement or diagnostic reply with the relevant slot. */
    receive(reply: Reply): void {
        const isTable = this.table?.id === reply.id;
        const sent = isTable ? this.table : this.active;
        const name = sent && command(sent.request);
        const dataType = name === undefined ? undefined : DATA_REPLY.get(name);
        const matches = reply.t === "ack" ? !reply.ok || dataType === undefined : reply.t === (dataType ?? name);
        if (!sent || sent.id !== reply.id || !matches) {
            this.lateCount++;
            return;
        }
        this.clock.clear(sent.timer);
        const result: RequestResult = reply.t === "ack" && !reply.ok
            ? {
                kind: "error",
                err: reply.err ?? "failed",
                ...(reply.f !== undefined && { f: reply.f }),
                ...(reply.gpio !== undefined && { gpio: reply.gpio }),
            }
            : { kind: "ok", reply };
        this.finish(sent, isTable, result);
    }

    /** Advances the allocator without reusing an ID that may receive a late reply. */
    private nextId(): number | undefined {
        for (let count = 0; count < MAX_REQUEST_ID; count++) {
            this.lastId = (this.lastId % MAX_REQUEST_ID) + 1;
            if (this.lastId !== this.active?.id && this.lastId !== this.table?.id &&
                !this.timedOutIds.has(this.lastId)) return this.lastId;
        }
        return undefined;
    }

    /** Drains locally rejected jobs and otherwise keeps one ordinary job in flight. */
    private pump(): void {
        while (this.online && !this.active && !this.settling) {
            // 刷新目录不占公共队列名额，队列满时仍可完成已执行输出的同步。
            let job: Job | undefined;
            if (this.refreshNeeded) {
                this.refreshNeeded = false;
                const waiters = this.catalogWaiters.splice(0);
                this.activeCatalogWaiters = waiters;
                job = {
                    request: { t: "cmd", name: "gnss.catalog" },
                    resolve: (res) => { for (const w of this.activeCatalogWaiters.splice(0)) w(res); },
                };
            } else {
                job = this.waiting.shift();
            }
            if (!job) return;
            this.transmit(job, false);
        }
    }

    /** Validates, sends and starts the deadline for a job that reached a slot. */
    private transmit(job: Job, isTable: boolean): void {
        const id = this.nextId();
        const request = job.request;
        if (id === undefined || this.store.get("op") !== "idle") {
            job.resolve({ kind: "rejected", err: "busy" });
            return;
        }
        const raw = JSON.stringify({ ...request, id });
        if (raw.length > MAX_FRAME_BYTES || utf8Bytes(raw) > MAX_FRAME_BYTES) {
            job.resolve({ kind: "rejected", err: "too_long" });
            return;
        }
        const setting = request.t === "set" ? settingFor(request.key) : undefined;
        let err: string | undefined;
        if (request.t === "set") {
            err = settingError(this.store.get("caps"), this.store.get("catalog"), request.key, request.value);
            if (!err && setting?.factory && !this.store.get("factory")) err = "locked";
        } else if (!(request.t === "unlock" ? request.token : request.name)) {
            err = "bad_value";
        }
        if (err) {
            job.resolve({ kind: "rejected", err });
            return;
        }
        if (!this.send(raw)) {
            job.resolve({ kind: "rejected", err: "disconnected" });
            return;
        }
        const name = command(request);
        const sent: Sent = { ...job, id, timer: this.clock.set(
            isTable ? TABLE_MS : name === "save" ? SAVE_MS : ACK_MS,
            () => this.expire(sent, isTable),
        ) };
        if (isTable) {
            sent.tableRevision = this.store.tableRevision;
            this.table = sent;
        } else this.active = sent;
        if (request.t === "set" && setting) this.store.beginPending(request.key, request.value, id, setting.clearBy);
        if (name === "gnss.catalog") this.store.beginCatalog(id);
    }

    /** Marks an unanswered request unknown and keeps its ID reserved until disconnection. */
    private expire(sent: Sent, isTable: boolean): void {
        this.timedOutIds.add(sent.id);
        this.timeoutCount++;
        this.finish(sent, isTable, { kind: "unknown" });
    }

    /** Detaches a completed job before notifying subscribers and draining the queue. */
    private finish(sent: Sent, isTable: boolean, result: RequestResult): void {
        if (isTable) this.table = undefined;
        else this.active = undefined;
        this.settling = true;
        try { this.settle(sent, result); } finally { this.settling = false; }
        this.pump();
    }

    /** Applies a request outcome to pending, catalog, source table or factory state. */
    private settle(sent: Sent, result: RequestResult): void {
        const { request, id } = sent;
        const name = command(request);
        if (request.t === "set") this.store.finishPending(request.key, id, result.kind === "ok");
        if (request.t === "unlock" && (result.kind === "ok" || result.kind === "error")) {
            this.store.setFactory(result.kind === "ok");
        }
        if (result.kind === "ok" && result.reply.t === "ack") {
            if (name === "gnss.catalog" && result.reply.catalog) this.store.applyCatalog(result.reply.catalog, id);
            if (name === "ntrip.table" && result.reply.mounts && sent.tableRevision !== undefined) {
                this.store.applyTable(result.reply.mounts, sent.tableRevision);
            }
        }
        if (name === "gnss.catalog") this.absorbOwnOutConfig = false;
        sent.resolve(result);
        if (result.kind === "ok") this.accepted(request);
        if (this.online && request.t === "set" && request.key.startsWith("gnss.out.") &&
            (result.kind === "ok" || result.kind === "unknown")) {
            this.refreshNeeded = true;
            if (result.kind === "ok") this.absorbOwnOutConfig = true;
        }
    }
}
