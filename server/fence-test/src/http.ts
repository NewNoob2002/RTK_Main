// HTTP 服务：REST（/api/*）+ 静态前端。除 /healthz 与 /api/login 外，所有 /api/* 未登录一律 401。
// 防护：HttpOnly+SameSite=Strict Cookie、同源 Origin 校验（防 CSRF）、JSON 体 256 KB 上限、CSP/安全头、静态路径穿越防护。
import { createServer, type IncomingMessage, type Server, type ServerResponse } from "node:http";
import { readFile, stat } from "node:fs/promises";
import path from "node:path";
import { AccountClient } from "./accounts.js";
import type { Auth } from "./auth.js";
import { publicConfig, type Config } from "./config.js";
import type { Db, MqttLogRow, LogFilter } from "./db.js";
import { HttpError, type DeviceManager, type Reply } from "./manager.js";
import type { Logger } from "./log.js";
import { InputError, int, optU32, parseSlot } from "./input.js";
import { parseStrict } from "../protocol/json.js";
import { SN_RE } from "../protocol/topics.js";
import { inspectCaPem } from "../protocol/ca3.js";
import { redactValue } from "./redact.js";

const MAX_BODY = 256 * 1024;
const MIME: Record<string, string> = {
  ".html": "text/html; charset=utf-8",
  ".js": "text/javascript; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".json": "application/json; charset=utf-8",
  ".svg": "image/svg+xml",
  ".png": "image/png",
  ".ico": "image/x-icon",
  ".map": "application/json",
  ".woff2": "font/woff2",
};

export interface HttpDeps {
  cfg: Config;
  auth: Auth;
  manager: DeviceManager;
  db: Db;
  log: Logger;
  secrets: string[];
  mqttConnected: () => boolean;
}

class StatusError extends Error {
  constructor(
    readonly status: number,
    readonly body: Record<string, unknown>,
  ) {
    super(String(body.error));
  }
}

export function clientIp(req: IncomingMessage, trustProxy: boolean): string {
  if (trustProxy) {
    const xf = req.headers["x-forwarded-for"];
    const first = (Array.isArray(xf) ? xf[0] : xf)?.split(",")[0]?.trim();
    if (first) return first;
  }
  return req.socket.remoteAddress ?? "unknown";
}

/** Origin 校验：无 Origin（非浏览器）放行；有则必须与 Host 同源或在白名单。 */
export function originAllowed(req: IncomingMessage, cfg: Pick<Config, "allowedOrigins" | "trustProxy">): boolean {
  const origin = req.headers.origin;
  if (!origin) return true;
  if (cfg.allowedOrigins.includes(origin)) return true;
  try {
    const xfh = cfg.trustProxy ? req.headers["x-forwarded-host"] : undefined;
    const host = (Array.isArray(xfh) ? xfh[0] : xfh) ?? req.headers.host;
    return new URL(origin).host === host;
  } catch {
    return false;
  }
}

function securityHeaders(res: ServerResponse): void {
  res.setHeader("X-Content-Type-Options", "nosniff");
  res.setHeader("X-Frame-Options", "DENY");
  res.setHeader("Referrer-Policy", "strict-origin-when-cross-origin");
  res.setHeader("Cross-Origin-Opener-Policy", "same-origin");
  res.setHeader(
    "Content-Security-Policy",
    "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob: https://*.tile.openstreetmap.org https://tile.openstreetmap.org; connect-src 'self' ws: wss:; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'",
  );
}

function send(res: ServerResponse, status: number, body: unknown, headers: Record<string, string | string[]> = {}): void {
  const text = JSON.stringify(body);
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8", "Cache-Control": "no-store", ...headers });
  res.end(text);
}

async function readJson(req: IncomingMessage, integerField?: string): Promise<unknown> {
  const ct = (req.headers["content-type"] ?? "").split(";")[0].trim().toLowerCase();
  const chunks: Buffer[] = [];
  let n = 0;
  for await (const c of req) {
    n += (c as Buffer).length;
    if (n > MAX_BODY) throw new StatusError(413, { error: "payload-too-large" });
    chunks.push(c as Buffer);
  }
  if (n === 0) return undefined;
  if (ct !== "application/json") throw new StatusError(415, { error: "unsupported-media-type", message: "请求体必须是 application/json" });
  try {
    const bytes = Buffer.concat(chunks);
    if (integerField) {
      const { value, floatPaths } = parseStrict(bytes);
      if (floatPaths.includes(`/${integerField}`)) throw new InputError(`${integerField} 必须为整数`);
      return value;
    }
    return JSON.parse(bytes.toString("utf8"));
  } catch (e) {
    if (e instanceof InputError) throw e;
    throw new StatusError(400, { error: "invalid-json" });
  }
}
const obj = (v: unknown): Record<string, unknown> => {
  if (typeof v !== "object" || v === null || Array.isArray(v)) throw new InputError("请求体必须是 JSON 对象");
  return v as Record<string, unknown>;
};

function deleteFlag(body: Record<string, unknown>, query: URLSearchParams, key: string): boolean | undefined {
  const v = body[key];
  if (v !== undefined) {
    if (typeof v !== "boolean") throw new InputError(`${key} 必须为布尔值`);
    return v;
  }
  const q = query.get(key);
  if (q === null) return undefined;
  if (q === "1" || q === "true") return true;
  if (q === "0" || q === "false") return false;
  throw new InputError(`${key} 必须为 0 或 1`);
}

const CSV_UNSAFE = /^[=+\-@\t\r]/;
function csvCell(v: unknown): string {
  let s = v === null || v === undefined ? "" : String(v);
  if (CSV_UNSAFE.test(s)) s = "'" + s; // 防电子表格公式注入
  return /[",\n\r]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
}
const LOG_COLS: Array<keyof MqttLogRow> = ["id", "ts", "sn", "dir", "topic", "qos", "op", "msg_id", "code", "bytes", "note", "payload"];

function logFilter(q: URLSearchParams): LogFilter {
  const n = (k: string): number | undefined => {
    const v = q.get(k);
    if (v === null || v === "") return undefined;
    const x = Number(v);
    if (!Number.isFinite(x)) throw new InputError(`${k} 必须是数字`);
    return x;
  };
  return {
    sn: q.get("sn") || undefined,
    dir: q.get("dir") || undefined,
    op: q.get("op") || undefined,
    code: n("code"),
    topic: q.get("topic") || undefined,
    q: q.get("q") || undefined,
    from: n("from"),
    to: n("to"),
    limit: n("limit"),
    before: n("before"),
  };
}

export function createHttp(deps: HttpDeps): Server {
  const { cfg, auth, manager, db, log } = deps;
  const accounts = new AccountClient(cfg);
  const webRoot = cfg.webDir ? path.resolve(cfg.webDir) : undefined;

  async function proxyLab(subpath: string, method: string, body?: unknown): Promise<{ status: number; contentType: string; bytes: Buffer; disposition?: string }> {
    if (!cfg.certLabUrl) throw new StatusError(503, { error: "cert-lab-not-configured" });
    const headers: Record<string, string> = {};
    if (cfg.certLabAuth) headers.Authorization = "Basic " + Buffer.from(cfg.certLabAuth, "utf8").toString("base64");
    if (body !== undefined) headers["Content-Type"] = "application/json";
    let r: Response;
    try {
      r = await fetch(`${cfg.certLabUrl}${subpath}`, {
        method,
        headers,
        body: body !== undefined ? JSON.stringify(body) : undefined,
        signal: AbortSignal.timeout(12_000),
      });
    } catch (e) {
      throw new StatusError(502, { error: "cert-lab-unreachable", message: e instanceof Error ? e.message : String(e) });
    }
    const bytes = Buffer.from(await r.arrayBuffer());
    return {
      status: r.status,
      contentType: r.headers.get("content-type") ?? "application/json",
      bytes,
      disposition: r.headers.get("content-disposition") ?? undefined,
    };
  }

  async function api(req: IncomingMessage, res: ServerResponse, url: URL): Promise<void> {
    const method = req.method ?? "GET";
    const p = url.pathname;
    if (method !== "GET" && method !== "HEAD" && !originAllowed(req, cfg)) throw new StatusError(403, { error: "bad-origin" });

    if (p === "/api/login") {
      if (method !== "POST") throw new StatusError(405, { error: "method-not-allowed" });
      const body = obj(await readJson(req));
      const r = auth.login(clientIp(req, cfg.trustProxy), body.username, body.password);
      if (r.ok) return send(res, 200, { ok: true, user: r.user }, { "Set-Cookie": auth.setCookie(r.token) });
      if (r.status === 429) return send(res, 429, { error: "too-many-attempts", retry_after: r.retryAfterSec }, { "Retry-After": String(r.retryAfterSec) });
      return send(res, 401, { error: "invalid-credentials" });
    }

    const sess = auth.sessionFor(req);
    if (!sess) throw new StatusError(401, { error: "unauthorized" });

    let m: RegExpExecArray | null;
    const sn = (s: string): string => {
      const v = decodeURIComponent(s);
      if (!SN_RE.test(v)) throw new InputError("SN 非法");
      return v;
    };
    const reply = (r: Reply): void => send(res, r.status, r.body);
    const subscriptionReply = ({ mode, active, custom }: ReturnType<DeviceManager["getSubscriptions"]>) => ({ mode, active, custom });

    if (p === "/api/me" && method === "GET") return send(res, 200, { user: sess.user });
    if (p === "/api/logout" && method === "POST") {
      auth.logout(auth.tokenFromRequest(req));
      return send(res, 200, { ok: true }, { "Set-Cookie": auth.clearCookie() });
    }
    if (p === "/api/config" && method === "GET") return send(res, 200, { ...publicConfig(cfg), mqttConnected: deps.mqttConnected() });
    if (p === "/api/mqtt/subscriptions") {
      if (method === "GET") return send(res, 200, { ...subscriptionReply(manager.getSubscriptions()), mqttConnected: deps.mqttConnected() });
      if (method === "POST") {
        const { topic, qos } = obj(await readJson(req));
        return send(res, 201, subscriptionReply(manager.addCustomSubscription(topic, qos)));
      }
      if (method === "DELETE") {
        const value = await readJson(req);
        const body = value === undefined ? {} : obj(value);
        const topic = body.topic === undefined ? url.searchParams.get("topic") : body.topic;
        return send(res, 200, subscriptionReply(manager.removeCustomSubscription(topic)));
      }
    }
    if (p === "/api/mqtt/subscriptions/mode" && method === "PUT") {
      const { mode } = obj(await readJson(req));
      return send(res, 200, subscriptionReply(manager.setDiscoveryMode(mode)));
    }
    if (p === "/api/mqtt/overview" && method === "GET") {
      return send(res, 200, {
        mqttConnected: deps.mqttConnected(),
        config: publicConfig(cfg),
        devices: manager.list(),
        recentLogs: db.queryLog({ limit: 30 }),
      });
    }
    if (p === "/api/lab/status" && method === "GET") {
      if (!cfg.certLabUrl) return send(res, 200, { configured: false });
      const r = await proxyLab("/api/status", "GET");
      const parsed = JSON.parse(r.bytes.toString("utf8"));
      return send(res, r.status, { configured: true, ...parsed });
    }
    if ((m = /^\/api\/lab\/service\/([a-z0-9_]+)$/.exec(p)) && method === "POST") {
      const b = obj(await readJson(req));
      const r = await proxyLab(`/api/service/${m[1]}`, "POST", b);
      res.writeHead(r.status, { "Content-Type": r.contentType, "Cache-Control": "no-store", "Content-Length": r.bytes.length });
      return void res.end(r.bytes);
    }
    if (p === "/api/lab/ntrip/upstream" && method === "POST") {
      const b = obj(await readJson(req));
      const r = await proxyLab("/api/ntrip/upstream", "POST", b);
      res.writeHead(r.status, { "Content-Type": r.contentType, "Cache-Control": "no-store", "Content-Length": r.bytes.length });
      return void res.end(r.bytes);
    }
    if (p === "/api/lab/ntrip/test-upstream" && method === "POST") {
      const r = await proxyLab("/api/ntrip/test-upstream", "POST", {});
      res.writeHead(r.status, { "Content-Type": r.contentType, "Cache-Control": "no-store", "Content-Length": r.bytes.length });
      return void res.end(r.bytes);
    }
    if (p === "/api/lab/events/clear" && method === "POST") {
      const r = await proxyLab("/api/events/clear", "POST", {});
      res.writeHead(r.status, { "Content-Type": r.contentType, "Cache-Control": "no-store", "Content-Length": r.bytes.length });
      return void res.end(r.bytes);
    }
    if ((m = /^\/api\/lab\/ca\/(ntrip|http|rogue)$/.exec(p)) && method === "GET") {
      const r = await proxyLab(`/api/ca/${m[1]}`, "GET");
      const hdrs: Record<string, string | number> = {
        "Content-Type": r.contentType,
        "Cache-Control": "no-store",
        "Content-Length": r.bytes.length,
      };
      if (r.disposition) hdrs["Content-Disposition"] = r.disposition;
      res.writeHead(r.status, hdrs);
      return void res.end(r.bytes);
    }
    if (p === "/api/ca/inspect" && method === "POST") {
      const b = obj(await readJson(req));
      if (typeof b.pem !== "string") throw new InputError("pem 必须是字符串");
      const now = b.time_unknown === true ? null : new Date();
      return send(res, 200, inspectCaPem(b.pem, now));
    }
    if (p === "/api/accounts" && method === "GET") {
      if (!accounts.configured) return send(res, 200, { configured: false });
      return send(res, 200, { configured: true, host: cfg.deviceMqttHost ?? null, port: cfg.deviceMqttPort, cert_lab: !!cfg.certLabUrl, accounts: await accounts.list() });
    }
    if (p === "/api/accounts" && method === "POST") {
      const { sns } = obj(await readJson(req));
      return send(res, 201, { accounts: await accounts.create(sns) });
    }
    if (p === "/api/accounts/ca" && method === "GET") {
      const pem = await accounts.ca();
      res.writeHead(200, { "Content-Type": "application/x-pem-file", "Content-Disposition": 'attachment; filename="mqtt-ca.pem"', "Cache-Control": "no-store" });
      return void res.end(pem);
    }
    if ((m = /^\/api\/accounts\/([^/]+)\/reset$/.exec(p)) && method === "POST") return send(res, 200, { accounts: await accounts.reset(sn(m[1])) });
    if ((m = /^\/api\/accounts\/([^/]+)$/.exec(p)) && method === "DELETE") {
      await accounts.remove(sn(m[1]));
      return send(res, 200, { ok: true });
    }
    if (p === "/api/devices" && method === "GET") return send(res, 200, { devices: manager.list(), mqtt_connected: deps.mqttConnected() });
    if (p === "/api/devices" && method === "POST") {
      const { sn, alias, enabled } = obj(await readJson(req));
      return send(res, 201, { device: manager.createDevice(sn, alias, enabled) });
    }

    if ((m = /^\/api\/devices\/([^/]+)(?:\/(.*))?$/.exec(p))) {
      const dsn = sn(m[1]);
      const rest = m[2] ?? "";
      if (rest === "" && method === "GET") return send(res, 200, manager.detail(dsn));
      if (rest === "" && method === "PATCH") {
        return send(res, 200, { device: manager.updateDevice(dsn, obj(await readJson(req))) });
      }
      if (rest === "" && method === "DELETE") {
        const value = await readJson(req);
        const body = value === undefined ? {} : obj(value);
        manager.deleteDevice(dsn, {
          purgeLogs: deleteFlag(body, url.searchParams, "purgeLogs"),
          clearRetained: deleteFlag(body, url.searchParams, "clearRetained"),
        });
        return send(res, 200, { ok: true, sn: dsn });
      }
      if (rest === "fences" && method === "GET") return send(res, 200, manager.fences(dsn));
      let fm: RegExpExecArray | null;
      if ((fm = /^fences\/(\d+)$/.exec(rest))) {
        const slot = parseSlot(Number(fm[1]));
        if (method === "PUT") {
          const b = obj(await readJson(req));
          const { if_ver, ...view } = b;
          return reply(await manager.putFence(dsn, slot, view, optU32(if_ver, "if_ver")));
        }
        if (method === "PATCH") {
          const b = obj(await readJson(req));
          const { if_ver, ...fields } = b;
          return reply(await manager.patchFence(dsn, slot, fields, optU32(if_ver, "if_ver")));
        }
        if (method === "DELETE") {
          const q = url.searchParams.get("if_ver");
          const body = req.headers["content-length"] && req.headers["content-length"] !== "0" ? obj(await readJson(req)) : {};
          const v = optU32(body.if_ver ?? (q !== null ? Number(q) : undefined), "if_ver");
          return reply(await manager.deleteFence(dsn, slot, v));
        }
      }
      if (rest === "batch" && method === "POST") {
        const b = obj(await readJson(req));
        if (!Array.isArray(b.fences)) throw new InputError("fences 必须是数组");
        const fences = b.fences.map((f, i) => {
          const o = obj(f);
          return { ...o, slot: int(o.slot, `fences[${i}].slot`, 0, 255) };
        });
        return reply(await manager.batch(dsn, { fences, if_set_ver: optU32(b.if_set_ver, "if_set_ver") }));
      }
      if (rest === "remote-alarm" && method === "POST") {
        const { active } = obj(await readJson(req, "active"));
        if (active !== 0 && active !== 1) throw new InputError("active 必须为 0 或 1");
        return reply(await manager.setRemoteAlarm(dsn, active));
      }
      if (rest === "profiles" && method === "GET") return send(res, 200, manager.profiles(dsn));
      if (rest === "profiles/refresh" && method === "POST") return reply(await manager.refreshProfiles(dsn));
      if ((fm = /^profiles\/(\d+)$/.exec(rest)) && method === "PUT") {
        const b = obj(await readJson(req));
        const { if_profile_rev, ...prof } = b;
        return reply(await manager.setProfile(dsn, int(Number(fm[1]), "type", 0, 255), prof, optU32(if_profile_rev, "if_profile_rev")));
      }
      if (rest === "reconcile" && method === "POST") return reply(await manager.reconcileNow(dsn, "manual"));
      if (rest === "reset" && method === "POST") return reply(await manager.resetDevice(dsn));
      if (rest === "ca" && method === "GET") {
        const target = url.searchParams.get("target") ?? undefined;
        return reply(await manager.caGet(dsn, target));
      }
      if ((fm = /^ca\/([^/]+)$/.exec(rest))) {
        const target = decodeURIComponent(fm[1]);
        if (method === "POST") {
          const b = obj(await readJson(req));
          return reply(await manager.caUpload(dsn, target, b));
        }
        if (method === "DELETE") {
          return reply(await manager.caReset(dsn, target));
        }
      }
      if (rest === "op" && method === "POST") {
        const b = obj(await readJson(req));
        return reply(await manager.manualOp(dsn, b.op, b.args));
      }
    }

    if (p === "/api/queue" && method === "GET") {
      const s = url.searchParams.get("sn");
      return send(res, 200, { items: manager.queueList(s ? sn(s) : undefined) });
    }
    if ((m = /^\/api\/queue\/(\d+)$/.exec(p)) && method === "DELETE") {
      return manager.discardQueued(Number(m[1])) ? send(res, 200, { ok: true }) : send(res, 404, { error: "not-found-or-not-pending" });
    }
    if (p === "/api/conflicts" && method === "GET") {
      const s = url.searchParams.get("sn");
      return send(res, 200, { conflicts: manager.conflicts(s ? sn(s) : undefined, url.searchParams.get("status") || undefined) });
    }
    if ((m = /^\/api\/conflicts\/(\d+)\/resolve$/.exec(p)) && method === "POST") {
      const b = obj(await readJson(req));
      return reply(await manager.resolveConflict(Number(m[1]), String(b.action)));
    }
    if (p === "/api/events" && method === "GET") {
      const q = url.searchParams;
      const rows = db.listEvents({ sn: q.get("sn") || undefined, kind: q.get("kind") || undefined, limit: q.get("limit") ? Number(q.get("limit")) : undefined, before: q.get("before") ? Number(q.get("before")) : undefined });
      return send(res, 200, { events: rows.map((r) => ({ ...r, data: JSON.parse(r.data) })) });
    }
    if (p === "/api/mqtt-log" && method === "GET") return send(res, 200, { rows: db.queryLog(logFilter(url.searchParams)) });
    if (p === "/api/mqtt-log/export" && method === "GET") {
      const fmt = url.searchParams.get("format") ?? "json";
      if (!["json", "ndjson", "csv"].includes(fmt)) throw new InputError("format 必须是 json|ndjson|csv");
      const f = logFilter(url.searchParams);
      const rows = db.queryLog({ ...f, limit: f.limit ?? 10000 }, 50000).reverse();
      const safe = redactValue(rows, deps.secrets); // 导出再次打码（纵深防御）
      const stamp = new Date().toISOString().replace(/[:.]/g, "-");
      const base = { "Cache-Control": "no-store", "Content-Disposition": `attachment; filename="mqtt-log-${stamp}.${fmt}"` };
      if (fmt === "json") {
        res.writeHead(200, { ...base, "Content-Type": "application/json; charset=utf-8" });
        return void res.end(JSON.stringify(safe));
      }
      if (fmt === "ndjson") {
        res.writeHead(200, { ...base, "Content-Type": "application/x-ndjson; charset=utf-8" });
        return void res.end(safe.map((r) => JSON.stringify(r)).join("\n") + (safe.length ? "\n" : ""));
      }
      res.writeHead(200, { ...base, "Content-Type": "text/csv; charset=utf-8" });
      return void res.end([LOG_COLS.join(","), ...safe.map((r) => LOG_COLS.map((c) => csvCell(r[c])).join(","))].join("\r\n") + "\r\n");
    }
    throw new StatusError(404, { error: "not-found" });
  }

  async function serveStatic(req: IncomingMessage, res: ServerResponse, url: URL): Promise<void> {
    if (!webRoot || (req.method !== "GET" && req.method !== "HEAD")) {
      res.writeHead(404, { "Content-Type": "text/plain; charset=utf-8" });
      return void res.end("not found");
    }
    let rel: string;
    try {
      rel = decodeURIComponent(url.pathname);
    } catch {
      res.writeHead(400);
      return void res.end();
    }
    if (rel.includes("\0")) {
      res.writeHead(400);
      return void res.end();
    }
    let file = path.resolve(webRoot, "." + path.posix.normalize("/" + rel));
    if (file !== webRoot && !file.startsWith(webRoot + path.sep)) {
      res.writeHead(403);
      return void res.end();
    }
    try {
      let st = await stat(file).catch(() => null);
      if (st?.isDirectory()) st = await stat((file = path.join(file, "index.html"))).catch(() => null);
      if (!st?.isFile()) {
        if (path.extname(rel)) {
          res.writeHead(404, { "Content-Type": "text/plain; charset=utf-8" });
          return void res.end("not found");
        }
        file = path.join(webRoot, "index.html"); // SPA 回退
      }
      const body = await readFile(file);
      const ext = path.extname(file).toLowerCase();
      res.writeHead(200, { "Content-Type": MIME[ext] ?? "application/octet-stream", "Cache-Control": ext === ".html" ? "no-cache" : "public, max-age=3600", "Content-Length": body.length });
      res.end(req.method === "HEAD" ? undefined : body);
    } catch (e) {
      log.error("静态文件失败", e);
      res.writeHead(500);
      res.end();
    }
  }

  return createServer((req, res) => {
    securityHeaders(res);
    const url = new URL(req.url ?? "/", "http://localhost");
    const run = async (): Promise<void> => {
      if (url.pathname === "/healthz") return send(res, 200, { ok: true, mqtt: deps.mqttConnected() });
      if (url.pathname.startsWith("/api/") || url.pathname === "/api") return api(req, res, url);
      return serveStatic(req, res, url);
    };
    run().catch((e: unknown) => {
      if (res.headersSent) return void res.end();
      if (e instanceof StatusError) return send(res, e.status, e.body);
      if (e instanceof HttpError) return send(res, e.status, { error: e.code, message: e.message });
      if (e instanceof InputError) return send(res, 400, { error: "invalid", message: e.message });
      log.error(`请求 ${req.method} ${url.pathname} 失败`, e);
      send(res, 500, { error: "internal" });
    });
  });
}
