// 集成测试夹具：进程内 aedes broker + fence-svc + 模拟器集合 + 带 Cookie 的 HTTP 客户端。
import { mkdtempSync, rmSync } from "node:fs";
import { createServer, type Server } from "node:net";
import { tmpdir } from "node:os";
import path from "node:path";
import { createBroker } from "aedes";
import { startApp, type App } from "../app.js";
import { loadConfig, type Config } from "../config.js";
import { Logger } from "../log.js";
import { SimFleet } from "../../sim/fleet.js";

export interface Broker {
  instance: ReturnType<typeof createBroker>;
  url: string;
  port: number;
  close(): Promise<void>;
}

export async function startBroker(): Promise<Broker> {
  const aedes = createBroker();
  const srv: Server = createServer(aedes.handle);
  await new Promise<void>((r) => srv.listen(0, "127.0.0.1", () => r()));
  const port = (srv.address() as { port: number }).port;
  return {
    instance: aedes,
    url: `mqtt://127.0.0.1:${port}`,
    port,
    close: () =>
      new Promise<void>((resolve) => {
        aedes.close(() => {
          srv.close(() => resolve());
          (srv as unknown as { closeAllConnections?: () => void }).closeAllConnections?.();
        });
      }),
  };
}

export async function until<T>(fn: () => T | undefined | false | Promise<T | undefined | false>, ms = 8000, what = "条件"): Promise<T> {
  const t0 = Date.now();
  for (;;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() - t0 > ms) throw new Error(`等待${what}超时（${ms} ms）`);
    await new Promise((r) => setTimeout(r, 25));
  }
}

export class Http {
  cookie = "";
  constructor(readonly base: string) {}
  async req(method: string, p: string, body?: unknown, headers: Record<string, string> = {}): Promise<{ status: number; body: any; headers: Headers; text: string }> {
    const h: Record<string, string> = { ...headers };
    if (this.cookie) h.Cookie = this.cookie;
    let payload: string | undefined;
    if (body !== undefined) {
      h["Content-Type"] ??= "application/json";
      payload = typeof body === "string" ? body : JSON.stringify(body);
    }
    const r = await fetch(this.base + p, { method, headers: h, body: payload, redirect: "manual" });
    const text = await r.text();
    let parsed: unknown;
    try {
      parsed = JSON.parse(text);
    } catch {
      parsed = undefined;
    }
    return { status: r.status, body: parsed as any, headers: r.headers, text };
  }
  get = (p: string) => this.req("GET", p);
  post = (p: string, b?: unknown) => this.req("POST", p, b ?? {});
  put = (p: string, b?: unknown) => this.req("PUT", p, b ?? {});
  patch = (p: string, b?: unknown) => this.req("PATCH", p, b ?? {});
  del = (p: string) => this.req("DELETE", p);
  async login(user = "admin", password = "admin"): Promise<number> {
    const r = await this.req("POST", "/api/login", { username: user, password });
    const sc = r.headers.get("set-cookie");
    if (sc) this.cookie = sc.split(";")[0];
    return r.status;
  }
}

export interface Rig {
  broker: Broker;
  app: App;
  fleet: SimFleet;
  http: Http;
  dir: string;
  logs: string[];
  stop(): Promise<void>;
}

export async function startRig(opts: { sns?: string[]; seed?: boolean; env?: Record<string, string>; fleet?: Partial<ConstructorParameters<typeof SimFleet>[0]>; login?: boolean } = {}): Promise<Rig> {
  const sns = opts.sns ?? ["SN000001"];
  const dir = mkdtempSync(path.join(tmpdir(), "fence-it-"));
  const broker = await startBroker();
  const logs: string[] = [];
  const cfg: Config = {
    ...loadConfig({
      PORT: "0",
      HOST: "127.0.0.1",
      MQTT_URL: broker.url,
      DB_PATH: path.join(dir, "t.sqlite"),
      RECONCILE_DEBOUNCE_MS: "20",
      RECONCILE_INTERVAL_MS: "0",
      LOG_LEVEL: "debug",
      ...(opts.env ?? {}),
    }),
  };
  const log = new Logger("debug", [], (l) => logs.push(l));
  const app = await startApp(cfg, { log });
  const fleet = new SimFleet({ url: broker.url, sns, seed: opts.seed ?? true, telemetryMs: 0, ...(opts.fleet ?? {}) });
  await fleet.start();
  const http = new Http(`http://127.0.0.1:${app.port}`);
  if (opts.login !== false) await http.login();
  return {
    broker,
    app,
    fleet,
    http,
    dir,
    logs,
    async stop() {
      await fleet.stop().catch(() => undefined);
      await app.close().catch(() => undefined);
      await broker.close().catch(() => undefined);
      rmSync(dir, { recursive: true, force: true });
    },
  };
}

/** 等某设备被服务端识别、在线且已 synced。 */
export async function waitSynced(rig: Rig, sn: string, ms = 10000): Promise<Record<string, any>> {
  return until(async () => {
    const r = await rig.http.get(`/api/devices/${sn}`);
    return r.status === 200 && r.body.sync_state === "synced" ? r.body : false;
  }, ms, `${sn} 同步完成`);
}
