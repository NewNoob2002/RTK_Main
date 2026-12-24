// 设备 MQTT 账户服务（accounts/account_service.py）客户端。密码只随创建/重置应答透传给管理员，不落库、不写日志。
import type { Config } from "./config.js";
import { HttpError } from "./manager.js";

export interface IssuedAccount {
  sn: string;
  password: string;
}

export class AccountClient {
  constructor(private readonly cfg: Pick<Config, "accountSvcUrl" | "accountSvcToken">) {}

  get configured(): boolean {
    return !!this.cfg.accountSvcUrl && !!this.cfg.accountSvcToken;
  }

  async list(): Promise<string[]> {
    return ((await (await this.call("GET", "/accounts")).json()) as { accounts: string[] }).accounts;
  }
  async create(sns: unknown): Promise<IssuedAccount[]> {
    return ((await (await this.call("POST", "/accounts", { sns })).json()) as { accounts: IssuedAccount[] }).accounts;
  }
  async reset(sn: string): Promise<IssuedAccount[]> {
    return ((await (await this.call("POST", "/reset", { sn })).json()) as { accounts: IssuedAccount[] }).accounts;
  }
  async remove(sn: string): Promise<void> {
    await this.call("POST", "/delete", { sn });
  }
  async ca(): Promise<string> {
    return (await this.call("GET", "/ca")).text();
  }

  private async call(method: string, path: string, body?: unknown): Promise<Response> {
    if (!this.configured) throw new HttpError(503, "accounts-not-configured", "未配置设备账户服务");
    let r: Response;
    try {
      r = await fetch(this.cfg.accountSvcUrl + path, {
        method,
        headers: { Authorization: `Bearer ${this.cfg.accountSvcToken}`, "Content-Type": "application/json" },
        body: body === undefined ? undefined : JSON.stringify(body),
        signal: AbortSignal.timeout(30_000),
      });
    } catch {
      const hint = method === "GET" ? "" : "，操作结果未知，请刷新后确认；密码未显示的账户可重置密码";
      throw new HttpError(502, "accounts-unreachable", `无法连接设备账户服务${hint}`);
    }
    if (r.ok) return r;
    const e = (await r.json().catch(() => ({}))) as { error?: string; message?: string };
    // 令牌错误属于服务端配置问题，不能以 401 透传，否则前端会误判为登录失效。
    if (r.status === 401) throw new HttpError(502, "accounts-unauthorized", "设备账户服务拒绝了令牌，请检查 ACCOUNT_SVC_TOKEN");
    throw new HttpError(r.status, e.error ?? "accounts-error", e.message ?? `设备账户服务返回 HTTP ${r.status}`);
  }
}
