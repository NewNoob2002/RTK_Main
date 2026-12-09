// MQTT v1 设备模拟器核心：纯状态机，无 I/O。请求字节进、应答/事件载荷出。
// 覆盖：多槽（默认 10×40 点）、槽/整套/档案三类版本、8 条幂等缓存（跨 MQTT 重连保留，重启清空）、
// 分页读、批量事务（单事务、60 s 无进展超时、断线丢弃）、本地改写与报警注入、故障注入。
import { CA3_OPS, Code, codeName, OPS, PROTO, V11_OPS, type Ca3Reason, type Ca3Target } from "../protocol/codes.js";
import { realClock, type Clock } from "../protocol/clock.js";
import { crc32 } from "../protocol/crc32.js";
import { buildResponse, parseRequest, U32_MAX, type Args, type BinaryFlag, type FixName, type Request, type TelemetryV11 } from "../protocol/envelope.js";
import { pageCapacity, pageCount, sliceRecord } from "../protocol/paging.js";
import { RecordError, decodeRecord, encodeRecord, fromBase64, nameKey, toBase64, type RecordView } from "../protocol/record.js";
import { stringifyWire } from "../protocol/json.js";
import { caPageCount, inspectCaPem, sha256Hex, toPemBytes, type CaMetadata, type CaState } from "../protocol/ca3.js";

export type OutChannel = "resp" | "evt";
export interface Out {
  channel: OutChannel;
  payload: string;
}
export type Source = "bt" | "mqtt" | "web" | "console";
export type { FixName } from "../protocol/envelope.js";

export interface SlotState {
  ver: number;
  raw?: Uint8Array;
  crc?: number;
}
export interface ProfileState {
  mode: number;
  sound: number;
  blink_ms: number | null;
  motor: number;
}
export interface SimCaSlot {
  raw: Uint8Array;
  sha256: string;
  size: number;
  cn: string;
  not_after: string;
}
export interface SimCaOptions {
  /** 开启 CA3（自动在 caps.ops 中宣告 cfg.ca.get/set/reset） */
  enabled?: boolean;
  /** 当前 MQTT 会话是否通过 TLS 证书校验（默认 true；false 时 set/reset 返回 7 NOT_AUTHORIZED） */
  tlsVerified?: boolean;
  /** 设备是否有可靠 GNSS UTC 时钟（默认 true；false 时跳过有效期拒收并报 time_unknown） */
  timeKnown?: boolean;
  /** MQTT 候选试连结算结果：apply 成功提交，或任意失败原因回滚并上报 dev.ca */
  trialOutcome?: "apply" | Ca3Reason;
  /** MQTT 候选暂存后自动结算延时（ms）；默认 0（下一 tick 结算）；null 表示手动调用 settleCaTrial() */
  trialAutoSettleMs?: number | null;
  /** 预置三类目标 CA（例如为 MQTT 预置初始 CA 以支持远程轮换） */
  initial?: Partial<Record<Ca3Target, Uint8Array | string>>;
}
export interface SimSnapshot {
  set_ver: number;
  profile_rev: number;
  slots: Array<{ ver: number; rec?: string; crc?: number }>;
  profiles: ProfileState[];
  ca?: Partial<Record<Ca3Target, string>>;
}

export interface SimOptions {
  sn: string;
  clock?: Clock;
  fw?: string;
  slots?: number;
  maxPoints?: number;
  types?: number;
  maxDownBytes?: number;
  maxUpBytes?: number;
  maxInflight?: number;
  sounds?: number;
  /** 自定义操作集合；省略时默认宣告全部 v1.1 操作。 */
  ops?: readonly string[];
  /** CA3 扩展配置；传 true 使用默认配置 */
  ca3?: boolean | SimCaOptions;
  fix?: FixName;
  snapshot?: SimSnapshot;
  /** 故障注入：可改写即将发出的应答对象（返回 undefined 表示不改） */
  mutateResponse?: (op: string, resp: Record<string, unknown>) => Record<string, unknown> | undefined;
}

interface CaUpload {
  target: Ca3Target;
  sha256: string;
  size: number;
  pages: number;
  nextPage: number;
  chunks: Uint8Array[];
  lastProgress: number;
}

interface Txn {
  txn: number;
  baseSetVer: number;
  baseVers: number[];
  count: number;
  staged: Map<number, { raw: Uint8Array; crc: number }>;
  lastProgress: number;
}

export interface Position {
  lat: number;
  lon: number;
}

const DEFAULT_PROFILE: ProfileState = { mode: 1, sound: 0, blink_ms: null, motor: 1 };
const FIX_Q: Record<FixName, number> = { none: 0, single: 1, dgps: 2, float: 5, fixed: 4 };

class OpError extends Error {
  constructor(
    readonly code: number,
    readonly data: Record<string, unknown> = {},
    reason = "",
  ) {
    super(reason || codeName(code));
  }
}

export class SimDevice {
  readonly sn: string;
  readonly fw: string;
  readonly limits: { max_down_bytes: number; max_up_bytes: number; slots: number; max_points: number; types: number; max_inflight: number; sounds: number };
  readonly ops: string[];
  private readonly clock: Clock;
  private readonly out: (o: Out) => void;
  private readonly mutate: SimOptions["mutateResponse"];

  slots: SlotState[];
  setVer = 0;
  profileRev = 0;
  profiles: ProfileState[];
  fix: FixName;
  position: Position = { lat: 31.2304, lon: 121.4737 };
  /** 综合围栏报警：0 正常、1 报警、2 无定位。 */
  alarm: TelemetryV11["alarm"] = 0;
  private bootAt: number;
  private remoteAlarmUntil: number | undefined;
  soc = 87;
  charging: BinaryFlag = 0;
  csq = 24;
  private txn: Txn | null = null;
  /** CA3 存储槽、在途上传与 MQTT 候选暂存 */
  caSlots: Record<Ca3Target, SimCaSlot | null> = { mqtt: null, ntrip: null, http: null };
  caTlsVerified = true;
  caTimeKnown = true;
  caTrialOutcome: "apply" | Ca3Reason = "apply";
  caTrialAutoSettleMs: number | null = 0;
  private caUpload: CaUpload | null = null;
  private caCandidate: SimCaSlot | null = null;
  private caTrialTimer: unknown;
  /** 8 条终态应答缓存（按完成顺序，最旧在前） */
  private idCache: Array<{ id: number; payload: string }> = [];
  /** 故障注入计数器 */
  faults = { dropRequests: 0, dropResponses: 0 };
  /** 统计，供测试断言 */
  stats = { executed: 0, replayed: 0, dropped: 0, rejected: 0 };

  constructor(opts: SimOptions, out: (o: Out) => void) {
    this.sn = opts.sn;
    this.fw = opts.fw ?? "1.2.3";
    this.clock = opts.clock ?? realClock;
    this.bootAt = this.clock.now();
    this.out = out;
    this.mutate = opts.mutateResponse;
    const slots = opts.slots ?? 10;
    this.limits = {
      max_down_bytes: opts.maxDownBytes ?? 1500,
      max_up_bytes: opts.maxUpBytes ?? 1024,
      slots,
      max_points: opts.maxPoints ?? 40,
      types: opts.types ?? 16,
      max_inflight: opts.maxInflight ?? 1,
      sounds: opts.sounds ?? 2,
    };
    const caCfg: SimCaOptions = opts.ca3 === true ? { enabled: true } : opts.ca3 || {};
    const baseOps = opts.ops ? [...opts.ops] : [...OPS, ...V11_OPS];
    if (caCfg.enabled ?? (opts.ops === undefined && opts.ca3 !== false)) {
      for (const op of CA3_OPS) if (!baseOps.includes(op)) baseOps.push(op);
    }
    this.ops = baseOps;
    this.caTlsVerified = caCfg.tlsVerified ?? true;
    this.caTimeKnown = caCfg.timeKnown ?? true;
    this.caTrialOutcome = caCfg.trialOutcome ?? "apply";
    this.caTrialAutoSettleMs = caCfg.trialAutoSettleMs === undefined ? 0 : caCfg.trialAutoSettleMs;
    this.fix = opts.fix ?? "fixed";
    this.slots = Array.from({ length: slots }, () => ({ ver: 0 }));
    this.profiles = Array.from({ length: this.limits.types }, () => ({ ...DEFAULT_PROFILE }));
    if (caCfg.initial) {
      for (const t of ["mqtt", "ntrip", "http"] as const) {
        const p = caCfg.initial[t];
        if (p !== undefined) this.localSetCa(t, p);
      }
    }
    if (opts.snapshot) this.restore(opts.snapshot);
  }

  // ------------------------------------------------------------ 持久化 / 重启 / 断线

  snapshot(): SimSnapshot {
    const ca: Partial<Record<Ca3Target, string>> = {};
    for (const t of ["mqtt", "ntrip", "http"] as const) {
      if (this.caSlots[t]) ca[t] = toBase64(this.caSlots[t]!.raw);
    }
    return {
      set_ver: this.setVer,
      profile_rev: this.profileRev,
      slots: this.slots.map((s) => ({ ver: s.ver, ...(s.raw ? { rec: toBase64(s.raw), crc: s.crc } : {}) })),
      profiles: this.profiles.map((p) => ({ ...p })),
      ...(Object.keys(ca).length ? { ca } : {}),
    };
  }
  restore(s: SimSnapshot): void {
    this.setVer = s.set_ver;
    this.profileRev = s.profile_rev;
    this.slots = Array.from({ length: this.limits.slots }, (_, i) => {
      const x = s.slots[i];
      if (!x) return { ver: 0 };
      return x.rec ? { ver: x.ver, raw: fromBase64(x.rec), crc: x.crc } : { ver: x.ver };
    });
    this.profiles = Array.from({ length: this.limits.types }, (_, i) => ({ ...(s.profiles[i] ?? DEFAULT_PROFILE) }));
    if (s.ca) {
      for (const t of ["mqtt", "ntrip", "http"] as const) {
        this.caSlots[t] = null;
        if (s.ca[t]) this.localSetCa(t, fromBase64(s.ca[t]!));
      }
    }
  }

  /** 设备重启：清幂等缓存、暂存事务与未提交的 CA 候选，持久数据保留；可选发 dev.boot。 */
  reboot(announce = true): void {
    this.idCache = [];
    this.txn = null;
    this.caUpload = null;
    this.clearCaCandidate();
    this.alarm = 0;
    this.bootAt = this.clock.now();
    this.remoteAlarmUntil = undefined;
    if (announce) this.emitBoot();
  }
  /** 设备侧 MQTT 断线：暂存丢弃，幂等缓存保留。 */
  mqttDisconnected(): void {
    this.txn = null;
    this.caUpload = null;
  }

  // ------------------------------------------------------------ 请求入口

  /** 处理一条下行请求；同步执行，应答经 out 发出。 */
  receive(bytes: Uint8Array | string): void {
    if (this.faults.dropRequests > 0) {
      this.faults.dropRequests--;
      this.stats.dropped++;
      return;
    }
    const parsed = parseRequest(bytes, (op) => this.ops.includes(op));
    if (parsed.kind === "drop") {
      this.stats.dropped++;
      return;
    }
    if (parsed.kind === "reject") {
      this.stats.rejected++;
      this.finish(parsed.id, "", buildResponse(parsed.id, parsed.code));
      return;
    }
    const { req } = parsed;
    const hit = this.idCache.find((c) => c.id === req.id);
    if (hit) {
      this.stats.replayed++;
      this.emitResp(hit.payload);
      return;
    }
    const len = typeof bytes === "string" ? Buffer.byteLength(bytes) : bytes.length;
    let payload: string;
    if (len > this.limits.max_down_bytes) {
      payload = buildResponse(req.id, Code.PAYLOAD_TOO_LARGE);
    } else {
      this.expireTxn();
      this.stats.executed++;
      payload = this.execute(req);
    }
    this.finish(req.id, req.op, payload);
  }

  private finish(id: number, op: string, payload: string): void {
    let final = payload;
    if (this.mutate && op) {
      const m = this.mutate(op, JSON.parse(payload) as Record<string, unknown>);
      if (m) final = stringifyWire(m);
    }
    if (Buffer.byteLength(final) > this.limits.max_up_bytes) final = buildResponse(id, Code.PAYLOAD_TOO_LARGE);
    this.idCache.push({ id, payload: final });
    while (this.idCache.length > PROTO.ID_CACHE) this.idCache.shift();
    this.emitResp(final);
  }

  private emitResp(payload: string): void {
    if (this.faults.dropResponses > 0) {
      this.faults.dropResponses--;
      this.stats.dropped++;
      return;
    }
    this.out({ channel: "resp", payload });
  }

  private execute(req: Request): string {
    try {
      const data = this.dispatch(req.op, req.args as Args);
      return buildResponse(req.id, 0, data);
    } catch (e) {
      if (e instanceof OpError) return buildResponse(req.id, e.code, e.data);
      if (e instanceof RecordError) return buildResponse(req.id, e.code);
      throw e;
    }
  }

  private dispatch(op: string, a: Args): Record<string, unknown> {
    switch (op) {
      case "dev.caps":
        return { fw: this.fw, proto: [1], ops: this.ops.map((o) => ({ op: o, ver: 1 })), limits: this.capsLimits() };
      case "dev.status":
        return {
          net: "online", fix: this.fix, set_ver: this.setVer,
          alarm: this.fix === "none" ? 2 : this.alarm, profile_rev: this.profileRev,
          ...(this.usesStandardTelemetry ? {
            ...this.telemetryHealth(),
            uptime_s: Math.min(U32_MAX, Math.floor((this.clock.now() - this.bootAt) / 1000)),
            remote_alarm: this.remoteAlarmUntil !== undefined && this.clock.now() < this.remoteAlarmUntil ? 1 : 0,
          } : {}),
        };
      case "fence.list":
        return {
          set_ver: this.setVer,
          items: this.slots.map((s, slot) => (s.raw ? { slot, ver: s.ver, crc: s.crc } : { slot, ver: s.ver })),
        };
      case "fence.get":
        return this.opGet(a);
      case "fence.put":
        return a.txn !== undefined ? this.opStage(a) : this.opPut(a);
      case "fence.patch":
        return this.opPatch(a);
      case "fence.del":
        return this.opDel(a);
      case "fence.sync.begin":
        return this.opBegin(a);
      case "fence.sync.commit":
        return this.opCommit(a);
      case "fence.sync.abort":
        return this.opAbort(a);
      case "alarm.profile.get":
        return this.opProfileGet(a);
      case "alarm.profile.set":
        return this.opProfileSet(a);
      case "alarm.profile.list":
        return { profile_rev: this.profileRev, items: this.profiles.map((p, type) => ({ type, ...p })) };
      case "alarm.remote":
        this.remoteAlarmUntil = a.active === 1 ? this.clock.now() + 600_000 : undefined;
        return { active: a.active };
      case "cfg.ca.get":
        return this.opCaGet(a);
      case "cfg.ca.set":
        return this.opCaSet(a);
      case "cfg.ca.reset":
        return this.opCaReset(a);
      default:
        throw new OpError(Code.UNSUPPORTED);
    }
  }

  private capsLimits(): Record<string, number> {
    const l: Record<string, number> = {
      max_down_bytes: this.limits.max_down_bytes,
      max_up_bytes: this.limits.max_up_bytes,
      slots: this.limits.slots,
      max_points: this.limits.max_points,
      types: this.limits.types,
      max_inflight: this.limits.max_inflight,
    };
    if (this.ops.includes("alarm.profile.get") || this.ops.includes("alarm.profile.set")) l.sounds = this.limits.sounds;
    return l;
  }

  // ------------------------------------------------------------ 辅助

  private slotAt(v: unknown): number {
    const slot = v as number;
    if (slot < 0 || slot >= this.limits.slots) throw new OpError(Code.OUT_OF_RANGE, {}, "slot 越界");
    return slot;
  }
  private conflict(slot: number): OpError {
    return new OpError(Code.VERSION_CONFLICT, { slot, ver: this.slots[slot].ver, set_ver: this.setVer });
  }
  private checkRecord(raw: Uint8Array): RecordView {
    const view = decodeRecord(raw, crc32(raw));
    if (view.points.length > this.limits.max_points) throw new OpError(Code.OUT_OF_RANGE, {}, "点数超过 max_points");
    if (view.type >= this.limits.types) throw new OpError(Code.OUT_OF_RANGE, {}, "围栏类型越界");
    return view;
  }
  private decodeArg(a: Args): { raw: Uint8Array } {
    const raw = fromBase64(a.rec as string);
    decodeRecord(raw, a.crc as number); // 1/4/3 由 RecordError 带出
    this.checkRecord(raw);
    return { raw };
  }
  private nameTaken(raw: Uint8Array, exceptSlot: number): boolean {
    const k = nameKey(raw);
    return this.slots.some((s, i) => i !== exceptSlot && s.raw !== undefined && nameKey(s.raw) === k);
  }
  private busy(): void {
    if (this.txn) throw new OpError(Code.BUSY);
  }
  private expireTxn(): void {
    if (this.txn && this.clock.now() - this.txn.lastProgress >= PROTO.TXN_IDLE_MS) this.txn = null;
  }
  /** 单槽写入并推进版本；调用方已确认上限。 */
  private writeSlot(slot: number, raw: Uint8Array | null): void {
    const s = this.slots[slot];
    s.ver += 1;
    if (raw) {
      s.raw = raw;
      s.crc = crc32(raw);
    } else {
      delete s.raw;
      delete s.crc;
    }
    this.setVer += 1;
  }
  private assertCanWrite(slot: number): void {
    if (this.slots[slot].ver >= U32_MAX || this.setVer >= U32_MAX) throw new OpError(Code.REVISION_EXHAUSTED);
  }

  // ------------------------------------------------------------ 围栏读

  private opGet(a: Args): Record<string, unknown> {
    const slot = this.slotAt(a.slot);
    const s = this.slots[slot];
    const page = (a.page as number | undefined) ?? 0;
    const ifVer = a.if_ver as number | undefined;
    if (page === 0) {
      if (ifVer !== undefined && ifVer !== s.ver) throw this.conflict(slot);
    } else if (ifVer !== s.ver) throw this.conflict(slot);
    if (!s.raw) throw new OpError(Code.NOT_FOUND);
    const cap = pageCapacity(this.limits.max_up_bytes);
    if (cap <= 0) throw new OpError(Code.PAYLOAD_TOO_LARGE);
    const pages = pageCount(s.raw.length, cap);
    if (page >= pages) throw new OpError(Code.OUT_OF_RANGE, {}, "page 越界");
    return { slot, ver: s.ver, set_ver: this.setVer, page, pages, crc: s.crc, rec: sliceRecord(s.raw, cap, page) };
  }

  // ------------------------------------------------------------ 围栏直接写

  private opPut(a: Args): Record<string, unknown> {
    const { raw } = this.decodeArg(a);
    const slot = this.slotAt(a.slot);
    this.busy();
    if (this.slots[slot].ver !== a.if_ver) throw this.conflict(slot);
    if (this.nameTaken(raw, slot)) throw new OpError(Code.DUPLICATE_NAME);
    this.assertCanWrite(slot);
    this.writeSlot(slot, raw);
    this.emitChanged(slot, "mqtt");
    return { slot, ver: this.slots[slot].ver, set_ver: this.setVer };
  }

  private opPatch(a: Args): Record<string, unknown> {
    const slot = this.slotAt(a.slot);
    this.busy();
    const s = this.slots[slot];
    if (s.ver !== a.if_ver) throw this.conflict(slot);
    if (!s.raw) throw new OpError(Code.NOT_FOUND);
    const view = decodeRecord(s.raw, s.crc!);
    for (const k of ["name", "enable", "led_warn", "beep_warn", "motor_warn", "warn_type", "type"] as const) {
      if (k in a) (view as unknown as Record<string, unknown>)[k] = a[k];
    }
    const raw = encodeRecord(view);
    this.checkRecord(raw);
    if (this.nameTaken(raw, slot)) throw new OpError(Code.DUPLICATE_NAME);
    this.assertCanWrite(slot);
    this.writeSlot(slot, raw);
    this.emitChanged(slot, "mqtt");
    return { slot, ver: s.ver, set_ver: this.setVer };
  }

  private opDel(a: Args): Record<string, unknown> {
    const slot = this.slotAt(a.slot);
    this.busy();
    const s = this.slots[slot];
    if (s.ver !== a.if_ver) throw this.conflict(slot);
    if (!s.raw) throw new OpError(Code.NOT_FOUND);
    this.assertCanWrite(slot);
    this.writeSlot(slot, null);
    this.emitChanged(slot, "mqtt");
    return { slot, ver: s.ver, set_ver: this.setVer };
  }

  // ------------------------------------------------------------ 批量事务

  private opBegin(a: Args): Record<string, unknown> {
    if (this.txn) throw new OpError(Code.BUSY);
    if (a.if_set_ver !== this.setVer) throw new OpError(Code.VERSION_CONFLICT, { set_ver: this.setVer });
    if ((a.count as number) > this.limits.slots) throw new OpError(Code.OUT_OF_RANGE, {}, "count 超过槽数");
    this.txn = {
      txn: a.txn as number,
      baseSetVer: this.setVer,
      baseVers: this.slots.map((s) => s.ver),
      count: a.count as number,
      staged: new Map(),
      lastProgress: this.clock.now(),
    };
    return { txn: a.txn };
  }

  private requireTxn(id: unknown): Txn {
    if (!this.txn || this.txn.txn !== id) throw new OpError(Code.TXN_INVALID);
    return this.txn;
  }

  private opStage(a: Args): Record<string, unknown> {
    const { raw } = this.decodeArg(a);
    const slot = this.slotAt(a.slot);
    const t = this.requireTxn(a.txn);
    if (t.staged.has(slot)) throw new OpError(Code.BAD_REQUEST, {}, "重复暂存槽");
    if (t.staged.size >= t.count) throw new OpError(Code.TXN_COUNT_MISMATCH);
    if (a.if_ver !== t.baseVers[slot] || a.if_ver !== this.slots[slot].ver) {
      const err = this.conflict(slot);
      this.txn = null; // 冲突丢弃暂存
      throw err;
    }
    const k = nameKey(raw);
    for (const [, o] of t.staged) if (nameKey(o.raw) === k) throw new OpError(Code.DUPLICATE_NAME);
    t.staged.set(slot, { raw, crc: crc32(raw) });
    t.lastProgress = this.clock.now();
    return { txn: t.txn, slot };
  }

  private opCommit(a: Args): Record<string, unknown> {
    const t = this.requireTxn(a.txn);
    if (this.setVer !== t.baseSetVer || this.slots.some((s, i) => s.ver !== t.baseVers[i])) {
      this.txn = null;
      throw new OpError(Code.VERSION_CONFLICT, { set_ver: this.setVer });
    }
    if (t.staged.size !== t.count) throw new OpError(Code.TXN_COUNT_MISMATCH); // 数量不足时保留暂存，可补齐后新 ID 再提交
    const names = new Set<string>();
    for (const [, o] of t.staged) {
      const k = nameKey(o.raw);
      if (names.has(k)) {
        this.txn = null;
        throw new OpError(Code.DUPLICATE_NAME);
      }
      names.add(k);
    }
    const writes: Array<{ slot: number; raw: Uint8Array | null }> = [];
    this.slots.forEach((s, slot) => {
      const st = t.staged.get(slot);
      if (st) writes.push({ slot, raw: st.raw });
      else if (s.raw) writes.push({ slot, raw: null });
    });
    if (writes.some((w) => this.slots[w.slot].ver >= U32_MAX) || this.setVer + writes.length > U32_MAX) {
      this.txn = null;
      throw new OpError(Code.REVISION_EXHAUSTED);
    }
    for (const w of writes) this.writeSlot(w.slot, w.raw);
    this.txn = null;
    if (writes.length > 0) this.emitEvt({ v: 1, evt: "fence.changed", scope: "set", set_ver: this.setVer, src: "mqtt" });
    return { set_ver: this.setVer, items: writes.map((w) => ({ slot: w.slot, ver: this.slots[w.slot].ver })) };
  }

  private opAbort(a: Args): Record<string, unknown> {
    const t = this.requireTxn(a.txn);
    this.txn = null;
    return { txn: t.txn };
  }

  // ------------------------------------------------------------ 报警档案

  private typeAt(v: unknown): number {
    const t = v as number;
    if (t < 0 || t >= this.limits.types) throw new OpError(Code.OUT_OF_RANGE, {}, "type 越界");
    return t;
  }
  private opProfileGet(a: Args): Record<string, unknown> {
    const type = this.typeAt(a.type);
    return { type, profile_rev: this.profileRev, ...this.profiles[type] };
  }
  private opProfileSet(a: Args): Record<string, unknown> {
    const type = this.typeAt(a.type);
    if (a.if_profile_rev !== this.profileRev) throw new OpError(Code.VERSION_CONFLICT, { profile_rev: this.profileRev });
    if ((a.sound as number) >= this.limits.sounds) throw new OpError(Code.OUT_OF_RANGE, {}, "sound 越界");
    if (this.profileRev >= U32_MAX) throw new OpError(Code.REVISION_EXHAUSTED);
    this.profiles[type] = { mode: a.mode as number, sound: a.sound as number, blink_ms: a.blink_ms as number | null, motor: a.motor as number };
    this.profileRev += 1;
    return { type, profile_rev: this.profileRev };
  }

  // ------------------------------------------------------------ CA3 证书管理

  private clearCaCandidate(): void {
    if (this.caTrialTimer !== undefined) {
      this.clock.clearTimeout(this.caTrialTimer);
      this.caTrialTimer = undefined;
    }
    this.caCandidate = null;
  }

  private expireCaUpload(): void {
    if (this.caUpload && this.clock.now() - this.caUpload.lastProgress >= PROTO.CA_IDLE_MS) {
      this.caUpload = null;
    }
  }

  private caSlotState(slot: SimCaSlot | null): CaState {
    if (!slot) return "none";
    if (!this.caTimeKnown) return "time_unknown";
    const info = inspectCaPem(slot.raw, new Date(this.clock.now()));
    return info.ok ? "valid" : "expired";
  }

  private caMeta(target: Ca3Target): CaMetadata {
    const slot = this.caSlots[target];
    const state = this.caSlotState(slot);
    const out: CaMetadata = { target, state };
    if (slot) {
      out.sha256 = slot.sha256;
      out.size = slot.size;
      out.not_after = slot.not_after;
      out.cn = slot.cn;
    }
    if (target === "mqtt") out.pending_sha256 = null;
    return out;
  }

  /** 本地导入 CA（等价 Web/蓝牙 写入，支持模拟初始 MQTT CA）。 */
  localSetCa(target: Ca3Target, pem: Uint8Array | string): CaMetadata {
    const raw = toPemBytes(pem);
    const check = inspectCaPem(raw, this.caTimeKnown ? new Date(this.clock.now()) : null);
    if (!check.ok) throw new OpError(check.code, {}, check.reason);
    this.caSlots[target] = { raw: new Uint8Array(raw), sha256: check.sha256, size: check.size, cn: check.cn ?? "", not_after: check.not_after! };
    return this.caMeta(target);
  }

  localDeleteCa(target: Ca3Target): void {
    this.caSlots[target] = null;
  }

  /** 结算暂存的 MQTT 候选证书：提交或回滚，并发送 dev.ca 事件。 */
  settleCaTrial(outcome: "apply" | Ca3Reason = this.caTrialOutcome): boolean {
    if (!this.caCandidate) return false;
    const cand = this.caCandidate;
    this.clearCaCandidate();
    if (outcome === "apply") {
      this.caSlots.mqtt = cand;
      this.emitEvt({ v: 1, evt: "dev.ca", target: "mqtt", sha256: cand.sha256, applied: true });
    } else {
      this.emitEvt({ v: 1, evt: "dev.ca", target: "mqtt", sha256: cand.sha256, applied: false, reason: outcome });
    }
    return true;
  }

  private opCaGet(a: Args): Record<string, unknown> {
    return this.caMeta(a.target as Ca3Target) as unknown as Record<string, unknown>;
  }

  private opCaSet(a: Args): Record<string, unknown> {
    if (!this.caTlsVerified) throw new OpError(Code.NOT_AUTHORIZED, {}, "未通过 TLS 证书校验");
    if (this.caCandidate) throw new OpError(Code.BUSY, {}, "MQTT 候选试连进行中");
    const target = a.target as Ca3Target;
    const sha256 = a.sha256 as string;
    const size = a.size as number;
    const page = a.page as number;
    const pages = a.pages as number;
    if (page >= pages || pages !== caPageCount(size)) {
      this.caUpload = null;
      throw new OpError(Code.TXN_INVALID, {}, "页数或页号与总长不匹配");
    }
    let chunk: Uint8Array;
    try {
      chunk = fromBase64(a.pem_b64 as string);
    } catch {
      this.caUpload = null;
      throw new OpError(Code.BAD_REQUEST, {}, "pem_b64 非法");
    }
    const expectedLen = Math.min(PROTO.CA_CHUNK_BYTES, size - page * PROTO.CA_CHUNK_BYTES);
    if (chunk.length !== expectedLen) {
      this.caUpload = null;
      throw new OpError(Code.BAD_REQUEST, {}, "分片长度与协议规定不符");
    }

    this.expireCaUpload();
    if (!this.caUpload) {
      if (page !== 0) throw new OpError(Code.TXN_INVALID, {}, "首片必须为第 0 页");
      if (target === "mqtt") {
        const curState = this.caSlotState(this.caSlots.mqtt);
        if (curState !== "valid" && curState !== "time_unknown") {
          throw new OpError(Code.NOT_FOUND, {}, "MQTT 远程轮换要求已有可用自定义 CA");
        }
      }
      this.caUpload = { target, sha256, size, pages, nextPage: 0, chunks: [], lastProgress: this.clock.now() };
    } else if (
      this.caUpload.target !== target ||
      this.caUpload.sha256 !== sha256 ||
      this.caUpload.size !== size ||
      this.caUpload.pages !== pages ||
      this.caUpload.nextPage !== page
    ) {
      this.caUpload = null;
      throw new OpError(Code.TXN_INVALID, {}, "上传会话参数或页序不符");
    }

    this.caUpload.chunks.push(chunk);
    this.caUpload.nextPage = page + 1;
    this.caUpload.lastProgress = this.clock.now();
    if (this.caUpload.nextPage < pages) {
      return { target, sha256, staged: false, applied: false };
    }

    const full = new Uint8Array(size);
    let off = 0;
    for (const c of this.caUpload.chunks) {
      full.set(c, off);
      off += c.length;
    }
    this.caUpload = null;
    if (sha256Hex(full) !== sha256) throw new OpError(Code.CRC_MISMATCH, {}, "完整 PEM SHA-256 不符");
    const check = inspectCaPem(full, this.caTimeKnown ? new Date(this.clock.now()) : null);
    if (!check.ok) throw new OpError(check.code, {}, check.reason);
    const slot: SimCaSlot = { raw: full, sha256: check.sha256, size: check.size, cn: check.cn ?? "", not_after: check.not_after! };
    if (target === "mqtt") {
      this.caCandidate = slot;
      if (this.caTrialAutoSettleMs !== null) {
        this.caTrialTimer = this.clock.setTimeout(() => {
          this.caTrialTimer = undefined;
          this.settleCaTrial();
        }, this.caTrialAutoSettleMs);
      }
      return { target, sha256, staged: true, applied: false };
    }
    this.caSlots[target] = slot;
    return { target, sha256, staged: false, applied: true };
  }

  private opCaReset(a: Args): Record<string, unknown> {
    if (!this.caTlsVerified) throw new OpError(Code.NOT_AUTHORIZED, {}, "未通过 TLS 证书校验");
    if (this.caCandidate) throw new OpError(Code.BUSY, {}, "MQTT 候选试连进行中");
    const target = a.target as Ca3Target;
    if (!this.caSlots[target]) throw new OpError(Code.NOT_FOUND, {}, "目标槽为空");
    this.caSlots[target] = null;
    return { target };
  }

  // ------------------------------------------------------------ 事件与本地操作

  private emitEvt(o: Record<string, unknown>): void {
    this.out({ channel: "evt", payload: stringifyWire(o) });
  }
  private emitChanged(slot: number, src: Source): void {
    this.emitEvt({ v: 1, evt: "fence.changed", scope: "slot", slot, ver: this.slots[slot].ver, set_ver: this.setVer, src });
  }
  emitBoot(): void {
    this.emitEvt({ v: 1, evt: "dev.boot", set_ver: this.setVer, fw: this.fw, profile_rev: this.profileRev });
  }
  emitNet(sinceMs: number): void {
    this.emitEvt({ v: 1, evt: "net", since_ms: sinceMs });
  }

  /** 本地（网页/蓝牙/控制台）改写围栏；不受服务器暂存阻塞，会使进行中的事务在 commit 时冲突。 */
  localPut(slot: number, view: RecordView, src: Exclude<Source, "mqtt"> = "web"): void {
    const raw = encodeRecord(view);
    this.checkRecord(raw);
    if (slot < 0 || slot >= this.limits.slots) throw new Error("slot 越界");
    if (this.nameTaken(raw, slot)) throw new Error("名称重复");
    this.assertCanWrite(slot);
    this.writeSlot(slot, raw);
    this.emitChanged(slot, src);
  }
  localDelete(slot: number, src: Exclude<Source, "mqtt"> = "web"): void {
    if (slot < 0 || slot >= this.limits.slots || !this.slots[slot].raw) throw new Error("槽为空或越界");
    this.assertCanWrite(slot);
    this.writeSlot(slot, null);
    this.emitChanged(slot, src);
  }
  /** 本地修改报警档案（使 profile_rev 推进，随兼容遥测暴露）。 */
  localProfile(type: number, p: ProfileState): void {
    this.profiles[this.typeAt(type)] = { ...p };
    this.profileRev += 1;
  }
  /** 注入围栏报警事件（同时更新 alarm 状态）。 */
  injectAlarm(o: { slot: number; state: "enter" | "exit"; position?: Position; ts?: number; alarmLevel?: TelemetryV11["alarm"] }): void {
    const s = this.slots[o.slot];
    if (!s?.raw) throw new Error("槽为空");
    const view = decodeRecord(s.raw, s.crc!);
    const level = o.alarmLevel ?? 1;
    this.alarm = o.state === "enter" ? level : 0;
    if (o.position) this.position = o.position;
    const evt: Record<string, unknown> = {
      v: 1,
      evt: "fence.alarm",
      slot: o.slot,
      ver: s.ver,
      type: view.type,
      state: o.state,
      alarm: o.state === "enter" ? 1 : 0,
      position: { lat: this.position.lat, lon: this.position.lon },
    };
    if (o.ts !== undefined) {
      evt.ts = o.ts;
      evt.ts_src = "gnss";
    }
    this.emitEvt(evt);
  }

  // ------------------------------------------------------------ 周期遥测

  /** 生成 GGA 语句（带校验和）。 */
  gga(nowMs: number = this.clock.now()): string {
    const d = new Date(nowMs);
    const p2 = (n: number) => String(n).padStart(2, "0");
    const hhmmss = `${p2(d.getUTCHours())}${p2(d.getUTCMinutes())}${p2(d.getUTCSeconds())}.00`;
    const fmt = (deg: number, w: number) => {
      const a = Math.abs(deg);
      const dd = Math.floor(a);
      const mm = ((a - dd) * 60).toFixed(7).padStart(10, "0");
      return `${String(dd).padStart(w, "0")}${mm}`;
    };
    const body = `GNGGA,${hhmmss},${fmt(this.position.lat, 2)},${this.position.lat >= 0 ? "N" : "S"},${fmt(this.position.lon, 3)},${this.position.lon >= 0 ? "E" : "W"},${FIX_Q[this.fix]},12,0.8,50.0,M,0.0,M,1.0,0000`;
    let x = 0;
    for (const c of body) x ^= c.charCodeAt(0);
    return `$${body}*${x.toString(16).toUpperCase().padStart(2, "0")}`;
  }
  get usesStandardTelemetry(): boolean {
    return V11_OPS.some((op) => this.ops.includes(op));
  }

  private telemetryHealth() {
    return { soc: this.soc, charging: this.charging, csq: this.csq, net_rtk: this.fix === "fixed" || this.fix === "float" ? 1 as const : 0 as const };
  }

  telemetry(): TelemetryV11 {
    return {
      v: 1, fix: this.fix, alarm: this.fix === "none" ? 2 : this.alarm, set_ver: this.setVer, profile_rev: this.profileRev,
      ...this.telemetryHealth(),
      ...(this.fix === "none" ? {} : { ...this.position, alt_m: 50, sats: 12, gga: this.gga() }),
    };
  }

  legacyTelemetry(): Record<string, unknown> {
    return {
      ...(this.fix === "none" ? {} : { gga: this.gga() }),
      warn_status: String(this.fix === "none" ? 2 : this.alarm),
      client_id: this.sn,
      fence_set_ver: this.setVer,
      profile_rev: this.profileRev,
      net_rtk: this.fix === "fixed" || this.fix === "float" ? 1 : 0,
    };
  }
}
