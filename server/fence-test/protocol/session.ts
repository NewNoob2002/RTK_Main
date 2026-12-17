// 单设备请求会话（S0 v1.0 §3）：ID 持久递增分配、在途数受 caps.max_inflight 约束、
// 10 s 同 ID 同载荷重发（最多 3 次）、最终无应答 → 结果未知（须对账）、设备离线 → 未知。
import { PROTO, V11_OPS } from "./codes.js";
import { realClock, type Clock } from "./clock.js";
import { buildRequest, parseResponse, type Args, type Response } from "./envelope.js";
import type { Schemas } from "./schemas.js";
import { topics } from "./topics.js";
import { byteLength } from "./json.js";

export interface Publisher {
  publish(topic: string, payload: string, qos: 0 | 1): void;
}

export interface TraceEntry {
  at: number;
  sn: string;
  dir: "tx" | "rx" | "note";
  topic?: string;
  id?: number;
  op?: string;
  code?: number;
  bytes?: number;
  payload?: string;
  note?: string;
}

export type Outcome =
  | { kind: "response"; resp: Response; attempts: number; schemaErrors: string[] }
  | { kind: "unknown"; reason: string; attempts: number }
  | { kind: "rejected"; reason: string };

export interface IdStore {
  load(): number;
  save(next: number): void;
}

export interface SessionOptions {
  sn: string;
  publisher: Publisher;
  clock?: Clock;
  idStore?: IdStore;
  schemas?: Schemas;
  maxInflight?: number;
  maxDownBytes?: number;
  respTimeoutMs?: number;
  maxRetries?: number;
  trace?: (e: TraceEntry) => void;
}

interface Pending {
  id: number;
  op: string;
  payload: string;
  attempts: number;
  /** 本请求发出后又发出的其他请求数；超过 ID_CACHE-1 则重发不再安全 */
  issuedAfter: number;
  timer?: unknown;
  resolve: (o: Outcome) => void;
}

export class DeviceSession {
  readonly sn: string;
  private readonly clock: Clock;
  private readonly pending = new Map<number, Pending>();
  private readonly waiting: Array<() => void> = [];
  private nextIdValue: number;
  private online = true;
  maxInflight: number;
  maxDownBytes: number | undefined;
  maxUpBytes: number | undefined;
  private readonly opts: SessionOptions;

  constructor(opts: SessionOptions) {
    this.opts = opts;
    this.sn = opts.sn;
    this.clock = opts.clock ?? realClock;
    this.maxInflight = opts.maxInflight ?? 1;
    this.maxDownBytes = opts.maxDownBytes;
    this.nextIdValue = opts.idStore ? opts.idStore.load() >>> 0 : 1;
  }

  private trace(e: Omit<TraceEntry, "at" | "sn">): void {
    this.opts.trace?.({ at: this.clock.now(), sn: this.sn, ...e });
  }

  /** 分配新 ID（u32 递增，回绕到 0；持久化后才返回）。 */
  allocId(): number {
    const id = this.nextIdValue >>> 0;
    this.nextIdValue = (id + 1) >>> 0;
    this.opts.idStore?.save(this.nextIdValue);
    return id;
  }

  get inflight(): number {
    return this.pending.size;
  }
  isOnline(): boolean {
    return this.online;
  }

  /** 设备在线状态变化。离线：所有在途与排队请求立即结束为 unknown/rejected。 */
  setOnline(v: boolean): void {
    if (this.online === v) return;
    this.online = v;
    this.trace({ dir: "note", note: v ? "设备在线" : "设备离线" });
    if (!v) {
      for (const p of [...this.pending.values()]) this.finish(p, { kind: "unknown", reason: "设备离线，结果未知须对账", attempts: p.attempts });
      const w = this.waiting.splice(0);
      for (const fn of w) fn();
    }
  }

  /** 发送请求。返回的 Promise 总会 resolve（不 reject）。 */
  async request(op: string, args: Args, extra?: { ts?: number }): Promise<Outcome> {
    if (!this.online) return { kind: "rejected", reason: "设备离线" };
    while (this.pending.size >= this.maxInflight) {
      await new Promise<void>((r) => this.waiting.push(r));
      if (!this.online) return { kind: "rejected", reason: "设备离线" };
    }
    const id = this.allocId();
    const payload = buildRequest(id, op, args, extra?.ts);
    if (this.maxDownBytes !== undefined && byteLength(payload) > this.maxDownBytes) {
      return { kind: "rejected", reason: `请求 ${byteLength(payload)} B 超过 max_down_bytes ${this.maxDownBytes}` };
    }
    return new Promise<Outcome>((resolve) => {
      for (const p of this.pending.values()) p.issuedAfter++;
      const p: Pending = { id, op, payload, attempts: 0, issuedAfter: 0, resolve };
      this.pending.set(id, p);
      this.send(p);
    });
  }

  private send(p: Pending): void {
    p.attempts++;
    this.trace({ dir: "tx", topic: topics.req(this.sn), id: p.id, op: p.op, bytes: byteLength(p.payload), payload: p.payload, note: p.attempts > 1 ? `重发 #${p.attempts - 1}` : undefined });
    this.opts.publisher.publish(topics.req(this.sn), p.payload, 1);
    if (!this.pending.has(p.id)) return; // 同步回环下应答可能已在 publish 内到达
    p.timer = this.clock.setTimeout(() => this.onTimeout(p), this.opts.respTimeoutMs ?? PROTO.RESP_TIMEOUT_MS);
  }

  private onTimeout(p: Pending): void {
    if (!this.pending.has(p.id)) return;
    const maxRetries = this.opts.maxRetries ?? PROTO.MAX_RETRIES;
    if (p.attempts - 1 >= maxRetries) {
      this.finish(p, { kind: "unknown", reason: `重发 ${maxRetries} 次后仍无应答`, attempts: p.attempts });
    } else if (p.issuedAfter > PROTO.ID_CACHE - 1) {
      this.finish(p, { kind: "unknown", reason: "其后已发出 >7 个新 ID，设备缓存可能已逐出，禁止重发", attempts: p.attempts });
    } else this.send(p);
  }

  private finish(p: Pending, o: Outcome): void {
    if (p.timer !== undefined) this.clock.clearTimeout(p.timer);
    this.pending.delete(p.id);
    p.resolve(o);
    const next = this.waiting.shift();
    next?.();
  }

  /** 处理 p2/<SN>/resp 的原始载荷。返回是否匹配到在途请求。 */
  handleResponse(bytes: Uint8Array | string): boolean {
    const parsed = parseResponse(bytes);
    const text = typeof bytes === "string" ? bytes : Buffer.from(bytes).toString("utf8");
    if (!parsed.ok) {
      this.trace({ dir: "rx", topic: topics.resp(this.sn), id: parsed.id, bytes: byteLength(text), payload: text, note: `应答非法：${parsed.reason}` });
      // 非法应答若有 id 且匹配在途请求，按协议违规处理但不结束请求（等待重发取得合法应答）
      return false;
    }
    const r = parsed.resp;
    const p = this.pending.get(r.id);
    if (!p) {
      this.trace({ dir: "rx", topic: topics.resp(this.sn), id: r.id, code: r.code, bytes: byteLength(text), payload: text, note: "无匹配在途请求（迟到/重复），忽略" });
      return false;
    }
    let schemaErrors: string[];
    try {
      schemaErrors = this.opts.schemas?.checkResponse(p.op, r).map((e) => `${e.path || "/"} ${e.message}`) ?? [];
    } catch (e) {
      // 缺 Schema 定义属于服务端规范缺口，不能让已匹配的应答被吞掉并最终误报超时。
      schemaErrors = [`Schema 不可用：${e instanceof Error ? e.message : String(e)}`];
    }
    const size = typeof bytes === "string" ? byteLength(bytes) : bytes.length;
    if (V11_OPS.some((op) => op === p.op)) {
      const limit = Math.min(1024, this.maxUpBytes ?? 1024);
      if (size > limit) schemaErrors.push(`应答超过 ${limit} B`);
    }
    this.trace({ dir: "rx", topic: topics.resp(this.sn), id: r.id, op: p.op, code: r.code, bytes: size, payload: text, note: schemaErrors.length ? `应答校验失败：${schemaErrors[0]}` : undefined });
    this.finish(p, { kind: "response", resp: r, attempts: p.attempts, schemaErrors });
    return true;
  }

  /** 丢弃所有状态（SN 重新登记等）。 */
  dispose(): void {
    for (const p of [...this.pending.values()]) this.finish(p, { kind: "rejected", reason: "会话已关闭" });
  }
}
