// SQLite 持久化（node:sqlite，无原生依赖）。所有写入同步完成；JSON 列由调用方序列化。
import { mkdirSync } from "node:fs";
import path from "node:path";
import { DatabaseSync, type StatementSync } from "node:sqlite";

export interface DeviceRow {
  sn: string;
  alias: string;
  enabled: number;
  first_seen: number;
  last_seen: number;
  online: number;
  fw: string | null;
  set_ver: number | null;
  profile_rev: number | null;
  fix: string | null;
  alarm: number | null;
  lat: number | null;
  lon: number | null;
  gga: string | null;
  telemetry_json: string | null;
  health_json: string | null;
  next_id: number;
  sync_state: string;
  sync_note: string | null;
  last_sync_at: number | null;
  baseline_json: string | null;
}
export type DiscoveryMode = "auto" | "allowlist";
export interface CustomSubscription {
  topic: string;
  qos: 0 | 1;
  created_at: number;
}
export interface EventRow {
  id: number;
  ts: number;
  sn: string | null;
  kind: string;
  data: string;
}
export interface MqttLogRow {
  id: number;
  ts: number;
  sn: string | null;
  dir: string;
  topic: string | null;
  qos: number | null;
  op: string | null;
  msg_id: number | null;
  code: number | null;
  bytes: number | null;
  payload: string | null;
  note: string | null;
}
export interface ConflictRow {
  id: number;
  sn: string;
  ts: number;
  kind: string;
  slot: number | null;
  status: string;
  data: string;
}
export interface LogFilter {
  sn?: string;
  dir?: string;
  op?: string;
  code?: number;
  topic?: string;
  q?: string;
  from?: number;
  to?: number;
  limit?: number;
  before?: number;
}

const SCHEMA = `
CREATE TABLE IF NOT EXISTS meta (k TEXT PRIMARY KEY, v TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS kv_settings (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS custom_subscriptions (
  topic TEXT PRIMARY KEY, qos INTEGER NOT NULL DEFAULT 0, created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS devices (
  sn TEXT PRIMARY KEY, first_seen INTEGER NOT NULL, last_seen INTEGER NOT NULL, online INTEGER NOT NULL DEFAULT 0,
  fw TEXT, set_ver INTEGER, profile_rev INTEGER, fix TEXT, alarm INTEGER, lat REAL, lon REAL, gga TEXT,
  next_id INTEGER NOT NULL DEFAULT 1, sync_state TEXT NOT NULL DEFAULT 'unknown', sync_note TEXT, last_sync_at INTEGER, baseline_json TEXT
);
CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY AUTOINCREMENT, ts INTEGER NOT NULL, sn TEXT, kind TEXT NOT NULL, data TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS events_sn ON events(sn, id);
CREATE INDEX IF NOT EXISTS events_kind ON events(kind, id);
CREATE TABLE IF NOT EXISTS mqtt_log (
  id INTEGER PRIMARY KEY AUTOINCREMENT, ts INTEGER NOT NULL, sn TEXT, dir TEXT NOT NULL, topic TEXT, qos INTEGER,
  op TEXT, msg_id INTEGER, code INTEGER, bytes INTEGER, payload TEXT, note TEXT
);
CREATE INDEX IF NOT EXISTS mqtt_log_sn ON mqtt_log(sn, id);
CREATE TABLE IF NOT EXISTS queue (qid INTEGER PRIMARY KEY, sn TEXT NOT NULL, item TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS conflicts (
  id INTEGER PRIMARY KEY AUTOINCREMENT, sn TEXT NOT NULL, ts INTEGER NOT NULL, kind TEXT NOT NULL, slot INTEGER,
  status TEXT NOT NULL DEFAULT 'open', data TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS conflicts_sn ON conflicts(sn, id);
`;

export class Db {
  readonly sqlite: DatabaseSync;
  private readonly stmts = new Map<string, StatementSync>();
  private logInserts = 0;
  private eventInserts = 0;

  constructor(
    file: string,
    private readonly keep = { mqttLog: 50_000, events: 20_000 },
  ) {
    if (file !== ":memory:") mkdirSync(path.dirname(path.resolve(file)), { recursive: true });
    this.sqlite = new DatabaseSync(file);
    this.sqlite.exec("PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA busy_timeout = 3000;");
    this.sqlite.exec(SCHEMA);
    this.transaction(() => {
      const columns = new Set(this.st("PRAGMA table_info(devices)").all().map((c) => c.name));
      for (const [name, type] of [
        ["telemetry_json", "TEXT"],
        ["health_json", "TEXT"],
        ["alias", "TEXT NOT NULL DEFAULT ''"],
        ["enabled", "INTEGER NOT NULL DEFAULT 1"],
      ]) {
        if (!columns.has(name)) this.sqlite.exec(`ALTER TABLE devices ADD COLUMN ${name} ${type}`);
      }
    });
  }

  private st(sql: string): StatementSync {
    let s = this.stmts.get(sql);
    if (!s) this.stmts.set(sql, (s = this.sqlite.prepare(sql)));
    return s;
  }
  close(): void {
    this.sqlite.close();
  }

  private transaction(fn: () => void): void {
    this.sqlite.exec("BEGIN IMMEDIATE");
    try {
      fn();
      this.sqlite.exec("COMMIT");
    } catch (e) {
      this.sqlite.exec("ROLLBACK");
      throw e;
    }
  }

  // ---- devices
  getDevice(sn: string): DeviceRow | undefined {
    return this.st("SELECT * FROM devices WHERE sn = ?").get(sn) as unknown as DeviceRow | undefined;
  }
  allDevices(): DeviceRow[] {
    return this.st("SELECT * FROM devices ORDER BY sn").all() as unknown as DeviceRow[];
  }
  countDevices(): number {
    return (this.st("SELECT COUNT(*) AS n FROM devices").get() as { n: number }).n;
  }
  insertDevice(sn: string, now: number): void {
    this.createDevice(sn, "", true, now);
  }
  createDevice(sn: string, alias = "", enabled = true, now = Date.now()): DeviceRow | undefined {
    return this.st(`INSERT INTO devices(sn, alias, enabled, first_seen, last_seen) VALUES(?,?,?,?,?)
      ON CONFLICT(sn) DO NOTHING RETURNING *`).get(sn, alias, Number(enabled), now, now) as unknown as DeviceRow | undefined;
  }
  updateDeviceMeta(sn: string, { alias, enabled }: { alias?: string; enabled?: boolean }): void {
    this.st(`UPDATE devices SET alias = COALESCE(?, alias), enabled = COALESCE(?, enabled),
      online = CASE WHEN ? = 0 THEN 0 ELSE online END WHERE sn = ?`).run(
      alias ?? null, enabled === undefined ? null : Number(enabled), enabled === false ? 0 : null, sn,
    );
  }
  deleteDevice(sn: string, { purgeLogs = false } = {}): void {
    this.transaction(() => {
      this.st("DELETE FROM conflicts WHERE sn = ?").run(sn);
      this.st("DELETE FROM queue WHERE sn = ?").run(sn);
      // 当前版本把围栏和档案存于设备基线，兼容仍有独立关联表的数据库。
      for (const table of ["fences", "profiles", "offline_queue"]) {
        if (this.st("SELECT 1 FROM sqlite_schema WHERE type = 'table' AND name = ?").get(table)) {
          this.st(`DELETE FROM ${table} WHERE sn = ?`).run(sn);
        }
      }
      if (purgeLogs) {
        this.st("DELETE FROM events WHERE sn = ?").run(sn);
        this.st("DELETE FROM mqtt_log WHERE sn = ?").run(sn);
      }
      this.st("DELETE FROM devices WHERE sn = ?").run(sn);
    });
  }
  /** 局部更新设备行；只允许白名单列。 */
  updateDevice(sn: string, patch: Partial<Omit<DeviceRow, "sn" | "first_seen">>): void {
    const cols = Object.keys(patch) as Array<keyof typeof patch>;
    if (!cols.length) return;
    const ok = new Set(["last_seen", "online", "fw", "set_ver", "profile_rev", "fix", "alarm", "lat", "lon", "gga", "telemetry_json", "health_json", "next_id", "sync_state", "sync_note", "last_sync_at", "baseline_json"]);
    for (const c of cols) if (!ok.has(c)) throw new Error(`非法列 ${c}`);
    const sql = `UPDATE devices SET ${cols.map((c) => `${c} = ?`).join(", ")} WHERE sn = ?`;
    this.st(sql).run(...(cols.map((c) => patch[c] ?? null) as Array<string | number | null>), sn);
  }

  getDiscoveryMode(): DiscoveryMode {
    return this.st("SELECT value FROM kv_settings WHERE key = 'discovery_mode'").get()?.value === "allowlist" ? "allowlist" : "auto";
  }
  setDiscoveryMode(mode: DiscoveryMode): void {
    this.st("INSERT INTO kv_settings(key, value) VALUES('discovery_mode', ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value").run(mode);
  }
  listCustomSubscriptions(): CustomSubscription[] {
    return this.st("SELECT * FROM custom_subscriptions ORDER BY topic").all() as unknown as CustomSubscription[];
  }
  addCustomSubscription(topic: string, qos: 0 | 1, now: number): boolean {
    return this.st("INSERT INTO custom_subscriptions(topic, qos, created_at) VALUES(?,?,?) ON CONFLICT(topic) DO NOTHING").run(topic, qos, now).changes !== 0;
  }
  removeCustomSubscription(topic: string): boolean {
    return this.st("DELETE FROM custom_subscriptions WHERE topic = ?").run(topic).changes !== 0;
  }

  // ---- events
  addEvent(ts: number, sn: string | null, kind: string, data: unknown): EventRow {
    const json = JSON.stringify(data);
    const r = this.st("INSERT INTO events(ts, sn, kind, data) VALUES(?,?,?,?)").run(ts, sn, kind, json);
    if (++this.eventInserts % 200 === 0) this.st("DELETE FROM events WHERE id <= (SELECT MAX(id) FROM events) - ?").run(this.keep.events);
    return { id: Number(r.lastInsertRowid), ts, sn, kind, data: json };
  }
  listEvents(f: { sn?: string; kind?: string; limit?: number; before?: number }): EventRow[] {
    const w: string[] = [];
    const p: Array<string | number> = [];
    if (f.sn) (w.push("sn = ?"), p.push(f.sn));
    if (f.kind) (w.push("kind = ?"), p.push(f.kind));
    if (f.before) (w.push("id < ?"), p.push(f.before));
    const limit = Math.min(Math.max(f.limit ?? 100, 1), 1000);
    return this.st(`SELECT * FROM events ${w.length ? "WHERE " + w.join(" AND ") : ""} ORDER BY id DESC LIMIT ${limit}`).all(...p) as unknown as EventRow[];
  }

  // ---- mqtt log
  addLog(r: Omit<MqttLogRow, "id">): MqttLogRow {
    const x = this.st("INSERT INTO mqtt_log(ts, sn, dir, topic, qos, op, msg_id, code, bytes, payload, note) VALUES(?,?,?,?,?,?,?,?,?,?,?)").run(r.ts, r.sn, r.dir, r.topic, r.qos, r.op, r.msg_id, r.code, r.bytes, r.payload, r.note);
    if (++this.logInserts % 500 === 0) this.st("DELETE FROM mqtt_log WHERE id <= (SELECT MAX(id) FROM mqtt_log) - ?").run(this.keep.mqttLog);
    return { id: Number(x.lastInsertRowid), ...r };
  }
  queryLog(f: LogFilter, hardLimit = 1000): MqttLogRow[] {
    const w: string[] = [];
    const p: Array<string | number> = [];
    if (f.sn) (w.push("sn = ?"), p.push(f.sn));
    if (f.dir) (w.push("dir = ?"), p.push(f.dir));
    if (f.op) (w.push("op = ?"), p.push(f.op));
    if (f.code !== undefined) (w.push("code = ?"), p.push(f.code));
    if (f.topic) (w.push("topic LIKE ? ESCAPE '\\'"), p.push(`%${f.topic.replace(/[\\%_]/g, "\\$&")}%`));
    if (f.q) (w.push("(payload LIKE ? ESCAPE '\\' OR note LIKE ? ESCAPE '\\')"), p.push(`%${f.q.replace(/[\\%_]/g, "\\$&")}%`, `%${f.q.replace(/[\\%_]/g, "\\$&")}%`));
    if (f.from !== undefined) (w.push("ts >= ?"), p.push(f.from));
    if (f.to !== undefined) (w.push("ts <= ?"), p.push(f.to));
    if (f.before) (w.push("id < ?"), p.push(f.before));
    const limit = Math.min(Math.max(f.limit ?? 200, 1), hardLimit);
    return this.st(`SELECT * FROM mqtt_log ${w.length ? "WHERE " + w.join(" AND ") : ""} ORDER BY id DESC LIMIT ${limit}`).all(...p) as unknown as MqttLogRow[];
  }

  // ---- queue
  saveQueueItem(qid: number, sn: string, item: unknown): void {
    this.st("INSERT INTO queue(qid, sn, item) VALUES(?,?,?) ON CONFLICT(qid) DO UPDATE SET item = excluded.item").run(qid, sn, JSON.stringify(item));
  }
  loadQueue(): unknown[] {
    const out: unknown[] = [];
    for (const r of this.st("SELECT item FROM queue ORDER BY qid").all() as Array<{ item: string }>) {
      try {
        out.push(JSON.parse(r.item));
      } catch {
        // 忽略损坏的持久化队列条目，避免阻断服务启动。
      }
    }
    return out;
  }
  pruneQueue(keepQids: number[]): void {
    const keep = new Set(keepQids);
    for (const r of this.st("SELECT qid FROM queue").all() as Array<{ qid: number }>) if (!keep.has(r.qid)) this.st("DELETE FROM queue WHERE qid = ?").run(r.qid);
  }

  // ---- conflicts
  addConflict(sn: string, ts: number, kind: string, slot: number | null, data: unknown): ConflictRow {
    const json = JSON.stringify(data);
    const r = this.st("INSERT INTO conflicts(sn, ts, kind, slot, data) VALUES(?,?,?,?,?)").run(sn, ts, kind, slot, json);
    return { id: Number(r.lastInsertRowid), sn, ts, kind, slot, status: "open", data: json };
  }
  getConflict(id: number): ConflictRow | undefined {
    return this.st("SELECT * FROM conflicts WHERE id = ?").get(id) as unknown as ConflictRow | undefined;
  }
  listConflicts(sn?: string, status?: string): ConflictRow[] {
    const w: string[] = [];
    const p: string[] = [];
    if (sn) (w.push("sn = ?"), p.push(sn));
    if (status) (w.push("status = ?"), p.push(status));
    return this.st(`SELECT * FROM conflicts ${w.length ? "WHERE " + w.join(" AND ") : ""} ORDER BY id DESC LIMIT 500`).all(...p) as unknown as ConflictRow[];
  }
  setConflictStatus(id: number, status: string): void {
    this.st("UPDATE conflicts SET status = ? WHERE id = ?").run(status, id);
  }
  dismissConflicts(sn: string): void {
    this.st("UPDATE conflicts SET status = 'dismissed' WHERE sn = ? AND status = 'open'").run(sn);
  }
  countOpenConflicts(sn: string): number {
    return (this.st("SELECT COUNT(*) AS n FROM conflicts WHERE sn = ? AND status = 'open'").get(sn) as { n: number }).n;
  }
}
