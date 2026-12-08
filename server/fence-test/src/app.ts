// 组装 fence-svc：库、认证、设备传输、设备管理器、HTTP、WebSocket。供 main.ts 与集成测试共用。
import type { Server } from "node:http";
import type { AddressInfo } from "node:net";
import { Schemas } from "../protocol/schemas.js";
import { Auth } from "./auth.js";
import type { Config } from "./config.js";
import { secretsOf } from "./config.js";
import { Db } from "./db.js";
import { createHttp } from "./http.js";
import { Logger } from "./log.js";
import { DeviceManager } from "./manager.js";
import { MqttBridge } from "./mqttBridge.js";
import { mqttTlsOptions } from "./mqttTls.js";
import { TbTransport } from "./tbTransport.js";
import type { Transport, TransportCallbacks } from "./transport.js";
import { WsHub } from "./ws.js";

export interface App {
  cfg: Config;
  server: Server;
  port: number;
  db: Db;
  manager: DeviceManager;
  bridge: Transport;
  auth: Auth;
  hub: WsHub;
  close(): Promise<void>;
}

export async function startApp(cfg: Config, opts: { log?: Logger; schemas?: Schemas } = {}): Promise<App> {
  const secrets = secretsOf(cfg);
  const log = opts.log ?? new Logger(cfg.logLevel, secrets);
  if (opts.log) opts.log.setSecrets(secrets);
  if (cfg.adminPassword === "admin") log.warn("管理员口令仍为默认值 admin，部署前请在 .env 设置 ADMIN_PASSWORD");
  // 先校验并加载 TLS 证书，失败时在打开 SQLite 前立即退出，避免泄漏数据库连接。
  const tls = cfg.tb ? undefined : mqttTlsOptions(cfg);
  const schemas = opts.schemas ?? new Schemas();
  const db = new Db(cfg.dbPath, { mqttLog: cfg.mqttLogKeep, events: cfg.eventKeep });
  const auth = new Auth(cfg);
  let hubRef: WsHub | undefined;
  const emit = (m: Record<string, unknown>): void => hubRef?.broadcast(m);
  const manager = new DeviceManager(db, cfg, log, schemas, emit, secrets);
  const callbacks: TransportCallbacks = {
    log,
    onMessage: (t, p, q, r) => manager.handleMessage(t, p, q, r),
    onState: (up) => {
      manager.brokerState(up);
      emit({ t: "broker", connected: up });
    },
  };
  const bridge = cfg.tb
    ? new TbTransport(cfg.tb, callbacks)
    : new MqttBridge({ ...callbacks, url: cfg.mqttUrl, username: cfg.mqttUsername, password: cfg.mqttPassword, clientId: cfg.mqttClientId, tls });
  manager.setPublisher(bridge);
  manager.start();
  const server = createHttp({ cfg, auth, manager, db, log, secrets, mqttConnected: () => bridge.connected });
  hubRef = new WsHub(server, auth, cfg);
  await new Promise<void>((resolve, reject) => {
    server.once("error", reject);
    server.listen(cfg.port, cfg.host, () => resolve());
  });
  bridge.start();
  const port = (server.address() as AddressInfo).port;
  const backend = cfg.tb ? "ThingsBoard" : `MQTT ${cfg.mqttUrl.replace(/\/\/[^@/]*@/, "//***@")}`;
  log.info(`fence-svc 监听 ${cfg.host}:${port}，${backend}`);
  return {
    cfg,
    server,
    port,
    db,
    manager,
    bridge,
    auth,
    hub: hubRef,
    async close() {
      manager.stop();
      hubRef?.close();
      await bridge.stop();
      server.closeAllConnections();
      await new Promise<void>((r) => server.close(() => r()));
      db.close();
    },
  };
}
