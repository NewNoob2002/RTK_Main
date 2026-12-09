// 信封与参数的构造、严格解析（S0 v1.0 §3）。设备侧 parseRequest 与服务器侧 parseResponse/parseEvent 共用。
// 错误映射：无法提取 id → 丢弃；v 不支持/op 未知 → 2；类型/缺字段 → 1；数值越界 → 3。
import { Code, codeName } from "./codes.js";
import { isObject, parseStrict, JsonError, stringifyWire } from "./json.js";

export type BinaryFlag = 0 | 1;
export type FixName = "none" | "single" | "dgps" | "float" | "fixed";
export interface TelemetryHealth {
  soc?: number;
  charging?: BinaryFlag;
  csq?: number;
  net_rtk?: BinaryFlag;
}
export interface DeviceHealth extends TelemetryHealth {
  uptime_s?: number;
  remote_alarm?: BinaryFlag;
}
export interface TelemetryV11 extends TelemetryHealth {
  v: 1;
  fix: FixName;
  alarm: 0 | 1 | 2;
  set_ver: number;
  profile_rev: number;
  lat?: number;
  lon?: number;
  alt_m?: number;
  sats?: number;
  gga?: string;
}
export interface RemoteAlarmState {
  active: BinaryFlag;
}

export type Args = Record<string, unknown>;
export interface Request {
  v: 1;
  id: number;
  op: string;
  args: Args;
  ts?: number;
}
export interface Response {
  v: 1;
  id: number;
  code: number;
  msg: string;
  data: Record<string, unknown>;
}

export const U32_MAX = 4294967295;

export function buildRequest(id: number, op: string, args: Args, ts?: number): string {
  const r: Request = { v: 1, id, op, args };
  if (ts !== undefined) r.ts = ts;
  return stringifyWire(r);
}

export function buildResponse(id: number, code: number, data: Record<string, unknown> = {}, msg?: string): string {
  return stringifyWire({ v: 1, id, code, msg: msg ?? (code === 0 ? "ok" : codeName(code)), data });
}

export function isU32(v: unknown): v is number {
  return typeof v === "number" && Number.isInteger(v) && v >= 0 && v <= U32_MAX;
}

// ---- 参数规格表（与 operations.json 一一对应；用于设备侧错误码分类） ----
type Kind = "int" | "str" | "bin"; // bin: base64 字符串
interface Field {
  kind: Kind;
  min?: number;
  max?: number;
  nullable?: boolean;
  /** blink_ms 专用：允许 0 或 100..2000 */
  blink?: boolean;
  /** 字符串长度（码点数）范围 */
  smin?: number;
  smax?: number;
  /** 允许的字符串枚举 */
  values?: readonly string[];
  /** 字符串正则格式 */
  pattern?: RegExp;
}
const U32: Field = { kind: "int", min: 0, max: U32_MAX };
const VER: Field = { kind: "int", min: 1, max: U32_MAX };
const SLOT: Field = { kind: "int", min: 0, max: 255 };
const FLAG: Field = { kind: "int", min: 0, max: 1 };
const TYPE: Field = { kind: "int", min: 0, max: 255 };
const CA_TARGET: Field = { kind: "str", values: ["mqtt", "ntrip", "http"] };
const CA_SHA256: Field = { kind: "str", smin: 64, smax: 64, pattern: /^[0-9a-f]{64}$/ };

interface OpSpec {
  required: Record<string, Field>;
  optional?: Record<string, Field>;
}
export const ARG_SPECS: Record<string, OpSpec> = {
  "dev.caps": { required: {} },
  "dev.status": { required: {} },
  "fence.list": { required: {} },
  "fence.get": { required: { slot: SLOT }, optional: { page: { kind: "int", min: 0, max: 1367 }, if_ver: U32 } },
  "fence.put": { required: { slot: SLOT, if_ver: U32, crc: U32, rec: { kind: "bin", smin: 96, smax: 5472 } }, optional: { txn: VER } },
  "fence.patch": {
    required: { slot: SLOT, if_ver: U32 },
    optional: {
      name: { kind: "str", smin: 1, smax: 16 },
      enable: FLAG,
      led_warn: FLAG,
      beep_warn: FLAG,
      motor_warn: FLAG,
      warn_type: { kind: "int", min: 1, max: 2 },
      type: TYPE,
    },
  },
  "fence.del": { required: { slot: SLOT, if_ver: U32 } },
  "fence.sync.begin": { required: { txn: VER, if_set_ver: U32, count: { kind: "int", min: 0, max: 256 } } },
  "fence.sync.commit": { required: { txn: VER } },
  "fence.sync.abort": { required: { txn: VER } },
  "alarm.profile.get": { required: { type: TYPE } },
  "alarm.profile.set": {
    required: {
      type: TYPE,
      if_profile_rev: U32,
      mode: { kind: "int", min: 0, max: 3 },
      sound: { kind: "int", min: 0, max: 255 },
      blink_ms: { kind: "int", nullable: true, blink: true },
      motor: FLAG,
    },
  },
  "alarm.profile.list": { required: {} },
  "alarm.remote": { required: { active: FLAG } },
  "cfg.ca.get": { required: { target: CA_TARGET } },
  "cfg.ca.set": {
    required: {
      target: CA_TARGET,
      sha256: CA_SHA256,
      size: { kind: "int", min: 1, max: 4096 },
      page: { kind: "int", min: 0, max: 5 },
      pages: { kind: "int", min: 1, max: 6 },
      pem_b64: { kind: "bin", smin: 4, smax: 1024 },
    },
  },
  "cfg.ca.reset": { required: { target: CA_TARGET } },
};
const PATCH_FIELDS = ["name", "enable", "led_warn", "beep_warn", "motor_warn", "warn_type", "type"];
const INT_NAMES = new Set(["v", "id", "ts", "code", "slot", "page", "pages", "if_ver", "ver", "set_ver", "crc", "txn", "if_set_ver", "count", "type", "if_profile_rev", "profile_rev", "mode", "sound", "blink_ms", "motor", "enable", "led_warn", "beep_warn", "motor_warn", "warn_type", "alarm", "since_ms", "size", "active", "soc", "charging", "csq", "uptime_s", "net_rtk", "remote_alarm", "sats"]);
const B64_SHAPE = /^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/][AQgw]==|[A-Za-z0-9+/]{2}[AEIMQUYcgkosw048]=)?$/;

export interface ArgFault {
  code: number;
  reason: string;
}

function checkField(name: string, f: Field, v: unknown, floats: Set<string>): ArgFault | null {
  if (f.nullable && v === null) return null;
  if (f.kind === "int") {
    if (typeof v !== "number" || !Number.isInteger(v) || floats.has(name)) return { code: Code.BAD_REQUEST, reason: `${name} 须为整数` };
    if (f.blink) {
      if (v === 0 || (v >= 100 && v <= 2000)) return null;
      return { code: Code.OUT_OF_RANGE, reason: `${name} 越界` };
    }
    if ((f.min !== undefined && v < f.min) || (f.max !== undefined && v > f.max)) return { code: Code.OUT_OF_RANGE, reason: `${name} 越界` };
    return null;
  }
  if (typeof v !== "string") return { code: Code.BAD_REQUEST, reason: `${name} 须为字符串` };
  if (f.kind === "bin") {
    if (v.length < (f.smin ?? 0) || v.length > (f.smax ?? Infinity) || !B64_SHAPE.test(v)) return { code: Code.BAD_REQUEST, reason: `${name} base64 非法` };
    return null;
  }
  const n = [...v].length;
  if (n < (f.smin ?? 0) || n > (f.smax ?? Infinity) || v.includes("\u0000")) return { code: Code.BAD_REQUEST, reason: `${name} 长度或内容非法` };
  if (f.values && !f.values.includes(v)) return { code: Code.BAD_REQUEST, reason: `${name} 取值非法` };
  if (f.pattern && !f.pattern.test(v)) return { code: Code.BAD_REQUEST, reason: `${name} 格式非法` };
  return null;
}

/** 按规格校验 args；返回 null 表示通过。floatNames：词法上写成小数的字段名集合。 */
export function validateArgs(op: string, args: Args, floatNames: Set<string> = new Set()): ArgFault | null {
  const spec = ARG_SPECS[op];
  if (!spec) return { code: Code.UNSUPPORTED, reason: "未知操作" };
  // 先查缺失与类型（码 1），再查数值范围（码 3）：类型/缺字段错误优先于范围错误
  let range: ArgFault | null = null;
  for (const [k, f] of Object.entries(spec.required)) {
    if (!(k in args)) return { code: Code.BAD_REQUEST, reason: `缺少 ${k}` };
    const e = checkField(k, f, args[k], floatNames);
    if (e?.code === Code.BAD_REQUEST) return e;
    range ??= e;
  }
  for (const [k, f] of Object.entries(spec.optional ?? {})) {
    if (!(k in args)) continue;
    const e = checkField(k, f, args[k], floatNames);
    if (e?.code === Code.BAD_REQUEST) return e;
    range ??= e;
  }
  if (op === "fence.patch" && !PATCH_FIELDS.some((k) => k in args)) return { code: Code.BAD_REQUEST, reason: "patch 至少一个字段" };
  if (op === "fence.get") {
    const page = args.page as number | undefined;
    if (page !== undefined && page >= 1 && (args.if_ver === undefined || args.if_ver === 0)) return { code: Code.BAD_REQUEST, reason: "分页须带非零 if_ver" };
  }
  return range;
}

// ---- 设备侧：解析一条下行请求 ----
export type ParsedRequest =
  | { kind: "drop"; reason: string }
  | { kind: "reject"; id: number; code: number; reason: string }
  | { kind: "ok"; req: Request; floatNames: Set<string> };

function floatNamesOf(paths: string[]): Set<string> {
  const s = new Set<string>();
  for (const p of paths) {
    const name = p.slice(p.lastIndexOf("/") + 1);
    if (INT_NAMES.has(name)) s.add(name);
  }
  return s;
}

/** 设备侧解析请求并给出规范规定的错误码；`isKnownOp` 由设备按 caps 宣告提供。 */
export function parseRequest(bytes: Uint8Array | string, isKnownOp: (op: string) => boolean): ParsedRequest {
  let value: unknown;
  let floatPaths: string[];
  try {
    ({ value, floatPaths } = parseStrict(bytes));
  } catch (e) {
    return { kind: "drop", reason: e instanceof JsonError ? e.message : "JSON 非法" };
  }
  if (!isObject(value)) return { kind: "drop", reason: "非对象" };
  const idRaw = value.id;
  if (!isU32(idRaw) || floatPaths.includes("/id")) return { kind: "drop", reason: "无可提取的 id" };
  const id = idRaw;
  const bad = (code: number, reason: string): ParsedRequest => ({ kind: "reject", id, code, reason });
  const v = value.v;
  if (typeof v !== "number" || !Number.isInteger(v) || floatPaths.includes("/v")) return bad(Code.BAD_REQUEST, "v 非整数");
  if (v !== 1) return bad(Code.UNSUPPORTED, "不支持的主版本");
  const op = value.op;
  if (typeof op !== "string" || !/^[a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*)+$/.test(op)) return bad(Code.BAD_REQUEST, "op 非法");
  if (!isObject(value.args)) return bad(Code.BAD_REQUEST, "args 须为对象");
  if (value.ts !== undefined && (!isU32OrBig(value.ts) || floatPaths.includes("/ts"))) return bad(Code.BAD_REQUEST, "ts 非法");
  if (!isKnownOp(op)) return bad(Code.UNSUPPORTED, "未知或未宣告的操作");
  const names = floatNamesOf(floatPaths.filter((p) => p.startsWith("/args/")));
  const fault = validateArgs(op, value.args, names);
  if (fault) return bad(fault.code, fault.reason);
  return { kind: "ok", req: value as unknown as Request, floatNames: names };
}

function isU32OrBig(v: unknown): boolean {
  return typeof v === "number" && Number.isInteger(v) && v >= 0 && v <= Number.MAX_SAFE_INTEGER;
}

// ---- 服务器侧：解析应答 / 事件 ----
export type ParsedResponse = { ok: true; resp: Response } | { ok: false; reason: string; id?: number };

export function parseResponse(bytes: Uint8Array | string): ParsedResponse {
  let value: unknown;
  let floatPaths: string[];
  try {
    ({ value, floatPaths } = parseStrict(bytes));
  } catch (e) {
    return { ok: false, reason: e instanceof JsonError ? e.message : "JSON 非法" };
  }
  if (!isObject(value)) return { ok: false, reason: "非对象" };
  const id = isU32(value.id) ? value.id : undefined;
  if (floatPaths.some((p) => INT_NAMES.has(p.slice(p.lastIndexOf("/") + 1)))) return { ok: false, reason: "整数字段写成小数", id };
  if (value.v !== 1 || id === undefined || !isU32(value.code) || typeof value.msg !== "string" || !isObject(value.data)) {
    return { ok: false, reason: "信封字段缺失或类型错误", id };
  }
  return { ok: true, resp: value as unknown as Response };
}

export interface ParsedEvent {
  ok: boolean;
  reason?: string;
  payload?: Record<string, unknown>;
}
/** 解析事件/在线/遥测载荷（仅做严格 JSON 与整数词法检查；结构由 Schema 校验）。 */
export function parseObject(bytes: Uint8Array | string): ParsedEvent {
  try {
    const { value, floatPaths } = parseStrict(bytes);
    if (!isObject(value)) return { ok: false, reason: "非对象" };
    if (floatPaths.some((p) => INT_NAMES.has(p.slice(p.lastIndexOf("/") + 1)))) return { ok: false, reason: "整数字段写成小数" };
    return { ok: true, payload: value };
  } catch (e) {
    return { ok: false, reason: e instanceof JsonError ? e.message : "JSON 非法" };
  }
}
