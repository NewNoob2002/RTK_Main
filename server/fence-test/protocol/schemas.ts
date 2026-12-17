// 直接加载 S0 冻结的 Draft-07 Schema（不复制、不改写）并提供按定义名取校验器的接口。
// Schema 目录解析顺序：显式参数 → 环境变量 FENCE_SPEC_DIR → <包>/spec（容器内）→ 仓库内 RTK_main/docs/protocol/mqtt。
import { existsSync, readFileSync, readdirSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { Ajv, type ValidateFunction, type ErrorObject } from "ajv";
import { parseStrict } from "./json.js";

export const SCHEMA_BASE = "https://rtk.invalid/mqtt/v1/";

export function resolveSpecDir(explicit?: string): string {
  const here = path.dirname(fileURLToPath(import.meta.url));
  const cands = [
    explicit,
    process.env.FENCE_SPEC_DIR,
    path.resolve(here, "../spec"),
    path.resolve(here, "../../spec"),
    path.resolve(here, "../../RTK_main/docs/protocol/mqtt"),
    path.resolve(here, "../../../RTK_main/docs/protocol/mqtt"),
    path.resolve(here, "../../../../RTK_main/docs/protocol/mqtt"),
  ].filter((x): x is string => !!x);
  for (const c of cands) if (existsSync(path.join(c, "schema", "operations.json"))) return c;
  throw new Error(`找不到 S0 规范目录（尝试：${cands.join(", ")}）；请设置 FENCE_SPEC_DIR`);
}

type SchemaFile = "common" | "operations" | "messages" | "ca3" | "v1_1" | "cfg";

const CFG_RESPONSE: Readonly<Record<string, string>> = {
  "cfg.keys": "keys_response",
  "cfg.get": "get_response",
  "cfg.set": "set_response",
};

export interface SchemaError {
  path: string;
  message: string;
}

export class Schemas {
  private readonly ajv: Ajv;
  private readonly cache = new Map<string, ValidateFunction>();
  readonly specDir: string;

  constructor(specDir?: string) {
    this.specDir = resolveSpecDir(specDir);
    this.ajv = new Ajv({ strict: false, allErrors: false, validateFormats: false });
    const dir = path.join(this.specDir, "schema");
    for (const f of readdirSync(dir).filter((x) => x.endsWith(".json")).sort()) {
      const schema = parseStrict(readFileSync(path.join(dir, f), "utf8")).value as object;
      this.ajv.addSchema(schema);
    }
    const ca3Schema = path.join(this.specDir, "ca3", "ca3.json");
    if (existsSync(ca3Schema)) {
      this.ajv.addSchema(parseStrict(readFileSync(ca3Schema, "utf8")).value as object);
    }
    // G6 远程配置（cfg.keys/get/set）定义在 cfg/cfg.json；缺载会让 cfg.* 应答校验抛异常而被整条丢弃。
    const cfgSchema = path.join(this.specDir, "cfg", "cfg.json");
    if (existsSync(cfgSchema)) {
      this.ajv.addSchema(parseStrict(readFileSync(cfgSchema, "utf8")).value as object);
    }
    const v11Schema = path.join(this.specDir, "v1_1", "v1_1.json");
    this.ajv.addSchema(parseStrict(readFileSync(v11Schema, "utf8")).value as object);
  }

  /** file: common | operations | messages | ca3 | v1_1；definition 省略则校验根 Schema。 */
  validator(file: SchemaFile, definition?: string): ValidateFunction {
    const key = `${file}#${definition ?? ""}`;
    let v = this.cache.get(key);
    if (!v) {
      const id = `${SCHEMA_BASE}${file}.json` + (definition ? `#/definitions/${definition}` : "");
      v = this.ajv.getSchema(id);
      if (!v) throw new Error(`未知 Schema 定义 ${id}`);
      this.cache.set(key, v);
    }
    return v;
  }

  check(file: SchemaFile, definition: string | undefined, value: unknown): SchemaError[] {
    const v = this.validator(file, definition);
    if (v(value)) return [];
    return (v.errors ?? []).map((e: ErrorObject) => ({ path: e.instancePath, message: `${e.keyword}: ${e.message ?? ""}` }));
  }

  private requestDefinition(op: string): [SchemaFile, string] {
    if (op === "alarm.profile.list" || op === "alarm.remote") return ["v1_1", `${op}.request`];
    if (op === "cfg.ca.get" || op === "cfg.ca.set" || op === "cfg.ca.reset") return ["ca3", "request"];
    if (CFG_RESPONSE[op]) return ["cfg", "request"];
    return ["operations", `${op}.request`];
  }

  checkRequest(op: string, req: unknown): SchemaError[] {
    return this.check(...this.requestDefinition(op), req);
  }

  /** 应答校验：成功应答用 `<op>.response`（或 CA3 扩展定义），错误应答用 common#error；码 9 另校验冲突形态。 */
  checkResponse(op: string, resp: unknown): SchemaError[] {
    const code = (resp as { code?: unknown } | null)?.code;
    if (code === 0) {
      if (op === "cfg.ca.get") return this.check("ca3", "get_response", resp);
      if (op === "cfg.ca.set") return this.check("ca3", "set_response", resp);
      if (op === "cfg.ca.reset") return this.check("ca3", "reset_response", resp);
      if (op === "dev.status" || op === "alarm.profile.list" || op === "alarm.remote") {
        return this.check("v1_1", `${op}.response`, resp);
      }
      const cfgDef = CFG_RESPONSE[op];
      if (cfgDef) return this.check("cfg", cfgDef, resp);
      return this.check("operations", `${op}.response`, resp);
    }
    const errs = this.check("common", "error", resp);
    // cfg.* 冲突应答带 cfg_rev，不属于 fence/profile 冲突形态。
    if (code === 9 && !CFG_RESPONSE[op]) {
      const kind = op.startsWith("alarm.") ? "profile" : op.startsWith("fence.sync.") ? "set" : "slot";
      errs.push(...this.check("operations", `conflict.${kind}`, resp));
    }
    return errs;
  }

  /** 事件载荷校验：S0 messages 联合 + CA3 dev.ca 扩展事件。 */
  checkEvent(evt: unknown): SchemaError[] {
    if (typeof evt === "object" && evt !== null && (evt as { evt?: unknown }).evt === "dev.ca") {
      return this.check("ca3", "event", evt);
    }
    return this.check("messages", undefined, evt);
  }

  hasOperation(op: string): boolean {
    try {
      this.validator(...this.requestDefinition(op));
      return true;
    } catch {
      return false;
    }
  }
}

let shared: Schemas | undefined;
export function sharedSchemas(): Schemas {
  return (shared ??= new Schemas());
}
