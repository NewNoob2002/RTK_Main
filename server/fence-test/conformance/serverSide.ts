// 以“服务器”身份连接 broker：DeviceSession + FenceClient + 事件/在线消息收集 + 原始请求注入。
import mqtt, { type MqttClient } from "mqtt";
import { FenceClient } from "../protocol/client.js";
import { DeviceSession, type TraceEntry } from "../protocol/session.js";
import { Schemas } from "../protocol/schemas.js";
import { parseObject } from "../protocol/envelope.js";
import { topics } from "../protocol/topics.js";
import { mqttTlsOptions } from "../src/mqttTls.js";

export interface ServerSideTls {
  caFile?: string;
  certFile?: string;
  keyFile?: string;
  servername?: string;
  rejectUnauthorized?: boolean;
}

export interface Captured {
  at: number;
  topic: string;
  text: string;
  json?: any;
}

export class ServerSide {
  client!: MqttClient;
  session!: DeviceSession;
  fence!: FenceClient;
  readonly events: Captured[] = [];
  readonly online: Captured[] = [];
  readonly trace: TraceEntry[] = [];
  telemetry?: Captured & { qos: number; retain: boolean };
  private readonly rawWaiters = new Map<number, (c: Captured) => void>();

  constructor(
    readonly url: string,
    readonly sn: string,
    readonly schemas: Schemas,
    private readonly creds: { username?: string; password?: string; tls?: ServerSideTls } = {},
    private readonly respTimeoutMs = 10_000,
  ) {}

  async start(): Promise<void> {
    const { tls, ...auth } = this.creds;
    const tlsOpts = tls
      ? mqttTlsOptions({
          mqttUrl: this.url,
          mqttCaFile: tls.caFile,
          mqttCertFile: tls.certFile,
          mqttKeyFile: tls.keyFile,
          mqttServername: tls.servername,
          mqttRejectUnauthorized: tls.rejectUnauthorized ?? true,
        })
      : undefined;
    this.client = mqtt.connect(this.url, { clientId: `conformance-${Math.random().toString(16).slice(2, 10)}`, clean: true, reconnectPeriod: 0, connectTimeout: 8000, ...auth, ...(tlsOpts ?? {}) });
    this.session = new DeviceSession({
      sn: this.sn,
      schemas: this.schemas,
      respTimeoutMs: this.respTimeoutMs,
      // 每次运行从随机 id 起步，避免命中被测设备持久化的幂等缓存（真实服务器的 id 按 SN 持久单调）
      idStore: { load: () => Math.floor(Math.random() * 0xfff00000) + 1, save: () => undefined },
      publisher: { publish: (t, p, q) => this.client.publish(t, p, { qos: q }) },
      trace: (e) => this.trace.push(e),
    });
    this.fence = new FenceClient(this.session);
    this.client.on("message", (t, payload, packet) => {
      const text = payload.toString("utf8");
      let json: any;
      try {
        json = JSON.parse(text);
      } catch {
        json = undefined;
      }
      const cap: Captured = { at: Date.now(), topic: t, text, json };
      if (t === topics.resp(this.sn)) {
        const rid = typeof json?.id === "number" ? (json.id as number) : undefined;
        const w = rid !== undefined ? this.rawWaiters.get(rid) : undefined;
        if (w) {
          this.rawWaiters.delete(rid!);
          w(cap);
        } else this.session.handleResponse(payload);
      } else if (t === topics.telemetry(this.sn)) {
        this.telemetry = { ...cap, json: parseObject(payload).payload, qos: packet.qos, retain: packet.retain };
      } else if (t === topics.evt(this.sn)) this.events.push(cap);
      else if (t === topics.online(this.sn)) {
        this.online.push(cap);
        if (typeof json?.online === "boolean") this.session.setOnline(json.online);
      }
    });
    await new Promise<void>((res, rej) => {
      this.client.once("connect", () => res());
      this.client.once("error", rej);
    });
    await new Promise<void>((res, rej) =>
      this.client.subscribe({
        [topics.resp(this.sn)]: { qos: 1 },
        [topics.evt(this.sn)]: { qos: 1 },
        [topics.online(this.sn)]: { qos: 1 },
        [topics.telemetry(this.sn)]: { qos: 1 },
      }, (e) => (e ? rej(e) : res())),
    );
    // 保留的 online 消息在订阅后立即到达
    await new Promise((r) => setTimeout(r, 300));
    const last = this.online.at(-1)?.json?.online;
    this.session.setOnline(last !== false);
  }

  /** 发送任意原始请求载荷并等待该 id 的应答（用于构造非法请求）。 */
  async raw(payload: string, id: number, timeoutMs = 4000): Promise<Captured> {
    const p = new Promise<Captured>((res, rej) => {
      this.rawWaiters.set(id, res);
      setTimeout(() => {
        if (this.rawWaiters.delete(id)) rej(new Error(`原始请求 id=${id} ${timeoutMs} ms 内无应答`));
      }, timeoutMs);
    });
    this.client.publish(topics.req(this.sn), payload, { qos: 1 });
    return p;
  }
  /** 发送原始请求但不期待应答（例如不可提取 id → 应丢弃）。 */
  sendNoReply(payload: string): void {
    this.client.publish(topics.req(this.sn), payload, { qos: 1 });
  }

  async waitEvent(pred: (j: any) => boolean, ms = 5000, from = 0): Promise<any> {
    const t0 = Date.now();
    for (;;) {
      const hit = this.events.slice(from).find((e) => e.json && pred(e.json));
      if (hit) return hit.json;
      if (Date.now() - t0 > ms) return undefined;
      await new Promise((r) => setTimeout(r, 25));
    }
  }

  async waitOnline(want: boolean, ms = 10_000, from = 0): Promise<Captured | undefined> {
    const t0 = Date.now();
    for (;;) {
      const hit = this.online.slice(from).find((e) => e.json?.online === want);
      if (hit) return hit;
      if (Date.now() - t0 > ms) return undefined;
      await new Promise((r) => setTimeout(r, 25));
    }
  }

  async waitTelemetry(ms = 12_000): Promise<ServerSide["telemetry"]> {
    const deadline = Date.now() + ms;
    while (!this.telemetry && Date.now() < deadline) await new Promise((r) => setTimeout(r, 25));
    return this.telemetry;
  }

  async stop(): Promise<void> {
    this.session?.dispose();
    await new Promise<void>((r) => this.client?.end(true, {}, () => r()));
  }
}
