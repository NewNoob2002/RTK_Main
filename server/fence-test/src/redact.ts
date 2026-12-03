// 凭证打码：日志、流水、导出、配置回显一律经此处理，防止 MQTT 口令 / 会话令牌 / 管理员口令泄漏。
const SENSITIVE_KEY = /pass(word)?|secret|token|cookie|authorization|credential|api[-_]?key/i;

/** 打码 URL 中的 user:pass@，保留用户名首字符以便辨认。 */
export function redactUrl(u: string): string {
  return u.replace(/(\b[a-z][a-z0-9+.-]*:\/\/)([^\s/@:]*):([^\s/@]*)@/gi, (_m, scheme: string, user: string) => `${scheme}${user ? user.slice(0, 1) + "***" : ""}:***@`);
}

/** 自由文本打码：URL 内嵌凭证、`password=xxx`、`Bearer xxx`、`Cookie: fsid=xxx`。 */
export function redactText(s: string, secrets: readonly string[] = []): string {
  let out = redactUrl(s);
  out = out.replace(/((?:pass(?:word)?|pwd|secret|token|api[-_]?key)["']?\s*[=:]\s*["']?)([^\s"',;&}]+)/gi, "$1***");
  out = out.replace(/(Bearer\s+)[A-Za-z0-9._~+/=-]+/gi, "$1***");
  out = out.replace(/((?:fsid|session)=)[A-Za-z0-9._~%-]+/gi, "$1***");
  for (const sec of secrets) if (sec.length >= 4) out = out.split(sec).join("***");
  return out;
}

/** 深度打码对象：敏感键的值替换为 "***"，字符串值再做文本打码。 */
export function redactValue<T>(v: T, secrets: readonly string[] = [], depth = 0): T {
  if (depth > 8) return "[深度截断]" as unknown as T;
  if (typeof v === "string") return redactText(v, secrets) as unknown as T;
  if (Array.isArray(v)) return v.map((x) => redactValue(x, secrets, depth + 1)) as unknown as T;
  if (v && typeof v === "object") {
    const o: Record<string, unknown> = {};
    for (const [k, x] of Object.entries(v)) o[k] = SENSITIVE_KEY.test(k) && x !== null && x !== undefined && x !== "" ? "***" : redactValue(x, secrets, depth + 1);
    return o as T;
  }
  return v;
}
