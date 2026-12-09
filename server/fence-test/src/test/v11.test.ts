import { once } from "node:events";
import WebSocket from "ws";
import { expect, it } from "vitest";
import { CA3_OPS, OPS } from "../../protocol/codes.js";
import { topics } from "../../protocol/topics.js";
import { startApp } from "../app.js";
import { Http, startRig, until, waitSynced } from "./harness.js";

const SN = "SN000001";
const path = `/api/devices/${SN}`;

it.each([false, true])("v1.0 逐项读取档案并继续接收旧遥测（CA3=%s）", async (ca3) => {
  const rig = await startRig({ fleet: { device: { ops: OPS, ca3 } } });
  try {
    const d = await waitSynced(rig, SN);
    expect(Object.keys(d.caps.ops)).toHaveLength(ca3 ? OPS.length + CA3_OPS.length : OPS.length);
    expect(d.capabilities).toEqual({ supportsProfileList: false, supportsRemoteAlarm: false, supportsCa3: ca3 });
    const before = rig.app.db.queryLog({ sn: SN, dir: "tx", limit: 1 })[0].id;
    const result = await rig.http.post(`${path}/profiles/refresh`);
    expect(result.status).toBe(200);
    expect(result.body.profiles.map((p: {type: number}) => p.type)).toEqual(Array.from({ length: 16 }, (_, i) => i));
    const sent = rig.app.db.queryLog({ sn: SN, dir: "tx", limit: 30 }).filter((r) => r.id > before);
    expect(sent.map((x) => x.op)).toEqual(Array(16).fill("alarm.profile.get"));
    expect((await rig.http.post(`${path}/remote-alarm`, { active: 1 })).body.code).toBe(2);

    rig.fleet.get(SN).publishTelemetry();
    const legacy = await until(async () => {
      const { body } = await rig.http.get(path);
      return body.gga && body;
    });
    expect(legacy.telemetry).toBeNull();
    expect(legacy.position.lat).toBeCloseTo(31.2304);
    expect(legacy.health.net_rtk).toBe(1);
  } finally {
    await rig.stop();
  }
});

it("v1.1 遥测优先、触发档案对账并持久化；远程状态通过 WS 推送", async () => {
  const rig = await startRig();
  try {
    await waitSynced(rig, SN);
    const sim = rig.fleet.get(SN);
    const ws = new WebSocket(`ws://127.0.0.1:${rig.app.port}/ws`, { headers: { Cookie: rig.http.cookie } });
    const messages: any[] = [];
    ws.on("message", (bytes) => messages.push(JSON.parse(bytes.toString())));
    try {
      await once(ws, "open");
      rig.fleet.localProfile(SN, 15, { mode: 2, sound: 1, blink_ms: 750, motor: 0 });
      sim.publishTelemetry();
      await until(() => messages.some((m) => m.t === "device" && m.device.telemetry?.sats === 12));
      await until(async () => (await rig.http.get(`${path}/profiles`)).body.profile_rev === 1);
      expect((await rig.http.get(`${path}/profiles`)).body.profiles[15]).toMatchObject({ mode: 2, blink_ms: 750 });

      const snapshot = (await rig.http.get(path)).body.telemetry;
      const publish = (topic: string, payload: unknown, retain = false) => rig.app.manager.handleMessage(topic, Buffer.from(JSON.stringify(payload)), 0, retain);
      publish(topics.legacyTelemetry, { ...sim.device.legacyTelemetry(), warn_status: "1" });
      publish(topics.telemetry(SN), { ...sim.device.telemetry(), lat: 89 }, true);
      publish(topics.telemetry(SN), { ...sim.device.telemetry(), csq: 99 });
      expect((await rig.http.get(path)).body.telemetry).toEqual(snapshot);
      expect((await rig.http.post(`${path}/remote-alarm`, '{"active":1.0}')).status).toBe(400);
      expect((await rig.http.post(`${path}/remote-alarm`, { active: 1 })).status).toBe(200);
      await until(() => messages.some((m) => m.t === "device" && m.device.health?.remote_alarm === 1));
    } finally {
      ws.close();
      await once(ws, "close");
    }

    sim.device.fix = "none";
    sim.publishTelemetry();
    await until(async () => (await rig.http.get(path)).body.telemetry?.fix === "none");
    expect((await rig.http.get(path)).body.position).toBeNull();
    await rig.fleet.offline(SN, false);
    const restarted = await startApp({ ...rig.app.cfg, mqttClientId: "fence-restart" });
    try {
      const http = new Http(`http://127.0.0.1:${restarted.port}`);
      await http.login();
      const { body } = await http.get(path);
      expect(body.online).toBe(false);
      expect(body.telemetry).toEqual(sim.device.telemetry());
      expect(body.health).toMatchObject({ remote_alarm: 1, soc: 87, csq: 24 });
    } finally {
      await restarted.close();
    }
  } finally {
    await rig.stop();
  }
});
