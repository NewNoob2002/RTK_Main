// ThingsBoard REST RPC + WebSocket 最新值订阅，复用 S0 会话的超时和在线状态处理。
import WebSocket from "ws";
import { PROTO } from "../protocol/codes.js";
import type { Request } from "../protocol/envelope.js";
import { isObject } from "../protocol/json.js";
import { parseP2Topic, SN_RE, topics } from "../protocol/topics.js";
import { TB_DEVICE_ID, type TbConfig } from "./config.js";
import type { Transport, TransportCallbacks } from "./transport.js";

const IO_TIMEOUT_MS = 10_000;
const RECONNECT_MS = 2_000;
const HEARTBEAT_MS = 30_000;
const NUMERIC_KEYS = ["fence_set_ver", "profile_rev", "net_rtk"];
const TELEMETRY_KEYS = ["gga", "warn_status", ...NUMERIC_KEYS];
// active 只在设备不活跃超时（默认 10 分钟）后才变 false；MQTT 断开会立即刷新 lastDisconnectTime，
// 两者结合才能及时进入离线队列（TB 4.4.1 实测：断线 30 s 后 active 仍为 true）。
const STATE_KEYS = ["active", "lastConnectTime", "lastDisconnectTime"];

interface Point { ts: number; value: unknown }

function points(raw: unknown): Point[] {
  if (!Array.isArray(raw)) return [];
  return raw.flatMap((row: unknown) => {
    if (!Array.isArray(row) || row.length < 2 || !Number.isSafeInteger(row[0]) || row[0] <= 0 || row[1] == null) return [];
    return [{ ts: row[0] as number, value: row[1] }];
  });
}

function latest(raw: unknown): Point | undefined {
  return points(raw).sort((a, b) => b.ts - a.ts)[0];
}

export class TbTransport implements Transport {
  connected = false;
  private run?: AbortController;
  private socket?: WebSocket;
  private socketSignal?: AbortSignal;
  private reconnect?: NodeJS.Timeout;
  private token?: Promise<string>;
  private devices: ReadonlyMap<string, string>;
  private readonly lastEvents = new Map<string, { ts: number; payloads: Set<string> }>();
  // 启动时刻（TB 服务器毫秒）。TB 订阅首帧会推送历史最新 evt，早于启动的事件只作基线，不再上报。
  private since = 0;

  constructor(private readonly cfg: TbConfig, private readonly o: TransportCallbacks) {
    this.devices = cfg.devices;
  }

  start(): void {
    if (this.run) return;
    this.run = new AbortController();
    this.since = Date.now();
    void this.connect(this.run.signal);
  }

  async stop(): Promise<void> {
    this.run?.abort();
    this.run = undefined;
    this.token = undefined;
    this.connected = false;
    clearTimeout(this.reconnect);
    if (this.socket) {
      const ws = this.socket;
      this.socket = undefined;
      await new Promise<void>((resolve) => {
        ws.once("close", resolve);
        ws.terminate();
      });
    }
  }

  private setConnected(up: boolean): void {
    if (up === this.connected) return;
    this.connected = up;
    this.o.onState(up);
  }

  private fetch(path: string, signal: AbortSignal, init: RequestInit = {}): Promise<Response> {
    // 防止重定向将租户凭证或自定义鉴权头送到其他地址。
    return fetch(this.cfg.url + path, { ...init, redirect: "error", signal });
  }

  private async login(signal: AbortSignal): Promise<string> {
    const r = await this.fetch("/api/auth/login", AbortSignal.any([signal, AbortSignal.timeout(IO_TIMEOUT_MS)]), {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ username: this.cfg.username, password: this.cfg.password }),
    });
    if (!r.ok) {
      await r.body?.cancel();
      this.o.log.warn(`ThingsBoard 登录失败（HTTP ${r.status}）`);
      throw new Error("ThingsBoard 登录失败");
    }
    const body: unknown = await r.json();
    if (!isObject(body) || typeof body.token !== "string" || !body.token) throw new Error("ThingsBoard 登录应答缺少 JWT");
    return body.token;
  }

  private jwt(): Promise<string> {
    if (!this.token) {
      const token = this.login(this.run!.signal);
      this.token = token;
      void token.catch(() => { if (this.token === token) this.token = undefined; });
    }
    return this.token;
  }

  private async authorized(path: string, signal: AbortSignal, body?: unknown): Promise<Response> {
    // stop() 可能落在分页拉取间隙，此时 this.run 已清空。
    signal.throwIfAborted();
    const send = async (pending: Promise<string>): Promise<Response> => {
      const token = await pending;
      signal.throwIfAborted();
      return this.fetch(path, signal, {
        method: body === undefined ? "GET" : "POST",
        headers: { "X-Authorization": `Bearer ${token}`, ...(body === undefined ? {} : { "Content-Type": "application/json" }) },
        body: body === undefined ? undefined : JSON.stringify(body),
      });
    };
    const token = this.jwt();
    const r = await send(token);
    if (r.status !== 401 || signal.aborted) return r;
    await r.body?.cancel();
    signal.throwIfAborted();
    // 401 在设备收到 RPC 前返回，可以用同一信封重新认证后再发送。
    if (this.token === token) this.token = undefined;
    return send(this.jwt());
  }

  private async discover(signal: AbortSignal): Promise<ReadonlyMap<string, string>> {
    const devices = new Map<string, string>();
    for (let page = 0; ; page++) {
      const r = await this.authorized(`/api/tenant/devices?pageSize=100&page=${page}`, AbortSignal.any([signal, AbortSignal.timeout(IO_TIMEOUT_MS)]));
      if (!r.ok) {
        await r.body?.cancel();
        this.o.log.warn(`ThingsBoard 读取设备列表失败（HTTP ${r.status}）`);
        throw new Error("ThingsBoard 读取设备列表失败");
      }
      const result: unknown = await r.json();
      if (!isObject(result) || !Array.isArray(result.data)) throw new Error("ThingsBoard 设备列表格式错误");
      for (const d of result.data) {
        if (isObject(d) && typeof d.name === "string" && SN_RE.test(d.name) && isObject(d.id) &&
            typeof d.id.id === "string" && TB_DEVICE_ID.test(d.id.id)) devices.set(d.name, d.id.id);
      }
      if (result.hasNext !== true) return devices;
    }
  }

  private retry(signal: AbortSignal): void {
    if (!signal.aborted) this.reconnect = setTimeout(() => void this.connect(signal), RECONNECT_MS);
  }

  private async connect(signal: AbortSignal): Promise<void> {
    if (signal.aborted) return;
    try {
      const devices = this.cfg.devices.size ? this.cfg.devices : await this.discover(signal);
      if (signal.aborted) return;
      const token = await this.jwt();
      if (signal.aborted) return;
      this.devices = devices;
      const url = new URL(this.cfg.url + "/api/ws");
      url.protocol = url.protocol === "https:" ? "wss:" : "ws:";
      const ws = new WebSocket(url, { handshakeTimeout: IO_TIMEOUT_MS, maxPayload: 1024 * 1024 });
      this.socket = ws;
      this.subscribeTelemetry(ws, token, signal);
    } catch {
      if (signal.aborted) return;
      this.token = undefined;
      this.o.log.warn("ThingsBoard 建立连接失败");
      this.retry(signal);
    }
  }

  private subscribeTelemetry(ws: WebSocket, token: string, signal: AbortSignal): void {
    const closed = new AbortController();
    this.socketSignal = AbortSignal.any([signal, closed.signal]);
    const subs = new Map<number, { sn: string; active: boolean; online?: boolean; latest: Map<string, Point> }>();
    const cmds = [...this.devices].flatMap(([sn, entityId], index) => {
      const entity = { entityType: "DEVICE", entityId };
      const activeId = index * 2 + 1;
      const telemetryId = activeId + 1;
      subs.set(activeId, { sn, active: true, latest: new Map() });
      subs.set(telemetryId, { sn, active: false, latest: new Map() });
      return [
        { ...entity, cmdId: activeId, type: "ATTRIBUTES", scope: "SERVER_SCOPE", keys: STATE_KEYS.join(",") },
        { ...entity, cmdId: telemetryId, type: "TIMESERIES", scope: "LATEST_TELEMETRY", keys: ["evt", ...TELEMETRY_KEYS].join(",") },
      ];
    });
    const ready = setTimeout(() => ws.terminate(), IO_TIMEOUT_MS);
    let beat: NodeJS.Timeout | undefined;
    ws.on("open", () => {
      if (signal.aborted) return;
      ws.send(JSON.stringify({ authCmd: { cmdId: 0, token }, cmds }), (err) => {
        if (err) ws.terminate();
      });
      if (!cmds.length) {
        clearTimeout(ready);
        this.setConnected(true);
      }
      let alive = true;
      ws.on("pong", () => { alive = true; });
      beat = setInterval(() => {
        if (!alive) return ws.terminate();
        alive = false;
        ws.ping();
      }, HEARTBEAT_MS);
    });
    ws.on("error", () => this.o.log.warn("ThingsBoard WebSocket 错误"));
    ws.on("close", () => {
      closed.abort();
      clearTimeout(ready);
      clearInterval(beat);
      if (this.socket !== ws || signal.aborted) return;
      this.socket = undefined;
      this.token = undefined;
      this.setConnected(false);
      this.retry(signal);
    });
    ws.on("message", (raw) => {
      if (this.socket !== ws || signal.aborted) return;
      let update: unknown;
      try { update = JSON.parse(raw.toString()); } catch { return; }
      if (!isObject(update) || typeof update.subscriptionId !== "number") return;
      const sub = subs.get(update.subscriptionId);
      if (!sub) return;
      if (update.errorCode !== 0) {
        this.o.log.warn(`ThingsBoard 订阅失败（命令 ${update.subscriptionId}）`);
        return;
      }
      clearTimeout(ready);
      this.setConnected(true);
      if (!isObject(update.data)) return;
      if (sub.active) {
        const online = this.online(sub.latest, update.data);
        if (online === undefined || online === sub.online) return;
        sub.online = online;
        this.emit(topics.online(sub.sn), JSON.stringify({ online }), true);
      } else {
        this.telemetry(sub.sn, sub.latest, update.data);
      }
    });
  }

  // 合并服务端属性增量，返回在线状态；active 未知时返回 undefined。
  private online(cache: Map<string, Point>, data: Record<string, unknown>): boolean | undefined {
    for (const key of STATE_KEYS) {
      const p = latest(data[key]);
      if (p && p.ts >= (cache.get(key)?.ts ?? 0)) cache.set(key, p);
    }
    const active = cache.get("active")?.value;
    if (active !== true && active !== false && active !== "true" && active !== "false") return undefined;
    if (active === false || active === "false") return false;
    const up = Number(cache.get("lastConnectTime")?.value ?? 0);
    const down = Number(cache.get("lastDisconnectTime")?.value ?? 0);
    return !(Number.isFinite(up) && Number.isFinite(down) && down > up);
  }

  private emit(topic: string, payload: string, retain = false): void {
    this.o.onMessage(topic, Buffer.from(payload), topic === topics.legacyTelemetry ? 0 : 1, retain);
  }

  private telemetry(sn: string, cache: Map<string, Point>, data: Record<string, unknown>): void {
    for (const { ts, value } of points(data.evt).sort((a, b) => a.ts - b.ts)) {
      if (typeof value !== "string" && !isObject(value)) continue;
      const payload = typeof value === "string" ? value : JSON.stringify(value);
      let last = this.lastEvents.get(sn);
      if (!last && ts < this.since) continue;
      if (last && ts < last.ts) continue;
      if (!last || ts > last.ts) {
        last = { ts, payloads: new Set() };
        this.lastEvents.set(sn, last);
      }
      if (last.payloads.has(payload)) continue;
      last.payloads.add(payload);
      this.emit(topics.evt(sn), payload);
    }

    // TB 的增量帧可只包含变化的 key，合并最新值后再交给原遥测 Schema。
    let changed = false;
    for (const key of TELEMETRY_KEYS) {
      const p = latest(data[key]);
      if (!p || p.ts < (cache.get(key)?.ts ?? 0)) continue;
      cache.set(key, p);
      changed = true;
    }
    if (!changed || !cache.has("warn_status")) return;
    const out: Record<string, unknown> = { client_id: sn };
    for (const [key, { value }] of cache) {
      out[key] = NUMERIC_KEYS.includes(key) && typeof value === "string" && /^\d+$/.test(value) ? Number(value)
        : key === "warn_status" && typeof value === "number" ? String(value) : value;
    }
    this.emit(topics.legacyTelemetry, JSON.stringify(out));
  }

  publish(topic: string, payload: string): void {
    const p = parseP2Topic(topic);
    if (!this.connected || p?.kind !== "req") return;
    const id = this.devices.get(p.sn);
    if (!id) return;
    void this.rpc(p.sn, id, payload);
  }

  private async rpc(sn: string, id: string, payload: string): Promise<void> {
    // HTTP 等待要比 TB 侧 RPC 超时略长，否则临界时刻到达的设备应答会被本地中止丢弃。
    const signal = AbortSignal.any([this.socketSignal!, AbortSignal.timeout(PROTO.RESP_TIMEOUT_MS + 2_000)]);
    try {
      const env = JSON.parse(payload) as Request;
      const r = await this.authorized(`/api/rpc/twoway/${id}`, signal, {
        method: env.op,
        params: env,
        timeout: PROTO.RESP_TIMEOUT_MS,
      });
      if (r.status === 200) {
        const response = await r.text();
        if (!signal.aborted) this.emit(topics.resp(sn), response);
      } else {
        await r.body?.cancel();
        // 408/504 无法确认请求是否已执行，留给 S0 会话按同一 ID 重试。
        if (r.status !== 408 && r.status !== 504) this.o.log.warn(`ThingsBoard RPC 失败（HTTP ${r.status}）`);
      }
    } catch {
      if (!signal.aborted) this.o.log.warn("ThingsBoard RPC 请求失败");
    }
  }
}
