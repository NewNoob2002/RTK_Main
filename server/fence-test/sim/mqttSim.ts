// 把 SimDevice 接到真实 MQTT broker：订阅 p2/<SN>/req，向 resp/evt 发布，
// 在线状态用保留消息 + LWT（S0 §2）；结构化/兼容遥测（QoS0）。
import mqtt, { type MqttClient, type IClientOptions } from "mqtt";
import { topics } from "../protocol/topics.js";
import { SimDevice, type SimOptions, type Out } from "./device.js";

export interface MqttSimOptions {
  url: string;
  username?: string;
  password?: string;
  device: SimOptions;
  /** 周期遥测间隔（ms），0/缺省不发 */
  telemetryMs?: number;
  /** 重连间隔 */
  reconnectMs?: number;
  /** 首次上线时是否发 dev.boot */
  announceBoot?: boolean;
  log?: (msg: string) => void;
}

export class MqttSim {
  readonly device: SimDevice;
  private client: MqttClient | undefined;
  private telemetryTimer: NodeJS.Timeout | undefined;
  private booted = false;
  private stopped = false;
  private paused = false;
  connected = false;
  /** 已发布的载荷计数（测试辅助） */
  published = { resp: 0, evt: 0, telemetry: 0 };

  constructor(private readonly opts: MqttSimOptions) {
    this.device = new SimDevice(opts.device, (o) => this.publishOut(o));
  }

  get sn(): string {
    return this.opts.device.sn;
  }

  private log(m: string): void {
    this.opts.log?.(`[sim ${this.sn}] ${m}`);
  }

  private publishOut(o: Out): void {
    const c = this.client;
    if (!c || !this.connected) return; // 离线时设备事件丢失（QoS1 但无会话），符合“事件可丢失”
    c.publish(o.channel === "resp" ? topics.resp(this.sn) : topics.evt(this.sn), o.payload, { qos: 1, retain: false });
    this.published[o.channel]++;
  }

  /** 连接 broker；已连接则忽略。 */
  start(): Promise<void> {
    this.stopped = false;
    this.paused = false;
    return this.connect();
  }

  private connect(): Promise<void> {
    const sn = this.sn;
    const o: IClientOptions = {
      clientId: `sim-${sn}`,
      username: this.opts.username,
      password: this.opts.password,
      clean: true,
      keepalive: 60,
      reconnectPeriod: this.opts.reconnectMs ?? 1000,
      connectTimeout: 5000,
      will: { topic: topics.online(sn), payload: Buffer.from(JSON.stringify({ online: false })), qos: 1, retain: true },
    };
    const c = mqtt.connect(this.opts.url, o);
    this.client = c;
    return new Promise<void>((resolve, reject) => {
      let settled = false;
      c.on("connect", () => {
        this.connected = true;
        c.subscribe(topics.req(sn), { qos: 1 }, (err) => {
          if (err) {
            this.log(`订阅失败：${err.message}`);
            return;
          }
          c.publish(topics.online(sn), JSON.stringify({ online: true }), { qos: 1, retain: true });
          if (!this.booted && this.opts.announceBoot !== false) {
            this.booted = true;
            this.device.emitBoot();
          }
          this.startTelemetry();
          if (!settled) {
            settled = true;
            resolve();
          }
        });
      });
      c.on("message", (_t, payload) => {
        if (this.paused) return;
        this.device.receive(payload);
      });
      c.on("close", () => {
        if (this.connected) this.device.mqttDisconnected();
        this.connected = false;
        this.stopTelemetry();
      });
      c.on("error", (e) => {
        this.log(`MQTT 错误：${e.message}`);
        if (!settled && this.stopped) {
          settled = true;
          reject(e);
        }
      });
    });
  }

  private startTelemetry(): void {
    this.stopTelemetry();
    const ms = this.opts.telemetryMs ?? 0;
    if (ms <= 0) return;
    this.telemetryTimer = setInterval(() => this.publishTelemetry(), ms);
  }
  private stopTelemetry(): void {
    if (this.telemetryTimer) clearInterval(this.telemetryTimer);
    this.telemetryTimer = undefined;
  }
  publishTelemetry(): void {
    if (!this.client || !this.connected) return;
    const standard = this.device.usesStandardTelemetry;
    const topic = standard ? topics.telemetry(this.sn) : topics.legacyTelemetry;
    const payload = JSON.stringify(standard ? this.device.telemetry() : this.device.legacyTelemetry());
    if (Buffer.byteLength(payload) > this.device.limits.max_up_bytes) return;
    this.client.publish(topic, payload, { qos: 0, retain: false });
    this.published.telemetry++;
  }

  /** 离线：abnormal=true 直接切断 TCP（broker 触发 LWT）；否则先发布 online:false 再正常断开。 */
  async goOffline(abnormal = true): Promise<void> {
    const c = this.client;
    if (!c) return;
    this.paused = true;
    this.stopTelemetry();
    c.options.reconnectPeriod = 0;
    if (abnormal) {
      (c as unknown as { stream: { destroy(): void } }).stream.destroy();
      await new Promise((r) => setTimeout(r, 50));
      await new Promise<void>((r) => c.end(true, {}, () => r()));
    } else {
      await new Promise<void>((r) => c.publish(topics.online(this.sn), JSON.stringify({ online: false }), { qos: 1, retain: true }, () => r()));
      await new Promise<void>((r) => c.end(false, {}, () => r()));
    }
    this.connected = false;
    this.client = undefined;
  }

  async goOnline(): Promise<void> {
    if (this.client) return;
    this.paused = false;
    await this.connect();
  }

  async stop(): Promise<void> {
    this.stopped = true;
    this.stopTelemetry();
    const c = this.client;
    this.client = undefined;
    if (!c) return;
    if (this.connected) {
      await new Promise<void>((r) => c.publish(topics.online(this.sn), JSON.stringify({ online: false }), { qos: 1, retain: true }, () => r()));
    }
    await new Promise<void>((r) => c.end(false, {}, () => r()));
    this.connected = false;
  }
}
