// 类型化的 S0 操作客户端：把 DeviceSession.request 的 Outcome 归一为 ApiResult，
// 并封装 fence.get 分页拉取与 CRC 复核。服务器、一致性工具、集成测试共用。
import { Code, type Ca3Target } from "./codes.js";
import type { Args, BinaryFlag, DeviceHealth, FixName, RemoteAlarmState } from "./envelope.js";
import type { DeviceSession, Outcome } from "./session.js";
import { decodeRecord, fromBase64, toBase64, type RecordView } from "./record.js";
import { joinPages } from "./paging.js";
import { crc32 } from "./crc32.js";
import { splitCaPem, type CaMetadata, type CaResetResult, type CaSetPageArgs, type CaSetResult } from "./ca3.js";

export type ApiResult<T> =
  | { kind: "ok"; data: T; attempts: number; schemaErrors: string[] }
  | { kind: "error"; code: number; msg: string; data: Record<string, unknown>; attempts: number; schemaErrors: string[] }
  | { kind: "unknown"; reason: string }
  | { kind: "rejected"; reason: string };

export interface Caps {
  fw: string;
  proto: number[];
  ops: Record<string, number>;
  limits: { max_down_bytes: number; max_up_bytes: number; slots: number; max_points: number; types: number; max_inflight: number; sounds?: number };
}
export interface SlotItem {
  slot: number;
  ver: number;
  crc?: number;
}
export interface ListData {
  set_ver: number;
  items: SlotItem[];
}
export interface StatusData extends DeviceHealth {
  net: "online";
  fix: FixName;
  set_ver: number;
  alarm: 0 | 1 | 2;
  profile_rev?: number;
}
export interface ProfileItem {
  type: number;
  mode: number;
  sound: number;
  blink_ms: number | null;
  motor: number;
}
export interface Profile extends ProfileItem {
  profile_rev: number;
}
export interface ProfileListData {
  profile_rev: number;
  items: ProfileItem[];
}
export interface SlotRecord {
  slot: number;
  ver: number;
  set_ver: number;
  crc: number;
  raw: Uint8Array;
  view: RecordView;
}

export function normalize<T>(o: Outcome): ApiResult<T> {
  if (o.kind === "response") {
    const r = o.resp;
    if (r.code === 0) return { kind: "ok", data: r.data as T, attempts: o.attempts, schemaErrors: o.schemaErrors };
    return { kind: "error", code: r.code, msg: r.msg, data: r.data, attempts: o.attempts, schemaErrors: o.schemaErrors };
  }
  if (o.kind === "unknown") return { kind: "unknown", reason: o.reason };
  return { kind: "rejected", reason: o.reason };
}

export function describe(r: ApiResult<unknown>): string {
  if (r.kind === "ok") return "ok";
  if (r.kind === "error") return `code ${r.code} ${r.msg}`;
  return `${r.kind}: ${r.reason}`;
}

export class FenceClient {
  caps: Caps | undefined;
  constructor(readonly session: DeviceSession) {}

  private async call<T>(op: string, args: Args): Promise<ApiResult<T>> {
    return normalize<T>(await this.session.request(op, args));
  }

  /** 拉取 caps 并把 max_inflight / max_down_bytes 同步给会话；兼容 S0 §2.3 的旧版 N3a dev.caps 回复。 */
  async getCaps(): Promise<ApiResult<{ fw: string; proto: number[]; ops: Array<{ op: string; ver: number }>; limits: Caps["limits"] }>> {
    const r = await this.call<{ fw: string; proto: number[]; ops: Array<{ op: string; ver: number }>; limits: Caps["limits"] }>("dev.caps", {});
    if (r.kind === "ok") {
      const raw = r.data as Partial<{ fw: string; proto: number[]; ops: Array<{ op: string; ver: number }>; limits: Caps["limits"] }>;
      const hasV1 = Array.isArray(raw.ops) && raw.limits !== undefined && typeof raw.limits === "object";
      if (hasV1) {
        if (r.schemaErrors.length) return { kind: "rejected", reason: r.schemaErrors[0] };
        this.caps = {
          fw: typeof raw.fw === "string" ? raw.fw : "unknown",
          proto: Array.isArray(raw.proto) ? raw.proto : [1],
          ops: Object.fromEntries(raw.ops!.map((o) => [o.op, o.ver])),
          limits: raw.limits!,
        };
      } else {
        // S0 §2.3：旧版 N3a 设备只回 {slots,max_points,types,sounds,proto}，缺 ops/limits/fw；仅开放基础查询。
        this.caps = {
          fw: typeof raw.fw === "string" ? raw.fw : "legacy-n3a",
          proto: Array.isArray(raw.proto) ? raw.proto : [1],
          ops: { "dev.caps": 1, "dev.status": 1 },
          limits: { max_down_bytes: 200, max_up_bytes: 1024, slots: 0, max_points: 0, types: 0, max_inflight: 1 },
        };
      }
      this.session.maxInflight = Math.max(1, this.caps.limits.max_inflight);
      this.session.maxDownBytes = this.caps.limits.max_down_bytes;
      this.session.maxUpBytes = this.caps.limits.max_up_bytes;
    }
    return r;
  }
  supports(op: string): boolean {
    return this.caps?.ops[op] === 1;
  }
  async status(): Promise<ApiResult<StatusData>> {
    const r = await this.call<StatusData>("dev.status", {});
    if (r.kind === "ok") {
      if (r.schemaErrors.length) return { kind: "rejected", reason: r.schemaErrors[0] };
      if ((this.supports("alarm.profile.list") || this.supports("alarm.remote")) && r.data.profile_rev === undefined) {
        return { kind: "rejected", reason: "v1.1 dev.status 缺少 profile_rev" };
      }
    }
    return r;
  }
  list() {
    return this.call<ListData>("fence.list", {});
  }
  put(slot: number, ifVer: number, raw: Uint8Array, txn?: number) {
    const args: Args = { slot, if_ver: ifVer, crc: crc32(raw), rec: toBase64(raw) };
    if (txn !== undefined) args.txn = txn;
    return this.call<{ slot: number; ver?: number; set_ver?: number; txn?: number }>("fence.put", args);
  }
  patch(slot: number, ifVer: number, fields: Args) {
    return this.call<{ slot: number; ver: number; set_ver: number }>("fence.patch", { slot, if_ver: ifVer, ...fields });
  }
  del(slot: number, ifVer: number) {
    return this.call<{ slot: number; ver: number; set_ver: number }>("fence.del", { slot, if_ver: ifVer });
  }
  begin(txn: number, ifSetVer: number, count: number) {
    return this.call<{ txn: number }>("fence.sync.begin", { txn, if_set_ver: ifSetVer, count });
  }
  commit(txn: number) {
    return this.call<{ set_ver: number; items: Array<{ slot: number; ver: number }> }>("fence.sync.commit", { txn });
  }
  abort(txn: number) {
    return this.call<{ txn: number }>("fence.sync.abort", { txn });
  }
  profileGet(type: number) {
    return this.call<Profile>("alarm.profile.get", { type });
  }
  async profileList(): Promise<ApiResult<ProfileListData>> {
    const r = await this.call<ProfileListData>("alarm.profile.list", {});
    if (r.kind === "ok") {
      if (r.schemaErrors.length) return { kind: "rejected", reason: r.schemaErrors[0] };
      const { items } = r.data;
      if (!Array.isArray(items) || items.length === 0 || (this.caps && items.length !== this.caps.limits.types) || items.some((p, i) => p?.type !== i)) {
        return { kind: "rejected", reason: "档案列表不完整或 type 顺序非法" };
      }
    }
    return r;
  }
  async remoteAlarm(active: BinaryFlag): Promise<ApiResult<RemoteAlarmState>> {
    const r = await this.call<RemoteAlarmState>("alarm.remote", { active });
    if (r.kind === "ok" && (r.schemaErrors.length || r.data.active !== active)) {
      return { kind: "rejected", reason: "远程报警应答与请求不符" };
    }
    return r;
  }
  profileSet(type: number, ifRev: number, p: { mode: number; sound: number; blink_ms: number | null; motor: number }) {
    return this.call<{ type: number; profile_rev: number }>("alarm.profile.set", { type, if_profile_rev: ifRev, ...p });
  }
  caGet(target: Ca3Target) {
    return this.call<CaMetadata>("cfg.ca.get", { target });
  }
  caSetPage(args: CaSetPageArgs) {
    return this.call<CaSetResult>("cfg.ca.set", args as unknown as Args);
  }
  caReset(target: Ca3Target) {
    return this.call<CaResetResult>("cfg.ca.reset", { target });
  }

  /** 按 CA3 协议逐页串行上传 PEM（每页等待前页 code=0 应答后再发下一页）。 */
  async caUpload(
    target: Ca3Target,
    pem: Uint8Array | string,
    opts?: {
      sha256Override?: string;
      onPage?: (p: { page: number; pages: number; result: ApiResult<CaSetResult> }) => void;
    },
  ): Promise<{ sha256: string; size: number; pages: number; sentPages: number; result: ApiResult<CaSetResult> }> {
    const split = splitCaPem(pem, target);
    const sha256 = opts?.sha256Override ?? split.sha256;
    let last: ApiResult<CaSetResult> = { kind: "rejected", reason: "无分页" };
    let sentPages = 0;
    for (const p of split.pages) {
      const pageArgs: CaSetPageArgs = opts?.sha256Override ? { ...p, sha256 } : p;
      const r = await this.caSetPage(pageArgs);
      sentPages++;
      opts?.onPage?.({ page: p.page, pages: p.pages, result: r });
      last = r;
      if (r.kind !== "ok") break;
    }
    return { sha256, size: split.size, pages: split.pages.length, sentPages, result: last };
  }

  /** 读取槽内完整记录（自动分页，page≥1 带 if_ver 防止中途被改写；复核 CRC 与记录规则）。 */
  async readSlot(slot: number): Promise<ApiResult<SlotRecord>> {
    const parts: Uint8Array[] = [];
    let first: { ver: number; set_ver: number; crc: number; pages: number } | undefined;
    let attempts = 0;
    const schemaErrors: string[] = [];
    for (let page = 0; ; page++) {
      const args: Args = { slot };
      if (page > 0) {
        args.page = page;
        args.if_ver = first!.ver;
      }
      const r = await this.call<{ slot: number; ver: number; set_ver: number; crc: number; rec: string; page: number; pages: number }>("fence.get", args);
      if (r.kind !== "ok") return r;
      attempts += r.attempts;
      schemaErrors.push(...r.schemaErrors);
      const d = r.data;
      if (page === 0) first = { ver: d.ver, set_ver: d.set_ver, crc: d.crc, pages: d.pages };
      else if (d.ver !== first!.ver || d.pages !== first!.pages || d.crc !== first!.crc) {
        return { kind: "error", code: Code.VERSION_CONFLICT, msg: "分页中途记录变化", data: { slot, ver: d.ver, set_ver: d.set_ver }, attempts, schemaErrors };
      }
      if (d.page !== page) return { kind: "rejected", reason: `页号不符：期望 ${page} 得 ${d.page}` };
      try {
        parts.push(fromBase64(d.rec));
      } catch (e) {
        return { kind: "rejected", reason: `分片 base64 非法：${(e as Error).message}` };
      }
      if (page + 1 >= first!.pages) break;
    }
    const raw = joinPages(parts);
    try {
      const view = decodeRecord(raw, first!.crc);
      return { kind: "ok", data: { slot, ver: first!.ver, set_ver: first!.set_ver, crc: first!.crc, raw, view }, attempts, schemaErrors };
    } catch (e) {
      return { kind: "rejected", reason: `记录校验失败：${(e as Error).message}` };
    }
  }
}
