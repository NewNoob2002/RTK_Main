import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { Schemas, resolveSpecDir } from "../../protocol/schemas.js";
import { SimFleet } from "../../sim/fleet.js";
import { startBroker, type Broker } from "../../src/test/harness.js";
import { buildReport, toText } from "../report.js";
import { runCases } from "../runner.js";
import { ServerSide } from "../serverSide.js";
import { deviceSuite } from "../testDevice.js";

let broker: Broker;
let fleet: SimFleet;
const SN = "CF000001";
beforeAll(async () => {
  broker = await startBroker();
  fleet = new SimFleet({ url: broker.url, sns: [SN], seed: true, telemetryMs: 150 });
  await fleet.start();
});
afterAll(async () => {
  await fleet?.stop();
  await broker?.close();
});

async function run(mutate?: (f: SimFleet) => void) {
  mutate?.(fleet);
  const schemas = new Schemas();
  const s = new ServerSide(broker.url, SN, schemas);
  await s.start();
  try {
    const t0 = Date.now();
    const results = await runCases(deviceSuite(s, { schemas, specDir: resolveSpecDir() }), { slow: false, write: true });
    return buildReport("device", { sn: SN }, t0, results);
  } finally {
    await s.stop();
  }
}

describe("测设备：对参考模拟器全量通过", () => {
  it("无失败", async () => {
    const r = await run();
    const txt = toText(r);
    expect(r.summary.fail, txt).toBe(0);
    expect(r.summary.passed).toBeGreaterThanOrEqual(20);
    for (const id of ["W-CLEANUP", "D-V11-STATUS", "D-V11-PROFILES", "D-V11-TELEMETRY", "W-V11-REMOTE"]) {
      expect(r.results.find((x) => x.id === id)?.status, txt).toBe("pass");
    }
    expect(JSON.parse(JSON.stringify(r)).spec).toBe("S0 v1.0");
  }, 120_000);

  it("启用 CA3 的模拟器全量通过含 CA-GET-READ / W-CA-ERRORS / W-CA-HTTP-LIFECYCLE", async () => {
    const sn = "CFCA3001";
    const f = new SimFleet({ url: broker.url, sns: [sn], seed: true, telemetryMs: 150, device: { ca3: { enabled: true } } });
    await f.start();
    try {
      const schemas = new Schemas();
      const s = new ServerSide(broker.url, sn, schemas);
      await s.start();
      try {
        const results = await runCases(deviceSuite(s, { schemas, specDir: resolveSpecDir() }), { slow: false, write: true });
        const r = buildReport("device", { sn }, Date.now(), results);
        const txt = toText(r);
        expect(r.summary.fail, txt).toBe(0);
        for (const id of ["CA-GET-READ", "CA-BAD-TARGET", "W-CA-ERRORS", "W-CA-HTTP-LIFECYCLE"]) {
          expect(r.results.find((x) => x.id === id)?.status, txt).toBe("pass");
        }
      } finally {
        await s.stop();
      }
    } finally {
      await f.stop();
    }
  }, 120_000);
});

describe("测设备：能检出缺陷设备（变异）", () => {
  const bad = async (sn: string, mutate: (op: string, r: Record<string, unknown>) => Record<string, unknown> | undefined) => {
    const f = new SimFleet({ url: broker.url, sns: [sn], seed: true, telemetryMs: 150, device: { mutateResponse: mutate } });
    await f.start();
    try {
      const schemas = new Schemas();
      const s = new ServerSide(broker.url, sn, schemas);
      await s.start();
      try {
        const results = await runCases(deviceSuite(s, { schemas, specDir: resolveSpecDir() }), { slow: false, write: true });
        return buildReport("device", { sn }, Date.now(), results);
      } finally {
        await s.stop();
      }
    } finally {
      await f.stop();
    }
  };

  it("fence.put 应答错误的 ver → 判不一致", async () => {
    const r = await bad("CF000002", (op, resp) => {
      if (op !== "fence.put" || resp.code !== 0) return undefined;
      const d = { ...(resp.data as Record<string, unknown>) };
      d.ver = (d.ver as number) + 5;
      return { ...resp, data: d };
    });
    expect(r.summary.fail, toText(r)).toBeGreaterThan(0);
  }, 120_000);

  it("fence.get 的 crc 被篡改 → 判不一致", async () => {
    const r = await bad("CF000003", (op, resp) => {
      if (op !== "fence.get" || resp.code !== 0) return undefined;
      const d = { ...(resp.data as Record<string, unknown>) };
      d.crc = ((d.crc as number) ^ 1) >>> 0;
      return { ...resp, data: d };
    });
    expect(r.summary.fail, toText(r)).toBeGreaterThan(0);
  }, 120_000);
});
