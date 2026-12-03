// 单账户认证：会话令牌仅存内存（重启后需重新登录）；登录按来源 IP 限速；比较用定长哈希 + timingSafeEqual。
import { createHash, randomBytes, timingSafeEqual } from "node:crypto";
import type { IncomingMessage } from "node:http";
import type { Config } from "./config.js";

const sha = (s: string): Buffer => createHash("sha256").update(s).digest();

interface Session {
  user: string;
  expires: number;
  ip: string;
}
interface Attempt {
  fails: number;
  windowStart: number;
}

export type LoginResult = { ok: true; token: string; user: string } | { ok: false; status: 401 | 429; retryAfterSec?: number };

export class Auth {
  private readonly sessions = new Map<string, Session>();
  private readonly attempts = new Map<string, Attempt>();

  constructor(
    private readonly cfg: Pick<Config, "adminUser" | "adminPassword" | "sessionTtlMs" | "loginMaxFails" | "loginWindowMs" | "cookieName" | "cookieSecure">,
    private readonly now: () => number = Date.now,
  ) {}

  /** 登录；失败次数超限后窗口内一律 429（含正确口令，避免作为口令判定的旁路）。 */
  login(ip: string, user: unknown, password: unknown): LoginResult {
    const t = this.now();
    this.gc(t);
    let a = this.attempts.get(ip);
    if (a && t - a.windowStart >= this.cfg.loginWindowMs) (this.attempts.delete(ip), (a = undefined));
    if (a && a.fails >= this.cfg.loginMaxFails) return { ok: false, status: 429, retryAfterSec: Math.max(1, Math.ceil((a.windowStart + this.cfg.loginWindowMs - t) / 1000)) };
    const okUser = typeof user === "string" && timingSafeEqual(sha(user), sha(this.cfg.adminUser));
    const okPass = typeof password === "string" && timingSafeEqual(sha(password), sha(this.cfg.adminPassword));
    if (!(okUser && okPass)) {
      if (!a) this.attempts.set(ip, (a = { fails: 0, windowStart: t }));
      a.fails++;
      return { ok: false, status: 401 };
    }
    this.attempts.delete(ip);
    const token = randomBytes(32).toString("base64url");
    this.sessions.set(token, { user: this.cfg.adminUser, expires: t + this.cfg.sessionTtlMs, ip });
    return { ok: true, token, user: this.cfg.adminUser };
  }

  verify(token: string | undefined): Session | undefined {
    if (!token) return undefined;
    const s = this.sessions.get(token);
    if (!s) return undefined;
    if (this.now() >= s.expires) {
      this.sessions.delete(token);
      return undefined;
    }
    return s;
  }
  logout(token: string | undefined): void {
    if (token) this.sessions.delete(token);
  }

  private gc(t: number): void {
    if (this.sessions.size > 1000) for (const [k, s] of this.sessions) if (t >= s.expires) this.sessions.delete(k);
    if (this.attempts.size > 10_000) for (const [k, a] of this.attempts) if (t - a.windowStart >= this.cfg.loginWindowMs) this.attempts.delete(k);
  }

  tokenFromRequest(req: IncomingMessage): string | undefined {
    const h = req.headers.cookie;
    if (!h) return undefined;
    for (const part of h.split(";")) {
      const i = part.indexOf("=");
      if (i > 0 && part.slice(0, i).trim() === this.cfg.cookieName) return part.slice(i + 1).trim();
    }
    return undefined;
  }

  sessionFor(req: IncomingMessage): Session | undefined {
    return this.verify(this.tokenFromRequest(req));
  }

  /** Set-Cookie：HttpOnly + SameSite=Strict（+Secure）。令牌为 base64url，无需转义。 */
  setCookie(token: string): string {
    const maxAge = Math.floor(this.cfg.sessionTtlMs / 1000);
    return `${this.cfg.cookieName}=${token}; Path=/; HttpOnly; SameSite=Strict; Max-Age=${maxAge}${this.cfg.cookieSecure ? "; Secure" : ""}`;
  }
  clearCookie(): string {
    return `${this.cfg.cookieName}=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0${this.cfg.cookieSecure ? "; Secure" : ""}`;
  }
}
