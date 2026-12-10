// 离线排队（S0 v1.0 §6.3）：设备离线时的写意图以"原始前提"入队，默认 TTL 300 s（now >= expires_at 即过期）。
// 恢复在线后按设备串行处理；每条发送前重验 TTL / 能力 / 前提（槽版本与基线不符 → conflict，不发送，不自动改前提）。
// 终态保留供 UI 展示。纯内存实现，持久化通过 snapshot()/restore() 交给调用方。
import { PROTO } from "./codes.js";
import type { ApiResult, FenceClient } from "./client.js";
import { describe } from "./client.js";
import type { Args } from "./envelope.js";
import type { Baseline } from "./sync.js";

export type QueueStatus = "pending" | "sending" | "done" | "expired" | "conflict" | "discarded" | "failed" | "unknown";

export interface QueueIntent {
  op: "fence.put" | "fence.patch" | "fence.del" | "alarm.profile.set";
  args: Args;
}
export interface QueueItem {
  qid: number;
  sn: string;
  intent: QueueIntent;
  created_at: number;
  expires_at: number;
  status: QueueStatus;
  /** 终态说明 */
  note?: string;
  finished_at?: number;
  result?: unknown;
}

export const WRITE_OPS = new Set(["fence.put", "fence.patch", "fence.del", "alarm.profile.set"]);

export class OfflineQueue {
  private items: QueueItem[] = [];
  private seq = 0;
  private readonly draining = new Set<string>();
  constructor(
    private readonly now: () => number = Date.now,
    private readonly ttlMs: number = PROTO.OFFLINE_TTL_MS,
    private readonly onChange?: (item: QueueItem) => void,
  ) {}

  enqueue(sn: string, intent: QueueIntent, ttlMs?: number): QueueItem {
    const t = this.now();
    if (!WRITE_OPS.has(intent.op)) throw new Error(`不可排队的操作 ${intent.op}`);
    const item: QueueItem = { qid: ++this.seq, sn, intent, created_at: t, expires_at: t + (ttlMs ?? this.ttlMs), status: "pending" };
    this.items.push(item);
    this.onChange?.(item);
    return item;
  }

  list(sn?: string): QueueItem[] {
    return this.items.filter((i) => !sn || i.sn === sn).map((i) => ({ ...i }));
  }
  pendingCount(sn: string): number {
    return this.items.filter((i) => i.sn === sn && i.status === "pending").length;
  }
  snapshot(): QueueItem[] {
    return this.items.map((i) => ({ ...i }));
  }
  restore(items: QueueItem[]): void {
    this.items = items.map((i) => ({ ...i, status: i.status === "sending" ? "unknown" : i.status }));
    this.seq = this.items.reduce((m, i) => Math.max(m, i.qid), 0);
  }
  /** 设备 SN 被复用/重新登记：该设备所有未完成条目丢弃。 */
  discardAll(sn: string, why: string): void {
    for (const i of this.items) if (i.sn === sn && (i.status === "pending" || i.status === "sending")) this.finish(i, "discarded", why);
  }
  removeDevice(sn: string): void {
    this.items = this.items.filter((i) => i.sn !== sn);
  }
  /** 手动丢弃一条待处理意图。 */
  discard(qid: number, why = "用户丢弃"): boolean {
    const i = this.items.find((x) => x.qid === qid);
    if (!i || i.status !== "pending") return false;
    this.finish(i, "discarded", why);
    return true;
  }
  /** 把超期未处理条目标成 expired（定时扫描用）。 */
  sweep(): number {
    let n = 0;
    const t = this.now();
    for (const i of this.items) if (i.status === "pending" && t >= i.expires_at) (this.finish(i, "expired", "离线期间超过 TTL"), n++);
    return n;
  }
  /** 清理已完成条目的历史（保留最近 keep 条终态）。 */
  prune(keep = 200): void {
    const done = this.items.filter((i) => i.status !== "pending" && i.status !== "sending");
    const drop = new Set(done.slice(0, Math.max(0, done.length - keep)));
    this.items = this.items.filter((i) => !drop.has(i));
  }

  private finish(i: QueueItem, status: QueueStatus, note: string, result?: unknown): void {
    i.status = status;
    i.note = note;
    i.finished_at = this.now();
    if (result !== undefined) i.result = result;
    this.onChange?.(i);
  }

  /**
   * 按序处理某设备的待发条目。getBaseline 应返回最新基线；每次写成功后调用 onWritten 让调用方刷新基线。
   * 返回本次处理的条目。
   */
  async drain(sn: string, client: FenceClient, getBaseline: () => Baseline | undefined, onWritten?: () => Promise<void>, canSend = () => true): Promise<QueueItem[]> {
    if (this.draining.has(sn)) return [];
    this.draining.add(sn);
    const out: QueueItem[] = [];
    try {
      for (const item of this.items.filter((i) => i.sn === sn && i.status === "pending")) {
        if (!canSend()) break;
        out.push(item);
        const t = this.now();
        if (t >= item.expires_at) {
          this.finish(item, "expired", "发送前已超过 TTL");
          continue;
        }
        const base = getBaseline();
        if (!base || !client.supports(item.intent.op)) {
          this.finish(item, "discarded", base ? `设备不支持 ${item.intent.op}` : "无基线");
          continue;
        }
        const conflict = this.stale(item, base);
        if (conflict) {
          this.finish(item, "conflict", conflict);
          continue;
        }
        item.status = "sending";
        this.onChange?.(item);
        const r = await this.send(client, item.intent);
        if (!this.items.includes(item)) break;
        if (r.kind === "ok") {
          this.finish(item, "done", "已写入", r.data);
          await onWritten?.();
        } else if (r.kind === "error") {
          this.finish(item, r.code === 9 ? "conflict" : "failed", describe(r), r.data);
          if (r.code === 9) await onWritten?.();
        } else if (r.kind === "unknown") {
          this.finish(item, "unknown", `${r.reason}，须对账确认`);
          await onWritten?.();
        } else this.finish(item, "failed", describe(r));
      }
    } finally {
      this.draining.delete(sn);
    }
    return out;
  }

  private stale(item: QueueItem, base: Baseline): string | undefined {
    const a = item.intent.args;
    if (item.intent.op === "alarm.profile.set") {
      if (base.profile_rev !== undefined && a.if_profile_rev !== base.profile_rev) return `档案已变化（当前 profile_rev=${base.profile_rev}，前提 ${String(a.if_profile_rev)}）`;
      return undefined;
    }
    const slot = base.slots.find((s) => s.slot === a.slot);
    if (!slot) return `槽 ${String(a.slot)} 超出设备范围`;
    if (slot.ver !== a.if_ver) return `槽 ${String(a.slot)} 已变化（当前 ver=${slot.ver}，前提 ${String(a.if_ver)}）`;
    return undefined;
  }

  private send(client: FenceClient, intent: QueueIntent): Promise<ApiResult<unknown>> {
    const a = intent.args;
    switch (intent.op) {
      case "fence.put":
        return client.put(a.slot as number, a.if_ver as number, Buffer.from(a.rec as string, "base64"));
      case "fence.patch": {
        const { slot, if_ver, ...rest } = a;
        return client.patch(slot as number, if_ver as number, rest);
      }
      case "fence.del":
        return client.del(a.slot as number, a.if_ver as number);
      case "alarm.profile.set":
        return client.profileSet(a.type as number, a.if_profile_rev as number, { mode: a.mode as number, sound: a.sound as number, blink_ms: a.blink_ms as number | null, motor: a.motor as number });
    }
  }
}
