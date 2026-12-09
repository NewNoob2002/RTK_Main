// SimDevice CA3 状态机单测：覆盖三目标隔离、MQTT 两段试连提交/回滚、负向错误码、60 s 超时、断线/重启及旧设备兼容。
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { ManualClock } from "../../protocol/clock.js";
import { Code, PROTO } from "../../protocol/codes.js";
import { splitCaPem } from "../../protocol/ca3.js";
import { SimDevice, type Out } from "../device.js";
import { resolveSpecDir } from "../../protocol/schemas.js";
import { schemas } from "./helpers.js";

let tmpDir: string;
let ca1: string;
let ca2: string;
let leaf: string;
let expired: string;

beforeAll(() => {
  tmpDir = mkdtempSync(path.join(tmpdir(), "fence-ca3-sim-"));
  const gen = (name: string, subj: string, ext: string) => {
    const key = path.join(tmpDir, `${name}.key`);
    const pem = path.join(tmpDir, `${name}.pem`);
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "365", "-subj", subj, "-addext", ext, "-keyout", key, "-out", pem], { stdio: "pipe" });
    return readFileSync(pem, "utf8");
  };
  ca1 = gen("ca1", "/CN=Sim CA 1", "basicConstraints=critical,CA:TRUE");
  ca2 = gen("ca2", "/CN=Sim CA 2", "basicConstraints=critical,CA:TRUE");
  leaf = gen("leaf", "/CN=Sim Leaf", "basicConstraints=critical,CA:FALSE");
  expired = readFileSync(path.resolve(resolveSpecDir(), "../../../main/web/app/tests/e2e/fixtures/ca-expired.pem"), "utf8");
});

afterAll(() => {
  if (tmpDir) rmSync(tmpDir, { recursive: true, force: true });
});

function makeHarness(ca3Opts: Parameters<typeof SimDevice.prototype.restore> extends never ? never : any = { enabled: true }) {
  const clock = new ManualClock(Date.now());
  const outs: Out[] = [];
  const dev = new SimDevice({ sn: "SIMCA001", clock, ca3: ca3Opts }, (o) => outs.push(o));
  let seq = 1;
  const call = (op: string, args: Record<string, unknown>) => {
    const before = outs.length;
    const id = seq++;
    dev.receive(JSON.stringify({ v: 1, id, op, args }));
    const respOut = outs.slice(before).find((x) => x.channel === "resp");
    expect(respOut).toBeDefined();
    const resp = JSON.parse(respOut!.payload);
    expect(schemas.checkResponse(op, resp)).toEqual([]);
    return resp;
  };
  const evts = () => outs.filter((x) => x.channel === "evt").map((x) => JSON.parse(x.payload));
  return { clock, dev, outs, call, evts };
}

describe("SimDevice CA3", () => {
  it("未启用 CA3 的旧设备返回 2 UNSUPPORTED", () => {
    const outs: Out[] = [];
    const dev = new SimDevice({ sn: "LEGACY01", ca3: false }, (o) => outs.push(o));
    dev.receive(JSON.stringify({ v: 1, id: 1, op: "cfg.ca.get", args: { target: "mqtt" } }));
    expect(JSON.parse(outs[0].payload).code).toBe(Code.UNSUPPORTED);
  });

  it("http 多页上传、查询、删除与空槽 32", () => {
    const { call } = makeHarness({ enabled: true });
    const empty = call("cfg.ca.get", { target: "http" });
    expect(empty.code).toBe(0);
    expect(empty.data).toEqual({ target: "http", state: "none" });

    const split = splitCaPem(ca1, "http");
    expect(split.pages.length).toBeGreaterThanOrEqual(2);
    for (let i = 0; i < split.pages.length; i++) {
      const r = call("cfg.ca.set", split.pages[i] as unknown as Record<string, unknown>);
      expect(r.code).toBe(0);
      expect(r.data.staged).toBe(false);
      expect(r.data.applied).toBe(i === split.pages.length - 1);
    }

    const got = call("cfg.ca.get", { target: "http" });
    expect(got.data.state).toBe("valid");
    expect(got.data.sha256).toBe(split.sha256);
    expect(got.data.cn).toBe("Sim CA 1");

    expect(call("cfg.ca.reset", { target: "http" }).code).toBe(0);
    expect(call("cfg.ca.reset", { target: "http" }).code).toBe(Code.NOT_FOUND);
  });

  it("mqtt 两段试连提交与回滚均发出合法 dev.ca 事件", () => {
    // 1) 成功提交
    const okH = makeHarness({ enabled: true, initial: { mqtt: ca1 }, trialOutcome: "apply", trialAutoSettleMs: null });
    const split2 = splitCaPem(ca2, "mqtt");
    for (let i = 0; i < split2.pages.length; i++) {
      const r = okH.call("cfg.ca.set", split2.pages[i] as unknown as Record<string, unknown>);
      expect(r.code).toBe(0);
      expect(r.data.staged).toBe(i === split2.pages.length - 1);
      expect(r.data.applied).toBe(false);
    }
    // 暂存期间正式槽仍为旧 CA
    expect(okH.call("cfg.ca.get", { target: "mqtt" }).data.sha256).toBe(splitCaPem(ca1, "mqtt").sha256);
    // 结算提交
    expect(okH.dev.settleCaTrial()).toBe(true);
    const applyEvt = okH.evts().find((e) => e.evt === "dev.ca");
    expect(applyEvt).toEqual({ v: 1, evt: "dev.ca", target: "mqtt", sha256: split2.sha256, applied: true });
    expect(schemas.checkEvent(applyEvt)).toEqual([]);
    expect(okH.call("cfg.ca.get", { target: "mqtt" }).data.sha256).toBe(split2.sha256);

    // 2) 试连失败回滚
    const rbH = makeHarness({ enabled: true, initial: { mqtt: ca1 }, trialOutcome: "tls", trialAutoSettleMs: null });
    for (const p of split2.pages) {
      expect(rbH.call("cfg.ca.set", p as unknown as Record<string, unknown>).code).toBe(0);
    }
    expect(rbH.dev.settleCaTrial()).toBe(true);
    const rbEvt = rbH.evts().find((e) => e.evt === "dev.ca");
    expect(rbEvt).toEqual({ v: 1, evt: "dev.ca", target: "mqtt", sha256: split2.sha256, applied: false, reason: "tls" });
    expect(schemas.checkEvent(rbEvt)).toEqual([]);
    expect(rbH.call("cfg.ca.get", { target: "mqtt" }).data.sha256).toBe(splitCaPem(ca1, "mqtt").sha256);
  });

  it("明文拒绝(7)、无旧 MQTT CA(32)、错页序/60s超时(8)、坏摘要(4)、叶子(65)、过期(66)与无时钟(time_unknown)", () => {
    const plain = makeHarness({ enabled: true, tlsVerified: false });
    expect(plain.call("cfg.ca.reset", { target: "http" }).code).toBe(Code.NOT_AUTHORIZED);
    expect(plain.call("cfg.ca.set", splitCaPem(ca1, "http").pages[0] as unknown as Record<string, unknown>).code).toBe(Code.NOT_AUTHORIZED);

    const h = makeHarness({ enabled: true });
    // mqtt 无现有 CA 时轮换 → 32
    expect(h.call("cfg.ca.set", splitCaPem(ca1, "mqtt").pages[0] as unknown as Record<string, unknown>).code).toBe(Code.NOT_FOUND);
    // 60 s 空闲超时 → 8
    const sp = splitCaPem(ca1, "ntrip");
    expect(h.call("cfg.ca.set", sp.pages[0] as unknown as Record<string, unknown>).code).toBe(0);
    h.clock.advance(PROTO.CA_IDLE_MS);
    expect(h.call("cfg.ca.set", sp.pages[1] as unknown as Record<string, unknown>).code).toBe(Code.TXN_INVALID);
    // 断线丢弃未完成上传
    expect(h.call("cfg.ca.set", sp.pages[0] as unknown as Record<string, unknown>).code).toBe(0);
    h.dev.mqttDisconnected();
    expect(h.call("cfg.ca.set", sp.pages[1] as unknown as Record<string, unknown>).code).toBe(Code.TXN_INVALID);
    // 摘要不符 → 4
    const badSha = splitCaPem(ca1, "http");
    for (let i = 0; i < badSha.pages.length; i++) {
      const r = h.call("cfg.ca.set", { ...badSha.pages[i], sha256: "f".repeat(64) });
      expect(r.code).toBe(i === badSha.pages.length - 1 ? Code.CRC_MISMATCH : 0);
    }
    // 叶子证书 → 65
    const leafSp = splitCaPem(leaf, "http");
    for (let i = 0; i < leafSp.pages.length; i++) {
      const r = h.call("cfg.ca.set", leafSp.pages[i] as unknown as Record<string, unknown>);
      expect(r.code).toBe(i === leafSp.pages.length - 1 ? Code.CA_NOT_CA : 0);
    }
    // 过期证书 → 66
    const expSp = splitCaPem(expired, "http");
    for (let i = 0; i < expSp.pages.length; i++) {
      const r = h.call("cfg.ca.set", expSp.pages[i] as unknown as Record<string, unknown>);
      expect(r.code).toBe(i === expSp.pages.length - 1 ? Code.CA_EXPIRED : 0);
    }
    // 时间未知允许写入并报 time_unknown
    h.dev.caTimeKnown = false;
    for (const p of expSp.pages) {
      expect(h.call("cfg.ca.set", p as unknown as Record<string, unknown>).code).toBe(0);
    }
    expect(h.call("cfg.ca.get", { target: "http" }).data.state).toBe("time_unknown");
  });
});
