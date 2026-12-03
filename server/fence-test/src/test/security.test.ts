import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { demoView } from "../../sim/fleet.js";
import { Http, startRig, waitSynced, type Rig } from "./harness.js";

const SN = "SN000001";
let rig: Rig;
beforeAll(async () => {
  rig = await startRig({ sns: [SN], env: { ADMIN_PASSWORD: "S3cret-Passw0rd", MQTT_USERNAME: "fence", MQTT_PASSWORD: "mqtt-Sup3rSecret", LOGIN_MAX_FAILS: "4" }, login: false });
});
afterAll(async () => rig?.stop());

const ENDPOINTS: Array<[string, string]> = [
  ["GET", "/api/me"], ["GET", "/api/config"], ["GET", "/api/devices"], [`GET`, `/api/devices/${SN}`], [`GET`, `/api/devices/${SN}/fences`],
  ["PUT", `/api/devices/${SN}/fences/0`], ["PATCH", `/api/devices/${SN}/fences/0`], ["DELETE", `/api/devices/${SN}/fences/0`],
  ["POST", `/api/devices/${SN}/batch`], ["GET", `/api/devices/${SN}/profiles`], ["PUT", `/api/devices/${SN}/profiles/0`],
  ["POST", `/api/devices/${SN}/reconcile`], ["POST", `/api/devices/${SN}/reset`], ["POST", `/api/devices/${SN}/op`],
  ["GET", "/api/queue"], ["DELETE", "/api/queue/1"], ["GET", "/api/conflicts"], ["POST", "/api/conflicts/1/resolve"],
  ["GET", "/api/events"], ["GET", "/api/mqtt-log"], ["GET", "/api/mqtt-log/export?format=csv"], ["POST", "/api/logout"],
  ["GET", "/api/nonexistent"], ["GET", "/api"],
];

describe("未登录一律 401", () => {
  it.each(ENDPOINTS)("%s %s", async (m, p) => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    const r = await h.req(m, p, m === "GET" || m === "DELETE" ? undefined : {});
    expect(r.status).toBe(401);
    expect(r.body.error).toBe("unauthorized");
  });
  it("伪造/空 Cookie 同样 401", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    h.cookie = "fsid=forged";
    expect((await h.get("/api/devices")).status).toBe(401);
  });
  it("/healthz 与静态页面不需要登录", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    expect((await h.get("/healthz")).status).toBe(200);
  });
  it("WebSocket 未登录被拒", async () => {
    const { WebSocket } = await import("ws");
    const ws = new WebSocket(`ws://127.0.0.1:${rig.app.port}/ws`);
    const r = await new Promise<string>((res) => {
      ws.on("unexpected-response", (_q, x) => res(String(x.statusCode)));
      ws.on("open", () => res("open"));
      ws.on("error", () => undefined);
    });
    expect(r).toBe("401");
  });
});

describe("登录与会话", () => {
  it("Cookie 属性：HttpOnly + SameSite=Strict + Path=/", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    const r = await h.req("POST", "/api/login", { username: "admin", password: "S3cret-Passw0rd" });
    expect(r.status).toBe(200);
    const sc = r.headers.get("set-cookie") ?? "";
    expect(sc).toMatch(/HttpOnly/i);
    expect(sc).toMatch(/SameSite=Strict/i);
    expect(sc).toMatch(/Path=\//);
    expect(r.text).not.toContain("S3cret");
  });
  it("默认 admin/admin 在改密后无效；错误凭证 401", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    expect(await h.login("admin", "admin")).toBe(401);
  });
  it("登录限速：连续失败后 429（即使口令正确）+ Retry-After", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    let last = 0;
    for (let i = 0; i < 6; i++) last = await h.login("admin", "wrong" + i);
    expect(last).toBe(429);
    const r = await h.req("POST", "/api/login", { username: "admin", password: "S3cret-Passw0rd" });
    expect(r.status).toBe(429);
    expect(r.headers.get("retry-after")).toBeTruthy();
  });
  it("跨源 POST 被 403 拒绝（CSRF）", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    const r = await h.req("POST", "/api/logout", {}, { Origin: "https://evil.example" });
    expect(r.status).toBe(403);
  });
  it("安全响应头", async () => {
    const h = new Http(`http://127.0.0.1:${rig.app.port}`);
    const r = await h.get("/healthz");
    expect(r.headers.get("x-content-type-options")).toBe("nosniff");
    expect(r.headers.get("content-security-policy")).toContain("script-src 'self'");
    expect(r.headers.get("x-frame-options")).toBe("DENY");
  });
});

describe("登录后：凭证打码与 XSS", () => {
  let h: Http;
  beforeAll(async () => {
    // 新 IP 无法模拟；限速以 IP 计，重启一个独立 rig 登录
    await rig.stop();
    rig = await startRig({ sns: [SN], env: { ADMIN_PASSWORD: "S3cret-Passw0rd", MQTT_USERNAME: "fence", MQTT_PASSWORD: "mqtt-Sup3rSecret" }, login: false });
    h = new Http(`http://127.0.0.1:${rig.app.port}`);
    expect(await h.login("admin", "S3cret-Passw0rd")).toBe(200);
    await waitSynced({ ...rig, http: h } as Rig, SN);
  });

  it("/api/config 不含明文口令", async () => {
    const r = await h.get("/api/config");
    expect(r.text).not.toContain("S3cret-Passw0rd");
    expect(r.text).not.toContain("mqtt-Sup3rSecret");
    expect(r.body.adminPassword).toBe("***");
  });

  it("XSS 载荷作为围栏名原样存储，输出为 JSON（Content-Type 非 HTML）且 CSP 禁内联脚本", async () => {
    const evil = `<svg/onload=x>`;
    const r = await h.put(`/api/devices/${SN}/fences/9`, { ...demoView(evil, 31, 121) });
    expect(r.status).toBe(200);
    const d = await h.get(`/api/devices/${SN}`);
    expect(d.headers.get("content-type")).toContain("application/json");
    expect(d.body.slots[9].view.name).toBe(evil);
    expect((d.headers.get("content-security-policy") ?? "").match(/script-src [^;]*/)?.[0]).toBe("script-src 'self'");
  });

  it("MQTT 流水导出 CSV 防公式注入", async () => {
    await h.put(`/api/devices/${SN}/fences/8`, { ...demoView("=HYPERLINK(1)", 31, 121) });
    const r = await h.get(`/api/mqtt-log/export?format=csv&sn=${SN}`);
    expect(r.status).toBe(200);
    const cells = r.text.split(/\r?\n/).flatMap((l) => l.split(","));
    expect(cells.some((c) => /^[=+\-@]/.test(c.replace(/^"/, "")) && !c.startsWith("-") )).toBe(false);
  });

  it("日志与 MQTT 流水不含凭证", async () => {
    const log = await h.get(`/api/mqtt-log?limit=500`);
    expect(log.text).not.toContain("S3cret-Passw0rd");
    expect(log.text).not.toContain("mqtt-Sup3rSecret");
    expect(rig.logs.join("\n")).not.toContain("S3cret-Passw0rd");
    expect(rig.logs.join("\n")).not.toContain("mqtt-Sup3rSecret");
  });

  it("请求体限制与类型校验", async () => {
    expect((await h.req("PUT", `/api/devices/${SN}/fences/0`, "x".repeat(300_000), { "Content-Type": "application/json" })).status).toBe(413);
    expect((await h.req("PUT", `/api/devices/${SN}/fences/0`, "name=1", { "Content-Type": "text/plain" })).status).toBe(415);
    expect((await h.req("PUT", `/api/devices/${SN}/fences/0`, "{bad", { "Content-Type": "application/json" })).status).toBe(400);
  });

  it("SN 非法/路径穿越", async () => {
    expect((await h.get(`/api/devices/..%2f..%2fetc`)).status).toBe(400);
    const t = await h.get("/..%2f..%2fpackage.json");
    expect([400, 403, 404]).toContain(t.status);
  });

  it("登出后会话失效", async () => {
    expect((await h.post("/api/logout")).status).toBe(200);
    expect((await h.get("/api/devices")).status).toBe(401);
  });
});
