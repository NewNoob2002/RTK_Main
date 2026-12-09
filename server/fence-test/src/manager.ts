// 设备管理器：每 SN 一个会话/客户端/基线；负责对账、写入（含冲突与离线排队）、批量事务、事件落库与推送。
// 所有对同一设备的 MQTT 请求序列化到该设备的互斥链上，避免对账与写入交错。
import type { Config } from "./config.js";
import type { Db, DeviceRow } from "./db.js";
import type { Logger } from "./log.js";
import { applyLegacyTelemetry, applyTelemetry, decodeTelemetry, mergeHealth, telemetryColumns, type DeviceTelemetryState } from "./deviceTelemetry.js";
import { redactText } from "./redact.js";
import { inputMessage, parseProfile, parseView, type ProfileInput } from "./input.js";
import { DeviceSession, type Publisher, type TraceEntry } from "../protocol/session.js";
import { FenceClient, describe, type ApiResult, type StatusData } from "../protocol/client.js";
import { readProfiles, reconcile, type Baseline, type SlotBase } from "../protocol/sync.js";
import { PlanError, planBatch, runBatch } from "../protocol/txn.js";
import { OfflineQueue, type QueueItem } from "../protocol/offlineQueue.js";
import { decodeRecord, encodeRecord, fromBase64, toBase64, type RecordView } from "../protocol/record.js";
import { crc32 } from "../protocol/crc32.js";
import { parseObject, type BinaryFlag, type DeviceHealth, type TelemetryV11 } from "../protocol/envelope.js";
import { parseP2Topic, topics, SN_RE } from "../protocol/topics.js";
import { realClock, type Clock } from "../protocol/clock.js";
import type { Schemas } from "../protocol/schemas.js";
import type { Args } from "../protocol/envelope.js";
import { CA3_OPS, CA3_TARGETS, Code, V11_OPS, type Ca3Target } from "../protocol/codes.js";
import { inspectCaPem, isCaTarget } from "../protocol/ca3.js";

export type SyncState = "unknown" | "syncing" | "synced" | "stale" | "conflict" | "offline" | "error";
export interface Reply {
  status: number;
  body: Record<string, unknown>;
}
export type Emit = (msg: Record<string, unknown>) => void;

interface Dev extends DeviceTelemetryState {
  sn: string;
  session: DeviceSession;
  client: FenceClient;
  baseline?: Baseline;
  online: boolean;
  syncState: SyncState;
  syncNote: string;
  lastSyncAt?: number;
  lastSeen: number;
  firstSeen: number;
  fw?: string;
  standardSeen: boolean;
  lock: Promise<unknown>;
  queued?: Promise<Reply>;
  timer?: unknown;
  txnSeq: number;
}

const MAX_LOG_PAYLOAD = 16384;

function serializeBaseline(b: Baseline): unknown {
  return {
    caps: b.caps,
    set_ver: b.set_ver,
    profile_rev: b.profile_rev,
    profiles: b.profiles,
    at: b.at,
    slots: b.slots.map((s) => ({ slot: s.slot, ver: s.ver, crc: s.crc, rec: s.rec ? toBase64(s.rec.raw) : undefined })),
  };
}
function deserializeBaseline(json: string): Baseline | undefined {
  try {
    const o = JSON.parse(json) as { caps: Baseline["caps"]; set_ver: number; profile_rev?: number; profiles: Baseline["profiles"]; at: number; slots: Array<{ slot: number; ver: number; crc?: number; rec?: string }> };
    const slots: SlotBase[] = o.slots.map((s) => {
      const base: SlotBase = { slot: s.slot, ver: s.ver, crc: s.crc };
      if (s.rec !== undefined && s.crc !== undefined) {
        const raw = fromBase64(s.rec);
        base.rec = { raw, view: decodeRecord(raw, s.crc) };
      }
      return base;
    });
    return { caps: o.caps, set_ver: o.set_ver, profile_rev: o.profile_rev, profiles: o.profiles, at: o.at, slots };
  } catch {
    return undefined;
  }
}

export class DeviceManager {
  private readonly devs = new Map<string, Dev>();
  readonly queue: OfflineQueue;
  private publisher: Publisher = { publish: () => undefined };
  private brokerUp = false;
  private timers: unknown[] = [];

  constructor(
    private readonly db: Db,
    private readonly cfg: Config,
    private readonly log: Logger,
    private readonly schemas: Schemas,
    private readonly emit: Emit,
    private readonly secrets: string[] = [],
    private readonly clock: Clock = realClock,
  ) {
    this.queue = new OfflineQueue(
      () => this.clock.now(),
      cfg.offlineTtlMs,
      (item) => {
        this.db.saveQueueItem(item.qid, item.sn, item);
        this.emit({ t: "queue", item });
        if (item.status !== "pending" && item.status !== "sending") this.record("queue", item.sn, { qid: item.qid, status: item.status, op: item.intent.op, note: item.note });
        this.touch(item.sn);
      },
    );
  }

  setPublisher(p: Publisher): void {
    this.publisher = p;
  }

  /** 启动：从库恢复设备、基线与排队；全部先置离线，等待 retained online 恢复。 */
  start(): void {
    this.queue.restore(this.db.loadQueue() as QueueItem[]);
    for (const row of this.db.allDevices()) {
      const dev = this.makeDev(row.sn, row);
      dev.online = false;
      dev.session.setOnline(false);
      dev.syncState = "offline";
      this.devs.set(row.sn, dev);
    }
    this.timers.push(
      setInterval(() => {
        this.queue.sweep();
        this.queue.prune(500);
        this.db.pruneQueue(this.queue.snapshot().map((i) => i.qid));
      }, 5000),
    );
    if (this.cfg.reconcileIntervalMs > 0) {
      this.timers.push(
        setInterval(() => {
          for (const d of this.devs.values()) if (d.online) this.scheduleReconcile(d.sn, "periodic", 0);
        }, this.cfg.reconcileIntervalMs),
      );
    }
  }

  stop(): void {
    for (const t of this.timers) clearInterval(t as NodeJS.Timeout);
    for (const d of this.devs.values()) {
      if (d.timer) clearTimeout(d.timer as NodeJS.Timeout);
      d.session.dispose();
    }
  }

  // ------------------------------------------------------------------ 设备登记

  private makeDev(sn: string, row?: DeviceRow): Dev {
    const now = this.clock.now();
    const dev = {
      sn,
      online: false,
      syncState: (row?.sync_state as SyncState | undefined) ?? "unknown",
      syncNote: row?.sync_note ?? "",
      lastSyncAt: row?.last_sync_at ?? undefined,
      lastSeen: row?.last_seen ?? now,
      firstSeen: row?.first_seen ?? now,
      fw: row?.fw ?? undefined,
      fix: row?.fix ?? undefined,
      alarm: row?.alarm ?? undefined,
      lat: row?.lat ?? undefined,
      lon: row?.lon ?? undefined,
      gga: row?.gga ?? undefined,
      telemetry: row?.telemetry_json ? JSON.parse(row.telemetry_json) as TelemetryV11 : undefined,
      health: row?.health_json ? JSON.parse(row.health_json) as DeviceHealth : {},
      standardSeen: false,
      lock: Promise.resolve(),
      txnSeq: (Math.floor(now / 1000) >>> 0) || 1,
    } as Dev;
    dev.session = new DeviceSession({
      sn,
      publisher: { publish: (t, p, q) => this.publisher.publish(t, p, q) },
      clock: this.clock,
      schemas: this.schemas,
      idStore: { load: () => row?.next_id ?? 1, save: (n) => this.db.updateDevice(sn, { next_id: n }) },
      trace: (e) => this.logTrace(e),
    });
    dev.client = new FenceClient(dev.session);
    if (row?.baseline_json) dev.baseline = deserializeBaseline(row.baseline_json);
    return dev;
  }

  private ensure(sn: string): Dev | undefined {
    const known = this.devs.get(sn);
    if (known) return known;
    if (!SN_RE.test(sn) || this.db.countDevices() >= this.cfg.maxDevices) return undefined;
    this.db.insertDevice(sn, this.clock.now());
    const dev = this.makeDev(sn);
    dev.session.setOnline(false);
    this.devs.set(sn, dev);
    this.record("device", sn, { note: "首次发现设备" });
    return dev;
  }
  private need(sn: string): Dev {
    const d = this.devs.get(sn);
    if (!d) throw new HttpError(404, "device-not-found", `设备 ${sn} 不存在`);
    return d;
  }

  // ------------------------------------------------------------------ 日志 / 事件 / 推送

  private logTrace(e: TraceEntry): void {
    const row = this.db.addLog({
      ts: e.at,
      sn: e.sn,
      dir: e.dir,
      topic: e.topic ?? null,
      qos: e.dir === "tx" ? 1 : null,
      op: e.op ?? null,
      msg_id: e.id ?? null,
      code: e.code ?? null,
      bytes: e.bytes ?? null,
      payload: e.payload !== undefined ? this.clip(e.payload) : null,
      note: e.note !== undefined ? redactText(e.note, this.secrets) : null,
    });
    this.emit({ t: "log", row });
  }
  private clip(s: string): string {
    return redactText(s.length > MAX_LOG_PAYLOAD ? s.slice(0, MAX_LOG_PAYLOAD) + "…[截断]" : s, this.secrets);
  }
  private logRx(sn: string | null, topic: string, qos: number, payload: string, note?: string, extra: { op?: string; code?: number } = {}): void {
    const row = this.db.addLog({ ts: this.clock.now(), sn, dir: "rx", topic, qos, op: extra.op ?? null, msg_id: null, code: extra.code ?? null, bytes: Buffer.byteLength(payload), payload: this.clip(payload), note: note ?? null });
    this.emit({ t: "log", row });
  }
  private record(kind: string, sn: string | null, data: Record<string, unknown>): void {
    const row = this.db.addEvent(this.clock.now(), sn, kind, data);
    this.emit({ t: "event", event: { ...row, data } });
  }

  private summary(d: Dev): Record<string, unknown> {
    const b = d.baseline;
    const ops = d.client.caps?.ops ?? b?.caps.ops ?? {};
    return {
      sn: d.sn,
      online: d.online,
      first_seen: d.firstSeen,
      last_seen: d.lastSeen,
      fw: d.fw ?? b?.caps.fw ?? null,
      set_ver: b?.set_ver ?? null,
      profile_rev: b?.profile_rev ?? null,
      fix: d.fix ?? null,
      alarm: d.alarm ?? null,
      position: d.lat !== undefined && d.lon !== undefined ? { lat: d.lat, lon: d.lon } : null,
      gga: d.gga ?? null,
      telemetry: d.telemetry ?? null,
      health: d.health,
      capabilities: {
        supportsProfileList: ops["alarm.profile.list"] === 1,
        supportsRemoteAlarm: ops["alarm.remote"] === 1,
        supportsCa3: this.ca3Supported(d),
      },
      sync_state: d.syncState,
      sync_note: d.syncNote,
      last_sync_at: d.lastSyncAt ?? null,
      slots_used: b ? b.slots.filter((s) => s.crc !== undefined).length : null,
      slots_total: b?.caps.limits.slots ?? null,
      queue_pending: this.queue.pendingCount(d.sn),
      conflicts_open: this.db.countOpenConflicts(d.sn),
    };
  }
  private touch(sn: string): void {
    const d = this.devs.get(sn);
    if (d) this.emit({ t: "device", device: this.summary(d) });
  }
  private persist(d: Dev, extra: Partial<DeviceRow> = {}): void {
    this.db.updateDevice(d.sn, {
      last_seen: d.lastSeen,
      online: d.online ? 1 : 0,
      sync_state: d.syncState,
      sync_note: d.syncNote,
      last_sync_at: d.lastSyncAt ?? null,
      fw: d.fw ?? d.baseline?.caps.fw ?? null,
      set_ver: d.baseline?.set_ver ?? null,
      profile_rev: d.baseline?.profile_rev ?? null,
      baseline_json: d.baseline ? JSON.stringify(serializeBaseline(d.baseline)) : null,
      ...extra,
    });
  }
  private setSync(d: Dev, state: SyncState, note = ""): void {
    d.syncState = state;
    d.syncNote = note;
    this.db.updateDevice(d.sn, { sync_state: state, sync_note: note });
    this.touch(d.sn);
  }

  // ------------------------------------------------------------------ MQTT 入口

  brokerState(up: boolean): void {
    this.brokerUp = up;
    if (!up) {
      for (const d of this.devs.values()) {
        d.session.setOnline(false);
        d.client.caps = undefined;
        d.standardSeen = false;
        if (d.online) {
          d.online = false;
          this.setSync(d, "offline", this.cfg.tb ? "与 ThingsBoard 的连接断开" : "与 MQTT broker 的连接断开");
          this.persist(d);
        }
      }
    }
  }
  get brokerConnected(): boolean {
    return this.brokerUp;
  }

  handleMessage(topic: string, payload: Buffer, qos: number, retain: boolean): void {
    const text = payload.toString("utf8");
    try {
      if (topic === topics.legacyTelemetry) return this.onLegacyTelemetry(text, qos);
      const p = parseP2Topic(topic);
      if (!p || p.kind === "req") return;
      if (p.kind === "telemetry") return this.onStandardTelemetry(p.sn, topic, payload, qos, retain);
      const dev = this.ensure(p.sn);
      if (!dev) return void this.log.warn(`设备数已达上限或 SN 非法，忽略 ${p.sn}`);
      dev.lastSeen = this.clock.now();
      if (p.kind === "resp") dev.session.handleResponse(payload);
      else if (p.kind === "evt") this.onEvt(dev, topic, qos, text);
      else if (p.kind === "online") this.onOnline(dev, topic, qos, text);
    } catch (e) {
      this.log.error(`处理 ${topic} 失败`, e);
    }
  }

  private parseJson(text: string): Record<string, unknown> | undefined {
    const r = parseObject(text);
    return r.ok ? (r.payload) : undefined;
  }

  private onOnline(dev: Dev, topic: string, qos: number, text: string): void {
    const v = this.parseJson(text);
    const errs = v ? this.schemas.check("messages", "online", v) : [{ path: "", message: "非 JSON 对象" }];
    this.logRx(dev.sn, topic, qos, text, errs.length ? `online Schema 不符：${errs[0].message}` : undefined);
    if (errs.length || !v) return;
    const on = v.online === true;
    if (dev.online === on) return;
    dev.online = on;
    dev.session.setOnline(on);
    this.record("online", dev.sn, { online: on });
    if (!on) {
      dev.standardSeen = false;
      dev.client.caps = undefined;
      this.setSync(dev, "offline", "设备离线");
      this.persist(dev);
    } else {
      this.setSync(dev, "unknown", "设备上线，等待对账");
      this.persist(dev);
      this.scheduleReconcile(dev.sn, "online", 0);
    }
  }

  private onEvt(dev: Dev, topic: string, qos: number, text: string): void {
    const v = this.parseJson(text);
    const errs = v ? this.schemas.checkEvent(v) : [{ path: "", message: "非 JSON 对象" }];
    this.logRx(dev.sn, topic, qos, text, errs.length ? `事件 Schema 不符：${errs[0].path} ${errs[0].message}` : undefined);
    if (errs.length || !v) {
      this.record("evt.invalid", dev.sn, { reason: errs[0]?.message ?? "invalid", payload: this.clip(text) });
      return;
    }
    const kind = String(v.evt);
    this.record(kind, dev.sn, v);
    switch (kind) {
      case "fence.changed":
        this.markStale(dev, `收到 fence.changed(${String(v.scope)})`);
        this.scheduleReconcile(dev.sn, "fence.changed");
        break;
      case "dev.boot":
        if (typeof v.fw === "string") dev.fw = v.fw;
        this.markStale(dev, "设备重启");
        this.scheduleReconcile(dev.sn, "dev.boot");
        break;
      case "fence.alarm": {
        if (dev.telemetry) break;
        const pos = v.position as { lat: number; lon: number };
        dev.lat = pos.lat;
        dev.lon = pos.lon;
        this.persist(dev, { lat: pos.lat, lon: pos.lon });
        break;
      }
      case "dev.ca":
        this.emit({ t: "ca", sn: dev.sn, event: v });
        break;
    }
    this.touch(dev.sn);
  }

  private onStandardTelemetry(sn: string, topic: string, payload: Buffer, qos: number, retain: boolean): void {
    const t = decodeTelemetry(payload, retain, this.schemas);
    this.logRx(sn, topic, qos, payload.toString("utf8"), typeof t === "string" ? t : undefined);
    if (typeof t === "string") return;
    const d = this.ensure(sn);
    if (!d) return;
    d.standardSeen = true;
    d.lastSeen = this.clock.now();
    applyTelemetry(d, t);
    this.persistTelemetry(d);
    this.checkTelemetryDrift(d, t.set_ver, t.profile_rev);
    this.touch(sn);
  }

  private saveStatus(d: Dev, status: StatusData): void {
    mergeHealth(d.health, status);
    d.fix = status.fix;
    d.alarm = status.alarm;
    d.lastSeen = this.clock.now();
    this.db.updateDevice(d.sn, { last_seen: d.lastSeen, fix: d.fix, alarm: d.alarm, health_json: JSON.stringify(d.health) });
  }

  private persistTelemetry(d: Dev): void {
    this.db.updateDevice(d.sn, { last_seen: d.lastSeen, ...telemetryColumns(d) });
  }

  private onLegacyTelemetry(text: string, qos: number): void {
    const v = this.parseJson(text);
    const sn = typeof v?.client_id === "string" ? v.client_id : null;
    const errs = v ? this.schemas.check("messages", "legacy.telemetry", v) : [{ path: "", message: "非 JSON 对象" }];
    this.logRx(sn, topics.legacyTelemetry, qos, text, errs.length ? `遥测 Schema 不符：${errs[0].message}` : undefined);
    if (errs.length || !v || !sn) return;
    const dev = this.ensure(sn);
    if (!dev || dev.standardSeen) return;
    if (dev.telemetry && (!dev.client.caps || V11_OPS.some((op) => dev.client.supports(op)))) return;
    dev.lastSeen = this.clock.now();
    applyLegacyTelemetry(dev, v);
    this.persistTelemetry(dev);
    this.checkTelemetryDrift(dev, v.fence_set_ver, v.profile_rev);
    this.touch(sn);
  }

  private checkTelemetryDrift(d: Dev, setVer: unknown, profileRev: unknown): void {
    const b = d.baseline;
    if (!d.online || !b) return;
    const setDrift = typeof setVer === "number" && setVer !== b.set_ver;
    const profileDrift = typeof profileRev === "number" && profileRev !== b.profile_rev &&
      (b.caps.ops["alarm.profile.list"] === 1 || b.caps.ops["alarm.profile.get"] === 1);
    if (setDrift || profileDrift) {
      this.markStale(d, "遥测中的 set_ver/profile_rev 与基线不一致");
      this.scheduleReconcile(d.sn, "telemetry");
    }
  }

  private markStale(d: Dev, note: string): void {
    if (d.syncState === "synced" || d.syncState === "unknown") this.setSync(d, "stale", note);
  }

  // ------------------------------------------------------------------ 互斥与对账

  private withLock<T>(d: Dev, fn: () => Promise<T>): Promise<T> {
    const run = d.lock.then(fn, fn);
    d.lock = run.catch(() => undefined);
    return run;
  }

  scheduleReconcile(sn: string, reason: string, delayMs = this.cfg.reconcileDebounceMs): void {
    const d = this.devs.get(sn);
    if (!d || !d.online || d.timer) return;
    d.timer = setTimeout(() => {
      d.timer = undefined;
      void this.reconcileNow(sn, reason).catch((e) => this.log.error(`对账 ${sn} 失败`, e));
    }, delayMs);
  }

  /** 公开对账：合并并发请求（排队中的对账只保留一个）。 */
  reconcileNow(sn: string, reason = "manual"): Promise<Reply> {
    const d = this.need(sn);
    if (d.queued) return d.queued;
    const p = this.withLock(d, async () => {
      d.queued = undefined;
      await this.reconcileLocked(d, reason);
      return this.replyState(d);
    });
    d.queued = p;
    return p;
  }
  private replyState(d: Dev): Reply {
    return { status: 200, body: { ok: d.syncState !== "error" && d.syncState !== "offline", sync_state: d.syncState, sync_note: d.syncNote, device: this.summary(d) } };
  }

  private async reconcileLocked(d: Dev, reason: string): Promise<boolean> {
    const ok = await this.refreshLocked(d, reason);
    if (ok && this.queue.pendingCount(d.sn) > 0) {
      await this.queue.drain(
        d.sn,
        d.client,
        () => d.baseline,
        async () => void (await this.refreshLocked(d, "queue")),
      );
      if (d.baseline) await this.refreshLocked(d, "queue-done");
    }
    return ok;
  }

  /** 仅对账（不处理队列）。 */
  private async refreshLocked(d: Dev, reason: string): Promise<boolean> {
    if (!d.online) {
      this.setSync(d, "offline", "设备离线");
      return false;
    }
    this.setSync(d, "syncing", reason);
    const prev = d.baseline;
    const opts = { now: () => this.clock.now(), onStatus: (status: StatusData) => this.saveStatus(d, status) };
    const r = await reconcile(d.client, { ...opts, prev, observedProfileRev: reason === "telemetry" ? d.telemetry?.profile_rev : undefined });
    if (!r.ok || !r.baseline) {
      const state: SyncState = d.online ? "error" : "offline";
      this.setSync(d, state, r.error ?? "对账失败");
      this.record("sync", d.sn, { ok: false, reason, error: r.error, steps: r.steps });
      return false;
    }
    let base = r.baseline;
    if (prev && base.set_ver < prev.set_ver) {
      // set_ver 倒退：SN 被复用/设备被重置，旧基线、排队意图与冲突全部失效
      this.queue.discardAll(d.sn, "设备 set_ver 倒退，视为 SN 复用/重置");
      this.db.dismissConflicts(d.sn);
      this.record("sn-reset", d.sn, { prev_set_ver: prev.set_ver, set_ver: base.set_ver });
      base = (await reconcile(d.client, opts)).baseline ?? base;
    }
    d.baseline = base;
    d.fw = base.caps.fw;
    d.lastSyncAt = this.clock.now();
    d.lastSeen = d.lastSyncAt;
    const open = this.db.countOpenConflicts(d.sn);
    d.syncState = open > 0 ? "conflict" : "synced";
    d.syncNote = open > 0 ? `${open} 项未解决冲突` : reason;
    this.persist(d);
    if (r.changedSlots.length || r.setVerChanged || r.profileChanged || !prev) {
      this.record("sync", d.sn, { ok: true, reason, set_ver: base.set_ver, changed_slots: r.changedSlots, set_ver_changed: r.setVerChanged, profile_changed: r.profileChanged });
    }
    this.touch(d.sn);
    return true;
  }

  // ------------------------------------------------------------------ 读取

  list(): Array<Record<string, unknown>> {
    return [...this.devs.values()].map((d) => this.summary(d));
  }

  private slotJson(s: SlotBase): Record<string, unknown> {
    return { slot: s.slot, ver: s.ver, occupied: s.crc !== undefined, crc: s.crc ?? null, view: s.rec?.view ?? null };
  }
  fences(sn: string): Record<string, unknown> {
    const d = this.need(sn);
    const b = d.baseline;
    return { sn, set_ver: b?.set_ver ?? null, limits: b?.caps.limits ?? null, baseline_at: b?.at ?? null, slots: b ? b.slots.map((s) => this.slotJson(s)) : [], profiles: b ? Object.values(b.profiles) : [], profile_rev: b?.profile_rev ?? null };
  }
  private ca3Supported(d: Dev): boolean {
    const ops = d.client.caps?.ops ?? d.baseline?.caps.ops;
    return !!ops && CA3_OPS.every((op) => ops[op] === 1);
  }
  detail(sn: string): Record<string, unknown> {
    const d = this.need(sn);
    return {
      ...this.summary(d),
      caps: d.baseline?.caps ?? null,
      ca3_supported: this.ca3Supported(d),
      ...this.fences(sn),
      queue: this.queue.list(sn).slice(-50),
      conflicts: this.conflicts(sn, "open"),
    };
  }

  conflicts(sn?: string, status?: string): Array<Record<string, unknown>> {
    return this.db.listConflicts(sn, status).map((c) => {
      const data = JSON.parse(c.data) as Record<string, unknown>;
      const d = this.devs.get(c.sn);
      let theirs: unknown = null;
      if (d?.baseline) {
        if (c.kind === "slot" && c.slot !== null) {
          const s = d.baseline.slots.find((x) => x.slot === c.slot);
          theirs = s ? this.slotJson(s) : null;
        } else if (c.kind === "profile") theirs = { profile_rev: d.baseline.profile_rev, profiles: Object.values(d.baseline.profiles) };
        else if (c.kind === "batch") theirs = { set_ver: d.baseline.set_ver, slots: d.baseline.slots.map((s) => this.slotJson(s)) };
      }
      return { id: c.id, sn: c.sn, ts: c.ts, kind: c.kind, slot: c.slot, status: c.status, ...data, theirs };
    });
  }

  // ------------------------------------------------------------------ 写入

  private fail(e: unknown): Reply | undefined {
    const m = inputMessage(e);
    return m !== undefined ? { status: 400, body: { error: "invalid", message: m } } : undefined;
  }

  private checkLimits(d: Dev, slot: number, view?: RecordView): void {
    const lim = d.baseline?.caps.limits;
    if (!lim) return;
    if (slot >= lim.slots) throw new HttpError(400, "invalid", `槽号 ${slot} 超出设备槽数 ${lim.slots}`);
    if (view && view.points.length > lim.max_points) throw new HttpError(400, "invalid", `点数 ${view.points.length} 超过设备上限 ${lim.max_points}`);
    if (view && view.type >= lim.types) throw new HttpError(400, "invalid", `type ${view.type} 超过设备上限 ${lim.types}`);
  }
  private baseVer(d: Dev, slot: number, given?: number): number {
    if (given !== undefined) return given;
    const s = d.baseline?.slots.find((x) => x.slot === slot);
    if (!s) throw new HttpError(409, "no-baseline", "尚无设备基线，请先对账或提供 if_ver");
    return s.ver;
  }

  /** 写后统一处理：成功→刷新基线；9→登记冲突；其余映射为 HTTP 回复。 */
  private async afterWrite(d: Dev, r: ApiResult<unknown>, what: { op: string; kind: "slot" | "profile" | "batch"; slot?: number; mine: Record<string, unknown> }): Promise<Reply> {
    const base = { op: what.op, slot: what.slot };
    if (r.kind === "ok") {
      this.record("write", d.sn, { ...base, ok: true, result: r.data as Record<string, unknown> });
      await this.refreshLocked(d, `after ${what.op}`);
      return { status: 200, body: { ok: true, result: r.data as Record<string, unknown>, device: this.summary(d) } };
    }
    if (r.kind === "error" && r.code === 9) {
      const row = this.db.addConflict(d.sn, this.clock.now(), what.kind, what.slot ?? null, { op: what.op, mine: what.mine, device: r.data });
      this.record("conflict", d.sn, { id: row.id, ...base, device: r.data });
      await this.refreshLocked(d, "conflict");
      d.syncState = "conflict";
      d.syncNote = `${this.db.countOpenConflicts(d.sn)} 项未解决冲突`;
      this.persist(d);
      this.touch(d.sn);
      const c = this.conflicts(d.sn, "open").find((x) => x.id === row.id);
      return { status: 409, body: { error: "conflict", code: 9, conflict_id: row.id, conflict: c ?? null, device: r.data } };
    }
    if (r.kind === "error") {
      this.record("write", d.sn, { ...base, ok: false, code: r.code, msg: r.msg });
      return { status: 422, body: { error: "device", code: r.code, msg: r.msg, data: r.data } };
    }
    if (r.kind === "unknown") {
      this.record("write", d.sn, { ...base, ok: false, unknown: true, reason: r.reason });
      await this.refreshLocked(d, "unknown-outcome");
      return { status: 504, body: { error: "unknown", reason: r.reason, hint: "写入结果未知，已触发对账；请以设备基线为准", device: this.summary(d) } };
    }
    return { status: 503, body: { error: "rejected", reason: r.reason } };
  }

  private enqueue(d: Dev, op: "fence.put" | "fence.patch" | "fence.del" | "alarm.profile.set", args: Args): Reply {
    const item = this.queue.enqueue(d.sn, { op, args });
    return { status: 202, body: { queued: true, qid: item.qid, expires_at: item.expires_at, ttl_ms: item.expires_at - item.created_at } };
  }

  async putFence(sn: string, slot: number, body: unknown, ifVer?: number): Promise<Reply> {
    const d = this.need(sn);
    try {
      const view = parseView(body);
      const raw = encodeRecord(view);
      this.checkLimits(d, slot, view);
      const ver = this.baseVer(d, slot, ifVer);
      if (!d.online) return this.enqueue(d, "fence.put", { slot, if_ver: ver, crc: crc32(raw), rec: toBase64(raw) });
      return await this.withLock(d, async () => {
        const r = await d.client.put(slot, ver, raw);
        return this.afterWrite(d, r, { op: "fence.put", kind: "slot", slot, mine: { op: "put", if_ver: ver, view } });
      });
    } catch (e) {
      return this.mapErr(e);
    }
  }

  async patchFence(sn: string, slot: number, fields: Record<string, unknown>, ifVer?: number): Promise<Reply> {
    const d = this.need(sn);
    try {
      const allowed = ["name", "enable", "led_warn", "beep_warn", "motor_warn", "warn_type", "type"];
      const args: Args = {};
      for (const [k, v] of Object.entries(fields)) {
        if (!allowed.includes(k)) throw new HttpError(400, "invalid", `不允许的字段 ${k}`);
        args[k] = v;
      }
      if (!Object.keys(args).length) throw new HttpError(400, "invalid", "patch 至少包含一个字段");
      this.checkLimits(d, slot);
      const ver = this.baseVer(d, slot, ifVer);
      if (!d.online) return this.enqueue(d, "fence.patch", { slot, if_ver: ver, ...args });
      return await this.withLock(d, async () => {
        const r = await d.client.patch(slot, ver, args);
        return this.afterWrite(d, r, { op: "fence.patch", kind: "slot", slot, mine: { op: "patch", if_ver: ver, fields: args } });
      });
    } catch (e) {
      return this.mapErr(e);
    }
  }

  async deleteFence(sn: string, slot: number, ifVer?: number): Promise<Reply> {
    const d = this.need(sn);
    try {
      this.checkLimits(d, slot);
      const ver = this.baseVer(d, slot, ifVer);
      if (!d.online) return this.enqueue(d, "fence.del", { slot, if_ver: ver });
      return await this.withLock(d, async () => {
        const r = await d.client.del(slot, ver);
        return this.afterWrite(d, r, { op: "fence.del", kind: "slot", slot, mine: { op: "del", if_ver: ver } });
      });
    } catch (e) {
      return this.mapErr(e);
    }
  }

  /** 批量：desired 为目标整套（未列出的占用槽将被清空）。离线不排队。 */
  async batch(sn: string, body: { fences: Array<Record<string, unknown> & { slot: number }>; if_set_ver?: number }): Promise<Reply> {
    const d = this.need(sn);
    try {
      if (!d.online) return { status: 409, body: { error: "offline", message: "批量事务要求设备在线，不支持离线排队" } };
      const desired = new Map<number, Uint8Array>();
      const views = new Map<number, RecordView>();
      for (const f of body.fences) {
        const slot = f.slot as number;
        if (!Number.isInteger(slot) || slot < 0 || slot > 255 || desired.has(slot)) throw new HttpError(400, "invalid", `槽号非法或重复：${String(slot)}`);
        const view = parseView(f);
        views.set(slot, view);
        desired.set(slot, encodeRecord(view));
      }
      return await this.withLock(d, async () => {
        const b = d.baseline;
        if (!b) return { status: 409, body: { error: "no-baseline", message: "尚无设备基线" } };
        if (body.if_set_ver !== undefined && body.if_set_ver !== b.set_ver) {
          const row = this.db.addConflict(d.sn, this.clock.now(), "batch", null, { op: "batch", mine: { fences: this.mineFences(desired) }, device: { set_ver: b.set_ver } });
          this.record("conflict", d.sn, { id: row.id, op: "batch", device: { set_ver: b.set_ver } });
          this.touch(d.sn);
          return { status: 409, body: { error: "conflict", code: 9, conflict_id: row.id, device: { set_ver: b.set_ver } } };
        }
        let plan;
        try {
          plan = planBatch(b, desired);
        } catch (e) {
          if (e instanceof PlanError) return { status: 400, body: { error: "invalid", message: e.message } };
          throw e;
        }
        const res = await runBatch(d.client, plan, {
          allocTxn: () => (d.txnSeq = (d.txnSeq + 1) >>> 0),
          onState: (s, detail) => this.emit({ t: "batch", sn: d.sn, state: s, detail }),
        });
        this.record("batch", d.sn, { state: res.state, txn: res.txn, detail: res.detail, set_ver: res.set_ver, items: res.items, log: res.log });
        if (res.state === "committed") {
          await this.refreshLocked(d, "after batch");
          return { status: 200, body: { ok: true, result: { txn: res.txn, set_ver: res.set_ver, items: res.items }, device: this.summary(d) } };
        }
        if (res.state === "conflict") {
          const row = this.db.addConflict(d.sn, this.clock.now(), "batch", null, { op: "batch", mine: { fences: this.mineFences(desired) }, device: res.conflict });
          this.record("conflict", d.sn, { id: row.id, op: "batch", device: res.conflict });
          await this.refreshLocked(d, "conflict");
          d.syncState = "conflict";
          this.persist(d);
          this.touch(d.sn);
          return { status: 409, body: { error: "conflict", code: 9, conflict_id: row.id, device: res.conflict ?? {} } };
        }
        if (res.needReconcile) await this.refreshLocked(d, "batch-" + res.state);
        const status = res.state === "unknown" ? 504 : 422;
        return { status, body: { error: res.state === "unknown" ? "unknown" : "device", state: res.state, detail: res.detail, code: res.code ?? null, log: res.log } };
      });
    } catch (e) {
      return this.mapErr(e);
    }
  }
  private mineFences(desired: Map<number, Uint8Array>): Array<Record<string, unknown>> {
    return [...desired].map(([slot, raw]) => ({ slot, ...decodeRecord(raw, crc32(raw)) }));
  }

  async setRemoteAlarm(sn: string, active: BinaryFlag): Promise<Reply> {
    const d = this.need(sn);
    return this.withLock(d, async () => {
      if (!d.online) return { status: 409, body: { error: "offline", message: "设备离线" } };
      if (!d.client.supports("alarm.remote")) return { status: 422, body: { error: "unsupported", code: Code.UNSUPPORTED, message: "设备未宣告 alarm.remote" } };
      const r = await d.client.remoteAlarm(active);
      if (r.kind !== "ok") {
        if (r.kind === "unknown" || r.kind === "rejected") this.scheduleReconcile(sn, "alarm.remote");
        return this.operationFailure(r);
      }
      mergeHealth(d.health, { remote_alarm: r.data.active });
      d.lastSeen = this.clock.now();
      this.db.updateDevice(sn, { last_seen: d.lastSeen, health_json: JSON.stringify(d.health) });
      this.record("alarm.remote", sn, { active: r.data.active });
      this.touch(sn);
      return { status: 200, body: { ok: true, active: r.data.active } };
    });
  }

  profiles(sn: string): { profile_rev: number | null; profiles: Baseline["profiles"][number][] } {
    const b = this.need(sn).baseline;
    return { profile_rev: b?.profile_rev ?? null, profiles: Object.values(b?.profiles ?? {}) };
  }

  async refreshProfiles(sn: string): Promise<Reply> {
    const d = this.need(sn);
    return this.withLock(d, async () => {
      if (!d.online) return { status: 409, body: { error: "offline", message: "设备离线" } };
      const b = d.baseline;
      if (!b || !d.client.caps) return { status: 409, body: { error: "no-baseline", message: "请先完成设备对账" } };
      if (!d.client.supports("alarm.profile.list") && !d.client.supports("alarm.profile.get")) {
        return { status: 422, body: { error: "unsupported", code: Code.UNSUPPORTED, message: "设备未宣告档案读取操作" } };
      }
      const r = await readProfiles(d.client);
      if (r.kind !== "ok") return this.operationFailure(r);
      d.baseline = { ...b, ...r.data };
      d.lastSeen = this.clock.now();
      this.persist(d);
      this.touch(sn);
      return { status: 200, body: { ok: true, ...this.profiles(sn) } };
    });
  }

  private operationFailure(r: Exclude<ApiResult<unknown>, { kind: "ok" }>): Reply {
    if (r.kind === "error") return { status: 422, body: { error: "device", code: r.code, msg: r.msg, data: r.data } };
    return { status: r.kind === "unknown" ? 504 : 503, body: { error: r.kind, message: r.reason } };
  }

  async setProfile(sn: string, type: number, body: unknown, ifRev?: number): Promise<Reply> {
    const d = this.need(sn);
    try {
      const p: ProfileInput = parseProfile(body);
      const lim = d.baseline?.caps.limits;
      if (lim && type >= lim.types) throw new HttpError(400, "invalid", `type ${type} 超出设备范围`);
      if (lim?.sounds !== undefined && p.sound >= lim.sounds) throw new HttpError(400, "invalid", `sound ${p.sound} 超出设备范围 ${lim.sounds}`);
      const rev = ifRev ?? d.baseline?.profile_rev;
      if (rev === undefined) throw new HttpError(409, "no-baseline", "尚无档案基线，请先对账或提供 if_profile_rev");
      if (!d.online) return this.enqueue(d, "alarm.profile.set", { type, if_profile_rev: rev, ...p });
      return await this.withLock(d, async () => {
        const r = await d.client.profileSet(type, rev, p);
        return this.afterWrite(d, r, { op: "alarm.profile.set", kind: "profile", mine: { op: "profile", type, if_profile_rev: rev, profile: p } });
      });
    } catch (e) {
      return this.mapErr(e);
    }
  }

  // ------------------------------------------------------------------ 冲突处理 / 重置 / 排队

  /** action: use-device 采纳设备当前值；overwrite 以设备最新版本为前提重放我的修改。 */
  async resolveConflict(id: number, action: string): Promise<Reply> {
    const row = this.db.getConflict(id);
    if (!row) return { status: 404, body: { error: "not-found" } };
    if (row.status !== "open") return { status: 409, body: { error: "not-open", status: row.status } };
    const d = this.need(row.sn);
    const data = JSON.parse(row.data) as { op: string; mine: Record<string, any> };
    if (action === "use-device") {
      this.db.setConflictStatus(id, "resolved");
      this.record("conflict", d.sn, { id, resolved: "use-device" });
      this.afterConflictChange(d);
      return { status: 200, body: { ok: true } };
    }
    if (action !== "overwrite") return { status: 400, body: { error: "invalid", message: "action 必须为 use-device 或 overwrite" } };
    // 先对账取得最新前提
    await this.reconcileNow(d.sn, "resolve-conflict");
    const b = d.baseline;
    if (!b) return { status: 409, body: { error: "no-baseline" } };
    let reply: Reply;
    const m = data.mine;
    if (row.kind === "slot" && row.slot !== null) {
      const cur = b.slots.find((s) => s.slot === row.slot);
      if (!cur) return { status: 409, body: { error: "no-baseline" } };
      if (m.op === "put") reply = await this.putFence(d.sn, row.slot, m.view, cur.ver);
      else if (m.op === "patch") reply = cur.crc === undefined ? { status: 409, body: { error: "slot-empty", message: "设备槽已被清空，无法 patch" } } : await this.patchFence(d.sn, row.slot, m.fields, cur.ver);
      else reply = cur.crc === undefined ? { status: 200, body: { ok: true, note: "槽已为空" } } : await this.deleteFence(d.sn, row.slot, cur.ver);
    } else if (row.kind === "profile") {
      reply = await this.setProfile(d.sn, m.type, m.profile, b.profile_rev);
    } else {
      reply = await this.batch(d.sn, { fences: m.fences, if_set_ver: b.set_ver });
    }
    if (reply.status === 200 || reply.status === 202) {
      this.db.setConflictStatus(id, "resolved");
      this.record("conflict", d.sn, { id, resolved: "overwrite" });
      this.afterConflictChange(d);
    }
    return reply;
  }
  private afterConflictChange(d: Dev): void {
    if (d.syncState === "conflict" && this.db.countOpenConflicts(d.sn) === 0) this.setSync(d, d.online ? "synced" : "offline", "冲突已处理");
    else this.touch(d.sn);
  }

  /** 管理员重置：丢弃基线、排队与冲突后重新对账（用于 SN 被复用到另一台设备）。 */
  async resetDevice(sn: string): Promise<Reply> {
    const d = this.need(sn);
    await this.withLock(d, async () => {
      this.queue.discardAll(sn, "管理员重置设备");
      this.db.dismissConflicts(sn);
      d.baseline = undefined;
      d.telemetry = undefined;
      d.health = {};
      d.standardSeen = false;
      d.lat = d.lon = d.gga = d.fix = d.alarm = undefined;
      this.persist(d, telemetryColumns(d));
      this.record("sn-reset", sn, { by: "admin" });
      await this.refreshLocked(d, "reset");
    });
    return this.replyState(d);
  }

  queueList(sn?: string): QueueItem[] {
    return this.queue.list(sn);
  }
  discardQueued(qid: number): boolean {
    return this.queue.discard(qid);
  }

  // ------------------------------------------------------------------ CA3 远程证书联调

  private mapCaReply<T>(r: ApiResult<T>, extra: Record<string, unknown> = {}): Reply {
    if (r.kind === "ok") return { status: 200, body: { ok: true, result: r.data, schema_errors: r.schemaErrors, ...extra } };
    if (r.kind === "error") return { status: 422, body: { error: "device", code: r.code, msg: r.msg, data: r.data, schema_errors: r.schemaErrors, ...extra } };
    if (r.kind === "unknown") return { status: 504, body: { error: "unknown", reason: r.reason, hint: "CA3 请求结果未知，请在设备恢复在线后用新 ID 查 cfg.ca.get 对账", ...extra } };
    return { status: 503, body: { error: "rejected", reason: r.reason, ...extra } };
  }

  async caGet(sn: string, target?: string): Promise<Reply> {
    const d = this.need(sn);
    if (target !== undefined && !isCaTarget(target)) {
      return { status: 400, body: { error: "invalid", message: "target 必须是 mqtt、ntrip 或 http" } };
    }
    if (!d.online) return { status: 409, body: { error: "offline", message: "设备离线，无法查询 CA" } };
    return this.withLock(d, async () => {
      if (target) {
        const r = await d.client.caGet(target);
        return this.mapCaReply(r, { target, supported: this.ca3Supported(d) });
      }
      const targets: Record<string, unknown> = {};
      for (const t of CA3_TARGETS) {
        const r = await d.client.caGet(t);
        if (r.kind === "ok") targets[t] = { ok: true, data: r.data, schema_errors: r.schemaErrors };
        else if (r.kind === "error") targets[t] = { ok: false, code: r.code, msg: r.msg, data: r.data, schema_errors: r.schemaErrors };
        else targets[t] = { ok: false, error: r.kind, reason: r.reason };
      }
      return { status: 200, body: { ok: true, supported: this.ca3Supported(d), targets } };
    });
  }

  async caUpload(
    sn: string,
    target: string,
    body: { pem?: unknown; skip_precheck?: unknown; sha256_override?: unknown },
  ): Promise<Reply> {
    const d = this.need(sn);
    if (!isCaTarget(target)) return { status: 400, body: { error: "invalid", message: "target 必须是 mqtt、ntrip 或 http" } };
    if (typeof body.pem !== "string" || body.pem.length === 0) {
      return { status: 400, body: { error: "invalid", message: "pem 必须是非空字符串" } };
    }
    const skipPrecheck = body.skip_precheck === true;
    const shaOverride = body.sha256_override;
    if (shaOverride !== undefined && (typeof shaOverride !== "string" || !/^[0-9a-f]{64}$/.test(shaOverride))) {
      return { status: 400, body: { error: "invalid", message: "sha256_override 必须是 64 位小写十六进制" } };
    }
    const inspect = inspectCaPem(body.pem, new Date(this.clock.now()));
    if (inspect.size < 1 || inspect.size > 4096) {
      return { status: 400, body: { error: "invalid", message: inspect.reason ?? "PEM 长度超限", inspect } };
    }
    if (!skipPrecheck && !inspect.ok) {
      return { status: 400, body: { error: "precheck-failed", code: inspect.code, message: inspect.reason, inspect } };
    }
    if (!d.online) return { status: 409, body: { error: "offline", message: "设备离线，CA3 上传要求活动 TLS 会话，不支持离线排队" } };
    return this.withLock(d, async () => {
      const t0 = this.clock.now();
      const pageLogs: Array<{ page: number; pages: number; kind: string; code?: number; msg?: string }> = [];
      const res = await d.client.caUpload(target as Ca3Target, body.pem as string, {
        sha256Override: shaOverride as string | undefined,
        onPage: ({ page, pages, result }) => {
          pageLogs.push({
            page,
            pages,
            kind: result.kind,
            ...(result.kind === "ok" ? { code: 0 } : result.kind === "error" ? { code: result.code, msg: result.msg } : {}),
          });
        },
      });
      const ms = this.clock.now() - t0;
      const r = res.result;
      this.record("ca.upload", sn, {
        target,
        sha256: res.sha256,
        size: res.size,
        pages: res.pages,
        sent_pages: res.sentPages,
        ok: r.kind === "ok",
        ...(r.kind === "ok"
          ? { staged: r.data.staged, applied: r.data.applied }
          : r.kind === "error"
            ? { code: r.code, msg: r.msg }
            : { reason: r.reason }),
        ms,
      });
      return this.mapCaReply(res.result, {
        target,
        sha256: res.sha256,
        size: res.size,
        pages: res.pages,
        sent_pages: res.sentPages,
        page_logs: pageLogs,
        inspect,
        ms,
      });
    });
  }

  async caReset(sn: string, target: string): Promise<Reply> {
    const d = this.need(sn);
    if (!isCaTarget(target)) return { status: 400, body: { error: "invalid", message: "target 必须是 mqtt、ntrip 或 http" } };
    if (!d.online) return { status: 409, body: { error: "offline", message: "设备离线，无法删除 CA" } };
    return this.withLock(d, async () => {
      const t0 = this.clock.now();
      const r = await d.client.caReset(target);
      const ms = this.clock.now() - t0;
      this.record("ca.reset", sn, {
        target,
        ok: r.kind === "ok",
        ...(r.kind === "error" ? { code: r.code, msg: r.msg } : r.kind !== "ok" ? { reason: r.reason } : {}),
        ms,
      });
      return this.mapCaReply(r, { target, ms });
    });
  }

  // ------------------------------------------------------------------ 管理员手动 op（诊断）

  async manualOp(sn: string, op: unknown, args: unknown): Promise<Reply> {
    const d = this.need(sn);
    if (typeof op !== "string" || !/^[a-z0-9._-]{1,48}$/i.test(op)) return { status: 400, body: { error: "invalid", message: "op 必须是 1..48 字符的操作名" } };
    if (args !== undefined && (typeof args !== "object" || args === null || Array.isArray(args))) return { status: 400, body: { error: "invalid", message: "args 必须是对象" } };
    return this.withLock(d, async () => {
      const t0 = this.clock.now();
      const o = await d.session.request(op, (args as Args) ?? {});
      const ms = this.clock.now() - t0;
      this.record("manual-op", sn, { op, args: (args as Args) ?? {}, outcome: o.kind, code: o.kind === "response" ? o.resp.code : null, ms });
      if (o.kind === "response" && o.resp.code === 0 && /^(fence\.(put|patch|del|sync)|alarm\.profile\.set)/.test(op)) this.scheduleReconcile(sn, "manual-op", 0);
      if (o.kind === "response") return { status: 200, body: { outcome: "response", resp: o.resp, attempts: o.attempts, schema_errors: o.schemaErrors, ms } };
      return { status: 200, body: { outcome: o.kind, reason: o.reason, ms } };
    });
  }

  private mapErr(e: unknown): Reply {
    if (e instanceof HttpError) return { status: e.status, body: { error: e.code, message: e.message } };
    const f = this.fail(e);
    if (f) return f;
    this.log.error("写入处理异常", e);
    return { status: 500, body: { error: "internal" } };
  }

  describeResult(r: ApiResult<unknown>): string {
    return describe(r);
  }
}

export class HttpError extends Error {
  constructor(
    readonly status: number,
    readonly code: string,
    message: string,
  ) {
    super(message);
  }
}
