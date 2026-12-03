// 线路 JSON 严格解析（S0 v1.0 §3）：UTF-8 无 BOM、拒绝重复键（含转义后等价的键）、
// 记录哪些数字在词法上写成了小数/指数（线路上整数字段禁止 1.0 / 1e3 写法）。
// 纯函数，无 I/O，可在服务端、模拟器、一致性工具中共用。

export class JsonError extends Error {
  constructor(message: string) {
    super(message);
    this.name = "JsonError";
  }
}

export interface ParsedJson {
  value: unknown;
  /** 词法上带小数点或指数的数字所在位置（JSON Pointer 风格，如 `/position/lat`） */
  floatPaths: string[];
}

const MAX_DEPTH = 32;
const NUMBER_RE = /^-?(?:0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$/;
const utf8 = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true });

function hasLoneSurrogate(s: string): boolean {
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    if (c >= 0xd800 && c <= 0xdbff) {
      const n = s.charCodeAt(i + 1);
      if (n >= 0xdc00 && n <= 0xdfff) i++;
      else return true;
    } else if (c >= 0xdc00 && c <= 0xdfff) return true;
  }
  return false;
}

class Parser {
  private i = 0;
  readonly floatPaths: string[] = [];
  constructor(private readonly s: string) {}

  parse(): unknown {
    this.ws();
    const v = this.value(0, "");
    this.ws();
    if (this.i !== this.s.length) throw new JsonError(`多余内容 @${this.i}`);
    return v;
  }

  private ws(): void {
    while (this.i < this.s.length) {
      const c = this.s[this.i];
      if (c === " " || c === "\t" || c === "\n" || c === "\r") this.i++;
      else break;
    }
  }

  private value(depth: number, path: string): unknown {
    if (depth > MAX_DEPTH) throw new JsonError("嵌套过深");
    const c = this.s[this.i];
    if (c === "{") return this.object(depth, path);
    if (c === "[") return this.array(depth, path);
    if (c === '"') return this.string();
    if (c === "t") return this.lit("true", true);
    if (c === "f") return this.lit("false", false);
    if (c === "n") return this.lit("null", null);
    return this.number(path);
  }

  private lit<T>(word: string, v: T): T {
    if (this.s.startsWith(word, this.i)) {
      this.i += word.length;
      return v;
    }
    throw new JsonError(`非法字面量 @${this.i}`);
  }

  private number(path: string): number {
    const start = this.i;
    while (this.i < this.s.length && /[-+0-9.eE]/.test(this.s[this.i])) this.i++;
    const tok = this.s.slice(start, this.i);
    const m = NUMBER_RE.exec(tok);
    if (!m) throw new JsonError(`非法数字 @${start}`);
    if (m[1] !== undefined || m[2] !== undefined) this.floatPaths.push(path);
    const n = Number(tok);
    if (!Number.isFinite(n)) throw new JsonError("数字溢出");
    return n;
  }

  private string(): string {
    this.i++; // 起始引号
    let out = "";
    for (;;) {
      if (this.i >= this.s.length) throw new JsonError("字符串未结束");
      const c = this.s[this.i++];
      if (c === '"') break;
      if (c.charCodeAt(0) < 0x20) throw new JsonError("字符串含控制字符");
      if (c !== "\\") {
        out += c;
        continue;
      }
      const e = this.s[this.i++];
      switch (e) {
        case '"': out += '"'; break;
        case "\\": out += "\\"; break;
        case "/": out += "/"; break;
        case "b": out += "\b"; break;
        case "f": out += "\f"; break;
        case "n": out += "\n"; break;
        case "r": out += "\r"; break;
        case "t": out += "\t"; break;
        case "u": {
          const hex = this.s.slice(this.i, this.i + 4);
          if (!/^[0-9a-fA-F]{4}$/.test(hex)) throw new JsonError("非法 \\u 转义");
          out += String.fromCharCode(parseInt(hex, 16));
          this.i += 4;
          break;
        }
        default:
          throw new JsonError("非法转义");
      }
    }
    if (hasLoneSurrogate(out)) throw new JsonError("字符串含孤立代理项");
    return out;
  }

  private array(depth: number, path: string): unknown[] {
    this.i++;
    const arr: unknown[] = [];
    this.ws();
    if (this.s[this.i] === "]") {
      this.i++;
      return arr;
    }
    for (;;) {
      this.ws();
      arr.push(this.value(depth + 1, `${path}/${arr.length}`));
      this.ws();
      const c = this.s[this.i++];
      if (c === "]") return arr;
      if (c !== ",") throw new JsonError("数组分隔符错误");
    }
  }

  private object(depth: number, path: string): Record<string, unknown> {
    this.i++;
    const obj: Record<string, unknown> = {};
    const seen = new Set<string>();
    this.ws();
    if (this.s[this.i] === "}") {
      this.i++;
      return obj;
    }
    for (;;) {
      this.ws();
      if (this.s[this.i] !== '"') throw new JsonError("对象键必须是字符串");
      const key = this.string();
      if (seen.has(key)) throw new JsonError(`重复键 ${key}`);
      seen.add(key);
      this.ws();
      if (this.s[this.i++] !== ":") throw new JsonError("缺少冒号");
      this.ws();
      const v = this.value(depth + 1, `${path}/${key}`);
      // `__proto__` 必须按自有属性写入，避免原型污染
      Object.defineProperty(obj, key, { value: v, enumerable: true, writable: true, configurable: true });
      this.ws();
      const c = this.s[this.i++];
      if (c === "}") return obj;
      if (c !== ",") throw new JsonError("对象分隔符错误");
    }
  }
}

/** 严格解析 UTF-8 JSON（Buffer 或字符串）。失败抛 JsonError。 */
export function parseStrict(input: Uint8Array | string): ParsedJson {
  let text: string;
  if (typeof input === "string") text = input;
  else {
    try {
      text = utf8.decode(input);
    } catch {
      throw new JsonError("非法 UTF-8");
    }
  }
  const p = new Parser(text);
  const value = p.parse();
  return { value, floatPaths: p.floatPaths };
}

/** 是否对象（非 null、非数组）。 */
export function isObject(v: unknown): v is Record<string, unknown> {
  return typeof v === "object" && v !== null && !Array.isArray(v);
}

/** 线路 JSON 序列化（紧凑）；NaN/Infinity 不可序列化。 */
export function stringifyWire(v: unknown): string {
  return JSON.stringify(v);
}

/** payload 字节数（UTF-8，整个 MQTT payload）。 */
export function byteLength(v: string | Uint8Array): number {
  return typeof v === "string" ? Buffer.byteLength(v, "utf8") : v.length;
}
