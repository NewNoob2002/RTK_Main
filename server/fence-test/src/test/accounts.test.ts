// 设备 MQTT 账户：fence-svc API → 真实 account_service.py 子进程 → 临时密码文件。
import { spawn, type ChildProcess } from "node:child_process";
import { pbkdf2Sync } from "node:crypto";
import { mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { afterAll, beforeAll, beforeEach, describe, expect, it } from "vitest";
import { accountsCsv, parseSnList } from "../../web/src/accounts.js";
import { startRig, type Rig } from "./harness.js";

const TOKEN = "test-account-token-0123456789";
const SEED = "backend:$7$x\nfence-svc:$7$y\nOLD001:$7$z\n";
let dir: string;
let child: ChildProcess;
let rig: Rig;
let output = "";
const file = (name: string): string => path.join(dir, name);
const passwd = (): Map<string, string> =>
  new Map(readFileSync(file("passwd"), "utf8").trim().split("\n").map((l) => [l.slice(0, l.indexOf(":")), l.slice(l.indexOf(":") + 1)]));

function verify(digest: string, password: string): boolean {
  const [, kind, iterations, salt, hash] = digest.split("$");
  return kind === "7" && pbkdf2Sync(password, Buffer.from(salt, "base64"), Number(iterations), 64, "sha512").toString("base64") === hash;
}

beforeAll(async () => {
  dir = mkdtempSync(path.join(tmpdir(), "fence-acc-"));
  writeFileSync(file("passwd"), SEED, { mode: 0o600 });
  writeFileSync(file("acl"), "pattern read p2/%u/req\nuser backend\ntopic read p2/+/evt\nuser fence-svc\n");
  writeFileSync(file("ca.pem"), "TEST-CA\n");
  // 重载命令：存在 fail 文件时失败，否则追加一行计数。
  writeFileSync(file("reload.sh"), `[ ! -e "${file("fail")}" ] && echo x >> "${file("reloads")}"\n`);
  child = spawn("python3", ["-I", path.resolve("accounts/account_service.py")], {
    env: {
      PATH: process.env.PATH,
      ACCOUNTS_TOKEN: TOKEN,
      ACCOUNTS_PASSWD: file("passwd"),
      ACCOUNTS_ACL: file("acl"),
      ACCOUNTS_CA: file("ca.pem"),
      ACCOUNTS_RELOAD: `sh ${file("reload.sh")}`,
      ACCOUNTS_PORT: "0",
    },
  });
  const url = await new Promise<string>((resolve, reject) => {
    const collect = (b: Buffer): void => {
      output += String(b);
      const m = /listening (\S+)/.exec(output);
      if (m) resolve(`http://${m[1]}`);
    };
    child.stdout!.on("data", collect);
    child.stderr!.on("data", collect);
    child.once("exit", () => reject(new Error(output)));
  });
  rig = await startRig({ sns: [], env: { ACCOUNT_SVC_URL: url, ACCOUNT_SVC_TOKEN: TOKEN, DEVICE_MQTT_HOST: "broker.test" } });
});
afterAll(async () => {
  await rig?.stop();
  child?.kill();
  rmSync(dir, { recursive: true, force: true });
});
beforeEach(() => {
  writeFileSync(file("passwd"), SEED);
  rmSync(file("fail"), { force: true });
  rmSync(file("reloads"), { force: true });
});

describe("设备 MQTT 账户", () => {
  it("列表隐藏后端账户，并返回接入信息与 CA", async () => {
    const r = await rig.http.get("/api/accounts");
    expect(r.body).toEqual({ configured: true, host: "broker.test", port: 8883, cert_lab: false, accounts: ["OLD001"] });
    const ca = await rig.http.get("/api/accounts/ca");
    expect([ca.status, ca.text]).toEqual([200, "TEST-CA\n"]);
  });

  it("批量创建：密码可用、格式适合手机 App、只重载一次、保留原有账户与 0600 权限", async () => {
    const r = await rig.http.post("/api/accounts", { sns: ["1826M0001", "202061126"] });
    expect(r.status).toBe(201);
    expect(r.headers.get("cache-control")).toBe("no-store");
    const db = passwd();
    expect([...db.keys()]).toEqual(["backend", "fence-svc", "OLD001", "1826M0001", "202061126"]);
    for (const a of r.body.accounts) {
      expect(a.password).toMatch(/^[a-z][a-z2-9]{14}$/);
      expect(verify(db.get(a.sn)!, a.password)).toBe(true);
      expect(output + rig.logs.join("\n")).not.toContain(a.password);
    }
    expect(readFileSync(file("reloads"), "utf8")).toBe("x\n");
    expect(statSync(file("passwd")).mode & 0o777).toBe(0o600);
    expect(readdirSync(dir).filter((f) => f.startsWith(".passwd-"))).toEqual([]);
  });

  it.each([
    [["OK1", "backend"], 400, "reserved-sn"],
    [["fence-svc"], 400, "reserved-sn"],
    [["me"], 400, "reserved-sn"],
    [["OK1", "OLD001"], 409, "account-exists"],
    [["OK1", "OK1"], 400, "invalid"],
    [["a:b"], 400, "invalid-sn"],
    [["a\nbackend"], 400, "invalid-sn"],
    [["OK1\n"], 400, "invalid-sn"],
    [["-x"], 400, "invalid-sn"],
    [["x".repeat(64)], 400, "invalid-sn"],
    [[1], 400, "invalid-sn"],
    [[], 400, "invalid"],
    ["OK1", 400, "invalid"],
    [Array.from({ length: 201 }, (_, i) => `S${i}`), 400, "invalid"],
  ])("拒绝 %j 时整批不写入", async (sns, status, error) => {
    const r = await rig.http.post("/api/accounts", { sns });
    expect([r.status, r.body.error]).toEqual([status, error]);
    expect(readFileSync(file("passwd"), "utf8")).toBe(SEED);
  });

  it("重置与删除只作用于已有设备账户", async () => {
    const before = passwd().get("OLD001");
    const r = await rig.http.post("/api/accounts/OLD001/reset");
    expect(r.status).toBe(200);
    expect(passwd().get("OLD001")).not.toBe(before);
    expect(verify(passwd().get("OLD001")!, r.body.accounts[0].password)).toBe(true);
    expect((await rig.http.del("/api/accounts/OLD001")).status).toBe(200);
    expect([...passwd().keys()]).toEqual(["backend", "fence-svc"]);
    expect((await rig.http.del("/api/accounts/OLD001")).status).toBe(404);
    expect((await rig.http.post("/api/accounts/OLD001/reset")).status).toBe(404);
    expect((await rig.http.post("/api/accounts/fence-svc/reset")).body.error).toBe("reserved-sn");
    expect((await rig.http.del("/api/accounts/backend")).body.error).toBe("reserved-sn");
  });

  it("broker 重载失败时还原密码文件", async () => {
    writeFileSync(file("fail"), "");
    const r = await rig.http.post("/api/accounts", { sns: ["NEW1"] });
    expect([r.status, r.body.error]).toEqual([502, "broker-reload-failed"]);
    expect(readFileSync(file("passwd"), "utf8")).toBe(SEED);
  });

  it("未登录一律 401；跨源写入被拒", async () => {
    const cookie = rig.http.cookie;
    rig.http.cookie = "";
    expect((await rig.http.get("/api/accounts")).status).toBe(401);
    expect((await rig.http.post("/api/accounts", { sns: ["X1"] })).status).toBe(401);
    rig.http.cookie = cookie;
    expect((await rig.http.req("POST", "/api/accounts", { sns: ["X1"] }, { Origin: "https://evil.test" })).status).toBe(403);
    expect(readFileSync(file("passwd"), "utf8")).toBe(SEED);
  });

  it("账户服务自身拒绝错误令牌，且 fence-svc 不把它当作登录失效", async () => {
    const good = rig.app.cfg.accountSvcToken;
    expect((await fetch(`${rig.app.cfg.accountSvcUrl}/accounts`)).status).toBe(401);
    rig.app.cfg.accountSvcToken = "wrong-token-000000000";
    const r = await rig.http.get("/api/accounts");
    rig.app.cfg.accountSvcToken = good;
    expect([r.status, r.body.error]).toEqual([502, "accounts-unauthorized"]);
  });

  it("未配置时关闭功能，服务不可达时返回 502", async () => {
    const url = rig.app.cfg.accountSvcUrl;
    rig.app.cfg.accountSvcUrl = "http://127.0.0.1:1";
    const down = await rig.http.get("/api/accounts");
    rig.app.cfg.accountSvcUrl = undefined;
    const off = await rig.http.get("/api/accounts");
    const write = await rig.http.post("/api/accounts", { sns: ["X1"] });
    rig.app.cfg.accountSvcUrl = url;
    expect([down.status, off.body, write.status]).toEqual([502, { configured: false }, 503]);
  });
});

describe("批量输入与 CSV", () => {
  it("SN 列表支持换行、逗号与空白并去重", () => {
    expect(parseSnList(" A1\r\nA2, A3，A1\t\n")).toEqual(["A1", "A2", "A3"]);
  });
  it("CSV 带 BOM 与表头", () => {
    expect(accountsCsv([{ sn: "A1", password: "p" }], "h", 8883)).toBe("\uFEFFSN,MQTT 用户名,MQTT 密码,地址,端口\r\nA1,A1,p,h,8883\r\n");
  });
});
