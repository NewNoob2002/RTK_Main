// 配置：全部来自环境变量（.env 由 loadDotEnv 读入，不覆盖已有环境）。
import { existsSync, readFileSync } from "node:fs";
import path from "node:path";
import { SN_RE } from "../protocol/topics.js";
import { isMqttTlsUrl } from "./mqttTls.js";
import { redactUrl } from "./redact.js";

export interface TbConfig {
  url: string;
  username: string;
  password: string;
  devices: ReadonlyMap<string, string>;
}

export interface Config {
  tb?: TbConfig;
  host: string;
  port: number;
  adminUser: string;
  adminPassword: string;
  /** 会话有效期（ms） */
  sessionTtlMs: number;
  cookieSecure: boolean;
  cookieName: string;
  /** 登录限速：窗口内最多失败次数 / 窗口 ms */
  loginMaxFails: number;
  loginWindowMs: number;
  mqttUrl: string;
  mqttUsername?: string;
  mqttPassword?: string;
  mqttClientId: string;
  /** TLS（仅 mqtts:// 生效）：CA 文件、双向认证客户端证书/私钥、服务器名覆盖、校验开关；最低版本固定 TLS 1.2。 */
  mqttCaFile?: string;
  mqttCertFile?: string;
  mqttKeyFile?: string;
  mqttServername?: string;
  mqttRejectUnauthorized: boolean;
  dbPath: string;
  webDir?: string;
  /** 离线排队 TTL（ms） */
  offlineTtlMs: number;
  /** 周期对账间隔（ms，0 关闭） */
  reconcileIntervalMs: number;
  /** 事件触发的对账防抖（ms） */
  reconcileDebounceMs: number;
  maxDevices: number;
  mqttLogKeep: number;
  eventKeep: number;
  /** 是否信任 X-Forwarded-For（置于 Caddy 之后） */
  trustProxy: boolean;
  /** 额外允许的 Origin（逗号分隔），默认仅同源 */
  allowedOrigins: string[];
  /** 可选：本机/宿主机 rtk-cert-lab 管理 API 地址与 Basic 凭据（user:pass） */
  certLabUrl?: string;
  certLabAuth?: string;
  /** 可选：设备 MQTT 账户服务地址与令牌，以及展示给用户的设备接入地址 */
  accountSvcUrl?: string;
  accountSvcToken?: string;
  deviceMqttHost?: string;
  deviceMqttPort: number;
  logLevel: "debug" | "info" | "warn" | "error";
}

export function loadDotEnv(file = ".env"): void {
  const p = path.resolve(file);
  if (!existsSync(p)) return;
  for (const line of readFileSync(p, "utf8").split(/\r?\n/)) {
    const m = /^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.*?)\s*$/.exec(line);
    if (!m || line.trim().startsWith("#")) continue;
    let val = m[2];
    if ((val.startsWith('"') && val.endsWith('"')) || (val.startsWith("'") && val.endsWith("'"))) val = val.slice(1, -1);
    if (process.env[m[1]] === undefined) process.env[m[1]] = val;
  }
}

const num = (v: string | undefined, d: number): number => {
  if (v === undefined || v === "") return d;
  const n = Number(v);
  if (!Number.isFinite(n)) throw new Error(`环境变量取值不是数字：${v}`);
  return n;
};
const bool = (v: string | undefined, d: boolean): boolean => (v === undefined || v === "" ? d : /^(1|true|yes|on)$/i.test(v));

export const TB_DEVICE_ID = /^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/i;

function loadTbConfig(env: NodeJS.ProcessEnv): TbConfig | undefined {
  if (!env.TRANSPORT || env.TRANSPORT === "mqtt") return undefined;
  if (env.TRANSPORT !== "tb") throw new Error("TRANSPORT 必须是 mqtt 或 tb");
  const { TB_URL, TB_USERNAME, TB_PASSWORD } = env;
  if (!TB_URL || !TB_USERNAME || !TB_PASSWORD) throw new Error("TRANSPORT=tb 需要 TB_URL、TB_USERNAME 和 TB_PASSWORD");
  const url = URL.parse(TB_URL);
  if (!url || !/^https?:$/.test(url.protocol) || url.username || url.password || url.search || url.hash) {
    throw new Error("TB_URL 必须是 HTTP(S) 地址，凭证请通过 TB_USERNAME 和 TB_PASSWORD 配置");
  }
  const devices = new Map<string, string>();
  const ids = new Set<string>();
  for (const entry of env.TB_DEVICES?.trim() ? env.TB_DEVICES.split(",") : []) {
    const [sn, id, extra] = entry.split("=").map((part) => part.trim());
    if (!SN_RE.test(sn) || !id || !TB_DEVICE_ID.test(id) || extra !== undefined || devices.has(sn) || ids.has(id.toLowerCase())) {
      throw new Error("TB_DEVICES 必须是 SN=deviceId（UUID）的逗号列表，SN 和设备 ID 均不可重复");
    }
    devices.set(sn, id.toLowerCase());
    ids.add(id.toLowerCase());
  }
  return { url: url.href.replace(/\/+$/, ""), username: TB_USERNAME, password: TB_PASSWORD, devices };
}

export function loadConfig(env: NodeJS.ProcessEnv = process.env): Config {
  return {
    tb: loadTbConfig(env),
    host: env.HOST ?? "0.0.0.0",
    port: num(env.PORT, 8080),
    adminUser: env.ADMIN_USER ?? "admin",
    adminPassword: env.ADMIN_PASSWORD ?? "admin",
    sessionTtlMs: num(env.SESSION_TTL_MS, 8 * 3600_000),
    cookieSecure: bool(env.COOKIE_SECURE, false),
    cookieName: env.COOKIE_NAME ?? "fsid",
    loginMaxFails: num(env.LOGIN_MAX_FAILS, 5),
    loginWindowMs: num(env.LOGIN_WINDOW_MS, 10 * 60_000),
    mqttUrl: env.MQTT_URL ?? "mqtt://127.0.0.1:1883",
    mqttUsername: env.MQTT_USERNAME || undefined,
    mqttPassword: env.MQTT_PASSWORD || undefined,
    mqttClientId: env.MQTT_CLIENT_ID ?? "fence-svc",
    mqttCaFile: env.MQTT_CA_FILE || undefined,
    mqttCertFile: env.MQTT_CERT_FILE || undefined,
    mqttKeyFile: env.MQTT_KEY_FILE || undefined,
    mqttServername: env.MQTT_TLS_SERVERNAME || undefined,
    mqttRejectUnauthorized: bool(env.MQTT_TLS_REJECT_UNAUTHORIZED, true),
    dbPath: env.DB_PATH ?? "data/fence.sqlite",
    webDir: env.WEB_DIR || undefined,
    offlineTtlMs: num(env.OFFLINE_TTL_MS, 300_000),
    reconcileIntervalMs: num(env.RECONCILE_INTERVAL_MS, 300_000),
    reconcileDebounceMs: num(env.RECONCILE_DEBOUNCE_MS, 300),
    maxDevices: num(env.MAX_DEVICES, 1000),
    mqttLogKeep: num(env.MQTT_LOG_KEEP, 50_000),
    eventKeep: num(env.EVENT_KEEP, 20_000),
    trustProxy: bool(env.TRUST_PROXY, false),
    allowedOrigins: (env.ALLOWED_ORIGINS ?? "").split(",").map((s) => s.trim()).filter(Boolean),
    certLabUrl: env.CERT_LAB_URL ? env.CERT_LAB_URL.replace(/\/+$/, "") : undefined,
    certLabAuth: env.CERT_LAB_AUTH || undefined,
    accountSvcUrl: env.ACCOUNT_SVC_URL ? env.ACCOUNT_SVC_URL.replace(/\/+$/, "") : undefined,
    accountSvcToken: env.ACCOUNT_SVC_TOKEN || undefined,
    deviceMqttHost: env.DEVICE_MQTT_HOST || undefined,
    deviceMqttPort: num(env.DEVICE_MQTT_PORT, 8883),
    logLevel: (env.LOG_LEVEL as Config["logLevel"]) ?? "info",
  };
}

/** 供 /api/config 与启动日志回显：所有凭证打码。 */
export function publicConfig(c: Config): Record<string, unknown> {
  return {
    host: c.host,
    port: c.port,
    adminUser: c.adminUser,
    adminPassword: "***",
    defaultAdminPassword: c.adminPassword === "admin",
    cookieSecure: c.cookieSecure,
    loginMaxFails: c.loginMaxFails,
    loginWindowMs: c.loginWindowMs,
    mqttUrl: redactUrl(c.mqttUrl),
    mqttUsername: c.mqttUsername ? c.mqttUsername.slice(0, 1) + "***" : null,
    mqttPassword: c.mqttPassword ? "***" : null,
    mqttTls: {
      enabled: isMqttTlsUrl(c.mqttUrl),
      caFile: c.mqttCaFile ?? null,
      clientCert: !!c.mqttCertFile,
      servername: c.mqttServername ?? null,
      rejectUnauthorized: c.mqttRejectUnauthorized,
      minVersion: "TLSv1.2",
    },
    dbPath: c.dbPath,
    offlineTtlMs: c.offlineTtlMs,
    reconcileIntervalMs: c.reconcileIntervalMs,
    trustProxy: c.trustProxy,
    certLabConfigured: !!c.certLabUrl,
  };
}

export function secretsOf(c: Config): string[] {
  const labPass = c.certLabAuth?.includes(":") ? c.certLabAuth.split(":", 2)[1] : "";
  return [c.adminPassword, c.mqttPassword ?? "", c.certLabAuth ?? "", labPass, c.accountSvcToken ?? "", c.tb?.username ?? "", c.tb?.password ?? ""].filter((s) => s.length >= 4);
}
