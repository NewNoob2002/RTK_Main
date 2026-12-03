import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { demoView } from "../../sim/fleet.js";
import { Http, startRig, until, waitSynced, type Rig } from "./harness.js";

const SN = "SN000001";
let rig: Rig;
const view = (name: string, lat = 31.2, lon = 121.4) => ({ ...demoView(name, lat, lon), });

beforeAll(async () => {
  rig = await startRig({ sns: [SN, "SN000002"], seed: true });
  await waitSynced(rig, SN);
  await waitSynced(rig, "SN000002");
});
afterAll(async () => rig?.stop());

describe("设备同步", () => {
  it("上线后自动对账得到 10 槽基线与两个种子围栏", async () => {
    const r = await rig.http.get(`/api/devices/${SN}`);
    expect(r.body.slots).toHaveLength(10);
    expect(r.body.slots_used).toBe(2);
    expect(r.body.slots[0].view.name).toBe(`${SN}-A`);
    expect(r.body.set_ver).toBe(rig.fleet.get(SN).device.setVer);
    const list = await rig.http.get("/api/devices");
    expect(list.body.devices.map((d: any) => d.sn).sort()).toEqual([SN, "SN000002"]);
  });

  it("Web 写入 → 设备持有，基线刷新", async () => {
    const r = await rig.http.put(`/api/devices/${SN}/fences/3`, view("web-3"));
    expect(r.status).toBe(200);
    expect(rig.fleet.get(SN).device.slots[3].ver).toBeGreaterThan(0);
    const d = await rig.http.get(`/api/devices/${SN}`);
    expect(d.body.slots[3].view.name).toBe("web-3");
  });

  it("设备本地改写 → 通过 fence.changed 触发对账并更新基线", async () => {
    rig.fleet.localPut(SN, 4, view("local-4"), "web");
    await until(async () => (await rig.http.get(`/api/devices/${SN}`)).body.slots[4].view?.name === "local-4", 8000, "本地改写同步");
    const ev = await rig.http.get(`/api/events?sn=${SN}`);
    expect(ev.body.events.some((e: any) => e.kind === "fence.changed")).toBe(true);
  });

  it("报警注入 → 事件入库并推送", async () => {
    rig.fleet.alarm(SN, { slot: 0, state: "enter", position: { lat: 31.23, lon: 121.47 } });
    await until(async () => (await rig.http.get(`/api/events?sn=${SN}&kind=fence.alarm`)).body.events.length > 0, 8000, "报警事件");
  });

  it("设备 GGA 定位出现在详情中", async () => {
    rig.fleet.position(SN, 31.5, 121.5, "fixed");
    await rig.fleet.get(SN).publishTelemetry();
    await until(async () => (await rig.http.get(`/api/devices/${SN}`)).body.position?.lat === 31.5, 8000, "GGA");
  });
});

describe("冲突 (code=9)", () => {
  it("过期 if_ver → 409 + conflict_id，可选择采用设备版本", async () => {
    const before = (await rig.http.get(`/api/devices/${SN}`)).body.slots[5];
    rig.fleet.localPut(SN, 5, view("dev-5"), "web");
    const r = await rig.http.put(`/api/devices/${SN}/fences/5`, { ...view("srv-5"), if_ver: before.ver });
    expect(r.status).toBe(409);
    expect(r.body.code).toBe(9);
    const id = r.body.conflict_id as number;
    const c = await rig.http.get(`/api/conflicts?sn=${SN}&status=open`);
    const mine = c.body.conflicts.find((x: any) => x.id === id);
    expect(mine.theirs.view.name).toBe("dev-5");
    const res = await rig.http.post(`/api/conflicts/${id}/resolve`, { action: "use-device" });
    expect(res.status).toBe(200);
    expect((await rig.http.get(`/api/conflicts?sn=${SN}&status=open`)).body.conflicts.find((x: any) => x.id === id)).toBeUndefined();
  });

  it("overwrite 以最新版本重发服务器版本", async () => {
    const cur = (await rig.http.get(`/api/devices/${SN}`)).body.slots[6];
    rig.fleet.localPut(SN, 6, view("dev-6"), "web");
    const r = await rig.http.put(`/api/devices/${SN}/fences/6`, { ...view("srv-6"), if_ver: cur.ver });
    expect(r.status).toBe(409);
    const res = await rig.http.post(`/api/conflicts/${r.body.conflict_id}/resolve`, { action: "overwrite" });
    expect(res.status).toBe(200);
    expect(rig.fleet.get(SN).device.slots[6].raw).toBeDefined();
    expect((await rig.http.get(`/api/devices/${SN}`)).body.slots[6].view.name).toBe("srv-6");
  });
});

describe("批量事务与报警档案", () => {
  it("batch 提交为最终全集（未列出的占用槽被清除）", async () => {
    const r = await rig.http.post(`/api/devices/SN000002/batch`, { fences: [{ slot: 0, ...view("b0") }, { slot: 2, ...view("b2") }] });
    expect(r.status).toBe(200);
    const d = (await rig.http.get(`/api/devices/SN000002`)).body;
    const names = d.slots.filter((s: any) => s.occupied).map((s: any) => s.view.name);
    expect(names.sort()).toEqual(["b0", "b2"]);
  });

  it("profile 写入 bump profile_rev", async () => {
    const before = (await rig.http.get(`/api/devices/${SN}`)).body.profile_rev;
    const r = await rig.http.put(`/api/devices/${SN}/profiles/1`, { mode: 2, sound: 1, blink_ms: 500, motor: 0 });
    expect(r.status).toBe(200);
    const after = (await rig.http.get(`/api/devices/${SN}`)).body;
    expect(after.profile_rev).toBe(before + 1);
    expect(after.profiles.find((p: any) => p.type === 1).mode).toBe(2);
  });

  it("非法输入 → 400，不触达设备", async () => {
    const n = rig.fleet.get(SN).device.stats.executed;
    const r = await rig.http.put(`/api/devices/${SN}/fences/0`, { name: "", points: [] });
    expect(r.status).toBe(400);
    expect(rig.fleet.get(SN).device.stats.executed).toBe(n);
  });
});

describe("离线排队", () => {
  it("设备离线 → 写入 202 入队；上线后冲刷", async () => {
    await rig.fleet.offline("SN000002", true);
    await until(async () => (await rig.http.get(`/api/devices/SN000002`)).body.online === false, 8000, "离线");
    const r = await rig.http.put(`/api/devices/SN000002/fences/7`, view("q7"));
    expect(r.status).toBe(202);
    expect(r.body.ttl_ms).toBeGreaterThan(0);
    expect((await rig.http.get("/api/queue?sn=SN000002")).body.items.length).toBe(1);
    await rig.fleet.online("SN000002");
    await until(async () => rig.fleet.get("SN000002").device.slots[7].raw !== undefined, 10000, "队列冲刷");
    await until(async () => (await rig.http.get(`/api/devices/SN000002`)).body.queue_pending === 0, 8000, "队列清空");
  });
});

describe("MQTT 流水", () => {
  it("可筛选并导出 json/ndjson/csv", async () => {
    const q = await rig.http.get(`/api/mqtt-log?sn=${SN}&dir=tx&op=fence.put`);
    expect(q.body.rows.length).toBeGreaterThan(0);
    for (const fmt of ["json", "ndjson", "csv"]) {
      const r = await rig.http.get(`/api/mqtt-log/export?format=${fmt}&sn=${SN}`);
      expect(r.status).toBe(200);
      expect(r.headers.get("content-disposition")).toContain(`.${fmt}`);
    }
    expect((await rig.http.get(`/api/mqtt-log/export?format=xml`)).status).toBe(400);
  });

  it("管理员手动 op 诊断返回原始响应", async () => {
    const r = await rig.http.post(`/api/devices/${SN}/op`, { op: "dev.status", args: {} });
    expect(r.status).toBe(200);
    expect(r.body.outcome).toBe("response");
    expect(r.body.resp.code).toBe(0);
  });
});

describe("WebSocket 推送", () => {
  it("带 Cookie 可连并收到 hello 与设备更新；无 Cookie 被拒", async () => {
    const { WebSocket } = await import("ws");
    const url = `ws://127.0.0.1:${rig.app.port}/ws`;
    const bad = new WebSocket(url);
    const badRes = await new Promise<string>((res) => {
      bad.on("unexpected-response", (_q, r) => res(String(r.statusCode)));
      bad.on("open", () => res("open"));
      bad.on("error", () => undefined);
    });
    expect(badRes).toBe("401");
    const ws = new WebSocket(url, { headers: { Cookie: rig.http.cookie } });
    const msgs: any[] = [];
    ws.on("message", (m) => msgs.push(JSON.parse(String(m))));
    await until(() => msgs.some((m) => m.t === "hello"), 4000, "hello");
    rig.fleet.localPut(SN, 8, view("ws-8"), "web");
    await until(() => msgs.some((m) => m.t === "device" || m.t === "event"), 8000, "推送");
    ws.close();
  });
});
