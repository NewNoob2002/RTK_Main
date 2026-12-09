// MQTT 客户端封装（server-sim）：连接、订阅平台主题集、发布、断线重连。URL 凭证不入日志。
import mqtt, { type MqttClient } from "mqtt";
import { redactUrl } from "./redact.js";
import type { MqttTlsOptions } from "./mqttTls.js";
import type { Subscription, Transport, TransportCallbacks } from "./transport.js";

export interface BridgeOptions extends TransportCallbacks {
  url: string;
  username?: string;
  password?: string;
  clientId: string;
  tls?: MqttTlsOptions;
}

export class MqttBridge implements Transport {
  private client?: MqttClient;
  private readonly desired = new Map<string, 0 | 1>();
  connected = false;
  constructor(private readonly o: BridgeOptions) {}

  start(): void {
    const c = mqtt.connect(this.o.url, {
      clientId: this.o.clientId,
      username: this.o.username,
      password: this.o.password,
      clean: true,
      resubscribe: false,
      reconnectPeriod: 2000,
      connectTimeout: 10_000,
      keepalive: 30,
      ...(this.o.tls ?? {}),
    });
    this.client = c;
    c.on("connect", () => {
      this.connected = true;
      this.o.log.info(`MQTT 已连接 ${redactUrl(this.o.url)}`);
      this.applySubscriptions([...this.desired].map(([topic, qos]) => ({ topic, qos })));
      this.o.onState(true);
    });
    c.on("close", () => {
      if (this.connected) this.o.log.warn("MQTT 连接断开");
      this.connected = false;
      this.o.onState(false);
    });
    c.on("error", (e) => this.o.log.warn(`MQTT 错误：${e.message}`));
    c.on("message", (topic, payload, pkt) => this.o.onMessage(topic, payload, pkt.qos, pkt.retain));
  }

  subscribe(topics: Subscription[]): void {
    for (const { topic, qos } of topics) this.desired.set(topic, qos);
    this.applySubscriptions(topics);
  }

  private applySubscriptions(topics: Subscription[]): void {
    const c = this.client;
    if (!c || !this.connected) return;
    for (const qos of [0, 1] as const) {
      const filters = topics.filter((s) => s.qos === qos).map((s) => s.topic);
      if (!filters.length) continue;
      c.subscribe(filters, { qos }, (err, granted) => {
        if (err) this.o.log.error("MQTT 订阅失败", err);
        else for (const entry of granted ?? []) {
          if (entry.qos === 128) this.o.log.warn(`Broker 拒绝订阅 ${entry.topic}`);
        }
      });
    }
  }

  unsubscribe(topics: string[]): void {
    for (const topic of topics) this.desired.delete(topic);
    if (!this.connected || !topics.length) return;
    this.client?.unsubscribe(topics, (err) => {
      if (err) this.o.log.error("MQTT 取消订阅失败", err);
    });
  }

  publish(topic: string, payload: string, qos: 0 | 1, retain = false): void {
    // QoS 1 保留清理可在掉线期间排队，普通 RPC 由会话层处理超时。
    if (!this.client || (!this.connected && !retain)) return;
    this.client.publish(topic, payload, { qos, retain }, (err) => {
      if (err) this.o.log.warn(`MQTT 发布失败 ${topic}：${err.message}`);
    });
  }

  async stop(): Promise<void> {
    const c = this.client;
    if (!c) return;
    await new Promise<void>((r) => c.end(!this.connected, {}, () => r()));
  }
}
