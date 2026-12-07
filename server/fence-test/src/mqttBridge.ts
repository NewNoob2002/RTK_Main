// MQTT 客户端封装（server-sim）：连接、订阅平台主题集、发布、断线重连。URL 凭证不入日志。
import mqtt, { type MqttClient } from "mqtt";
import { SERVER_SUBS } from "../protocol/topics.js";
import type { Publisher } from "../protocol/session.js";
import { redactUrl } from "./redact.js";
import type { Logger } from "./log.js";
import type { MqttTlsOptions } from "./mqttTls.js";

export interface BridgeOptions {
  url: string;
  username?: string;
  password?: string;
  clientId: string;
  tls?: MqttTlsOptions;
  log: Logger;
  onMessage: (topic: string, payload: Buffer, qos: 0 | 1 | 2, retain: boolean) => void;
  onState: (connected: boolean) => void;
}

export class MqttBridge implements Publisher {
  private client?: MqttClient;
  connected = false;
  constructor(private readonly o: BridgeOptions) {}

  start(): void {
    const c = mqtt.connect(this.o.url, {
      clientId: this.o.clientId,
      username: this.o.username,
      password: this.o.password,
      clean: true,
      reconnectPeriod: 2000,
      connectTimeout: 10_000,
      keepalive: 30,
      ...(this.o.tls ?? {}),
    });
    this.client = c;
    c.on("connect", () => {
      this.connected = true;
      this.o.log.info(`MQTT 已连接 ${redactUrl(this.o.url)}`);
      c.subscribe(
        Object.fromEntries(SERVER_SUBS.map((s) => [s.topic, { qos: s.qos }])),
        (err) => {
          if (err) this.o.log.error("MQTT 订阅失败", err);
        },
      );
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

  publish(topic: string, payload: string, qos: 0 | 1): void {
    if (!this.client || !this.connected) return; // 无连接：会话层靠超时/离线处理
    this.client.publish(topic, payload, { qos }, (err) => {
      if (err) this.o.log.warn(`MQTT 发布失败 ${topic}：${err.message}`);
    });
  }

  async stop(): Promise<void> {
    const c = this.client;
    if (!c) return;
    await new Promise<void>((r) => c.end(false, {}, () => r()));
  }
}
