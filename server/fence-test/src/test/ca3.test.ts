// fence-svc CA3 集成测试：真实 aedes + fence-svc + CA3 模拟器，覆盖鉴权、本地预检、三目标查询、多页上传、MQTT 两段提交/回滚与 dev.ca 事件落库。
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { sha256Hex } from "../../protocol/ca3.js";
import { Http, startRig, until, waitSynced, type Rig } from "./harness.js";

const SN = "CA3DEV01";
let rig: Rig;
let certDir: string;
let ca1: string;
let ca2: string;
let leaf: string;

beforeAll(async () => {
  certDir = mkdtempSync(path.join(tmpdir(), "fence-ca3-int-"));
  const gen = (name: string, subj: string, ext: string) => {
    const key = path.join(certDir, `${name}.key`);
    const pem = path.join(certDir, `${name}.pem`);
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "365", "-subj", subj, "-addext", ext, "-keyout", key, "-out", pem], { stdio: "pipe" });
    return readFileSync(pem, "utf8");
  };
  ca1 = gen("ca1", "/CN=Int Root 1", "basicConstraints=critical,CA:TRUE");
  ca2 = gen("ca2", "/CN=Int Root 2", "basicConstraints=critical,CA:TRUE");
  leaf = gen("leaf", "/CN=Int Leaf", "basicConstraints=critical,CA:FALSE");

  rig = await startRig({
    sns: [SN],
    seed: false,
    fleet: { device: { ca3: { enabled: true, initial: { mqtt: ca1 }, trialAutoSettleMs: 30 } } },
  });
  await waitSynced(rig, SN);
});

afterAll(async () => {
  await rig?.stop();
  if (certDir) rmSync(certDir, { recursive: true, force: true });
});

describe("fence-svc CA3 REST & dev.ca 事件", () => {
  it("未登录访问 CA3 接口返回 401", async () => {
    const anon = new Http(`http://127.0.0.1:${rig.app.port}`);
    expect((await anon.post("/api/ca/inspect", { pem: ca1 })).status).toBe(401);
    expect((await anon.get(`/api/devices/${SN}/ca`)).status).toBe(401);
  });

  it("设备详情暴露 ca3_supported=true，且 GET /ca 返回三目标元数据", async () => {
    const detail = await rig.http.get(`/api/devices/${SN}`);
    expect(detail.status).toBe(200);
    expect(detail.body.ca3_supported).toBe(true);

    const all = await rig.http.get(`/api/devices/${SN}/ca`);
    expect(all.status).toBe(200);
    expect(all.body.supported).toBe(true);
    expect(all.body.targets.mqtt.data.state).toBe("valid");
    expect(all.body.targets.mqtt.data.cn).toBe("Int Root 1");
    expect(all.body.targets.mqtt.data.pending_sha256).toBeNull();
    expect(all.body.targets.ntrip.data.state).toBe("none");
    expect(all.body.targets.http.data.state).toBe("none");
  });

  it("POST /api/ca/inspect 预检 + http 上传/负向跳过预检/删除闭环", async () => {
    const ins = await rig.http.post("/api/ca/inspect", { pem: ca2 });
    expect(ins.status).toBe(200);
    expect(ins.body.ok).toBe(true);
    expect(ins.body.cn).toBe("Int Root 2");

    // 叶子证书默认被本地预检拦截（400）
    const blocked = await rig.http.post(`/api/devices/${SN}/ca/http`, { pem: leaf });
    expect(blocked.status).toBe(400);
    expect(blocked.body.code).toBe(65);

    // 跳过预检直发设备做负向联调 → 设备返回 65 CA_NOT_CA（HTTP 422）
    const neg = await rig.http.post(`/api/devices/${SN}/ca/http`, { pem: leaf, skip_precheck: true });
    expect(neg.status).toBe(422);
    expect(neg.body.code).toBe(65);

    // 正常多页上传到 http
    const up = await rig.http.post(`/api/devices/${SN}/ca/http`, { pem: ca2 });
    expect(up.status).toBe(200);
    expect(up.body.result.staged).toBe(false);
    expect(up.body.result.applied).toBe(true);
    expect(up.body.pages).toBeGreaterThanOrEqual(2);

    const got = await rig.http.get(`/api/devices/${SN}/ca?target=http`);
    expect(got.status).toBe(200);
    expect(got.body.result.sha256).toBe(sha256Hex(new TextEncoder().encode(ca2)));

    // 删除 + 二次删除返回 32
    expect((await rig.http.del(`/api/devices/${SN}/ca/http`)).status).toBe(200);
    const second = await rig.http.del(`/api/devices/${SN}/ca/http`);
    expect(second.status).toBe(422);
    expect(second.body.code).toBe(32);
  });

  it("MQTT 两段轮换：提交与回滚均正常接收 dev.ca 事件并落库（非 evt.invalid）", async () => {
    const ca2Sha = sha256Hex(new TextEncoder().encode(ca2));
    const up = await rig.http.post(`/api/devices/${SN}/ca/mqtt`, { pem: ca2 });
    expect(up.status).toBe(200);
    expect(up.body.result.staged).toBe(true);
    expect(up.body.result.applied).toBe(false);

    await until(async () => {
      const ev = await rig.http.get(`/api/events?sn=${SN}&kind=dev.ca`);
      return ev.body.events.some((e: any) => e.data?.sha256 === ca2Sha && e.data?.applied === true);
    }, 5000, "dev.ca applied 事件");

    const afterApply = await rig.http.get(`/api/devices/${SN}/ca?target=mqtt`);
    expect(afterApply.body.result.sha256).toBe(ca2Sha);

    // 切回滚模式再上传 ca1 → dev.ca(applied:false, reason:tls)，正式槽保持 ca2
    rig.fleet.caConfig(SN, { trialOutcome: "tls" });
    const ca1Sha = sha256Hex(new TextEncoder().encode(ca1));
    const upRb = await rig.http.post(`/api/devices/${SN}/ca/mqtt`, { pem: ca1 });
    expect(upRb.status).toBe(200);
    expect(upRb.body.result.staged).toBe(true);

    await until(async () => {
      const ev = await rig.http.get(`/api/events?sn=${SN}&kind=dev.ca`);
      return ev.body.events.some((e: any) => e.data?.sha256 === ca1Sha && e.data?.applied === false && e.data?.reason === "tls");
    }, 5000, "dev.ca rollback 事件");

    const afterRb = await rig.http.get(`/api/devices/${SN}/ca?target=mqtt`);
    expect(afterRb.body.result.sha256).toBe(ca2Sha);
    const invalidEvts = await rig.http.get(`/api/events?sn=${SN}&kind=evt.invalid`);
    expect(invalidEvts.body.events).toHaveLength(0);
  });
});
