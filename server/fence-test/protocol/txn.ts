// 批量事务状态机（S0 v1.0 §6.4）：begin → 逐槽 put(txn) → commit。
// 语义：desired 是"最终整套"——暂存槽被替换，基线里占用但未暂存的槽在提交时清空。
// 预检（不发任何包）：名称唯一、记录合法、报文不超 max_down_bytes、槽号在设备范围内。
import { Code, PROTO } from "./codes.js";
import type { ApiResult, FenceClient } from "./client.js";
import { describe } from "./client.js";
import { buildRequest } from "./envelope.js";
import { byteLength } from "./json.js";
import { crc32 } from "./crc32.js";
import { decodeRecord, nameKey, toBase64 } from "./record.js";
import type { Baseline } from "./sync.js";

export type TxnState = "planned" | "begun" | "staging" | "committing" | "committed" | "aborted" | "conflict" | "failed" | "unknown";

export interface BatchPlan {
  count: number;
  /** 暂存槽（升序） */
  stage: Array<{ slot: number; ifVer: number; raw: Uint8Array }>;
  /** 提交后将被清空的槽 */
  cleared: number[];
  ifSetVer: number;
}

export class PlanError extends Error {}

/** 由基线与目标整套构造事务计划；不合法抛 PlanError。 */
export function planBatch(baseline: Baseline, desired: Map<number, Uint8Array>, maxDownBytes = baseline.caps.limits.max_down_bytes): BatchPlan {
  const slotsLimit = baseline.caps.limits.slots;
  const names = new Map<string, number>();
  const stage: BatchPlan["stage"] = [];
  const bySlot = new Map(baseline.slots.map((s) => [s.slot, s]));
  for (const slot of [...desired.keys()].sort((a, b) => a - b)) {
    if (slot < 0 || slot >= slotsLimit) throw new PlanError(`槽 ${slot} 超出设备槽数 ${slotsLimit}`);
    const raw = desired.get(slot)!;
    try {
      const view = decodeRecord(raw, crc32(raw));
      if (view.points.length > baseline.caps.limits.max_points || view.type >= baseline.caps.limits.types) throw new PlanError(`槽 ${slot} 超出设备能力（点数/类型）`);
    } catch (e) {
      if (e instanceof PlanError) throw e;
      throw new PlanError(`槽 ${slot} 记录非法：${(e as Error).message}`);
    }
    const key = nameKey(raw);
    if (names.has(key)) throw new PlanError(`槽 ${slot} 与槽 ${names.get(key)} 名称重复`);
    names.set(key, slot);
    const req = buildRequest(0xffffffff, "fence.put", { slot, if_ver: 0xffffffff, crc: crc32(raw), rec: toBase64(raw), txn: 0xffffffff });
    if (byteLength(req) > maxDownBytes) throw new PlanError(`槽 ${slot} 的 put 报文 ${byteLength(req)} B 超过 max_down_bytes ${maxDownBytes}`);
    stage.push({ slot, ifVer: bySlot.get(slot)?.ver ?? 0, raw });
  }
  const cleared = baseline.slots.filter((s) => s.crc !== undefined && !desired.has(s.slot)).map((s) => s.slot);
  return { count: stage.length, stage, cleared, ifSetVer: baseline.set_ver };
}

export interface BatchResult {
  state: TxnState;
  txn: number;
  detail: string;
  /** 提交成功时 */
  set_ver?: number;
  items?: Array<{ slot: number; ver: number }>;
  /** 冲突时设备当前版本 */
  conflict?: Record<string, unknown>;
  code?: number;
  /** unknown/failed 时是否需要先对账再继续 */
  needReconcile: boolean;
  log: string[];
}

export interface BatchOptions {
  allocTxn: () => number;
  /** 每步前回调，可用于更新 UI 状态 */
  onState?: (s: TxnState, detail: string) => void;
}

export async function runBatch(client: FenceClient, plan: BatchPlan, opt: BatchOptions): Promise<BatchResult> {
  const txn = opt.allocTxn();
  const log: string[] = [];
  const res = (state: TxnState, detail: string, extra: Partial<BatchResult> = {}): BatchResult => {
    opt.onState?.(state, detail);
    return { state, txn, detail, needReconcile: false, log, ...extra };
  };
  const afterError = async (r: ApiResult<unknown>, stage: string, abortable: boolean): Promise<BatchResult> => {
    if (r.kind === "unknown" || r.kind === "rejected") {
      if (abortable && r.kind === "rejected") await client.abort(txn);
      return res(r.kind === "unknown" ? "unknown" : "failed", `${stage}：${describe(r)}`, { needReconcile: r.kind === "unknown" });
    }
    if (r.kind !== "error") return res("failed", `${stage}：意外成功`);
    if (r.code === Code.VERSION_CONFLICT) return res("conflict", `${stage}：版本冲突（设备已变化）`, { code: r.code, conflict: r.data, needReconcile: true });
    // 其余终态错误：设备已释放暂存（TXN_INVALID）或需显式 abort
    if (abortable && r.code !== Code.TXN_INVALID) {
      const a = await client.abort(txn);
      log.push(`abort → ${describe(a)}`);
    }
    return res("failed", `${stage}：${describe(r)}`, { code: r.code, needReconcile: r.code === Code.BUSY ? false : true });
  };

  const b = await client.begin(txn, plan.ifSetVer, plan.count);
  log.push(`begin txn=${txn} count=${plan.count} → ${describe(b)}`);
  if (b.kind !== "ok") {
    // begin 本身未知：设备可能已开启暂存，禁止续用，由调用方对账并换新 txn
    return afterError(b, "begin", false);
  }
  opt.onState?.("begun", `txn=${txn}`);
  for (const s of plan.stage) {
    opt.onState?.("staging", `槽 ${s.slot}`);
    const p = await client.put(s.slot, s.ifVer, s.raw, txn);
    log.push(`put slot=${s.slot} → ${describe(p)}`);
    if (p.kind !== "ok") return afterError(p, `暂存槽 ${s.slot}`, true);
    if (p.data.txn !== txn || p.data.slot !== s.slot) {
      await client.abort(txn);
      return res("failed", `暂存应答 txn/slot 不符：${JSON.stringify(p.data)}`);
    }
  }
  opt.onState?.("committing", `txn=${txn}`);
  const c = await client.commit(txn);
  log.push(`commit → ${describe(c)}`);
  if (c.kind !== "ok") return afterError(c, "commit", false);
  return res("committed", `set_ver=${c.data.set_ver}`, { set_ver: c.data.set_ver, items: c.data.items });
}

export const TXN_IDLE_MS = PROTO.TXN_IDLE_MS;
