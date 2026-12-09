import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { Schemas } from "../../protocol/schemas.js";
import { startRig, type Rig } from "../../src/test/harness.js";
import { buildReport, toText } from "../report.js";
import { runCases } from "../runner.js";
import { serverSuite } from "../testServer.js";

let rig: Rig;
beforeAll(async () => {
  rig = await startRig({ sns: [], login: false });
});
afterAll(async () => rig?.stop());

describe("测服务器：对 fence-svc 全量通过", () => {
  it("无失败", async () => {
    const suite = serverSuite({ serverUrl: `http://127.0.0.1:${rig.app.port}`, user: "admin", password: "admin", brokerUrl: rig.broker.url, schemas: new Schemas() });
    await suite.start();
    try {
      const t0 = Date.now();
      const results = await runCases(suite.cases, { slow: true, write: true });
      const r = buildReport("server", { url: "local" }, t0, results);
      const txt = toText(r);
      console.log(txt);
      expect(r.summary.fail, txt).toBe(0);
      expect(r.summary.passed).toBeGreaterThanOrEqual(10);
      for (const id of ["S-V11-PROFILES", "S-V11-TELEMETRY", "S-V11-REMOTE"]) {
        expect(r.results.find((x) => x.id === id)?.status, txt).toBe("pass");
      }
    } finally {
      await suite.stop();
    }
  }, 180_000);
});
