import { once } from "node:events";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { DatabaseSync } from "node:sqlite";
import mqtt from "mqtt";
import { expect, it, vi } from "vitest";
import { topics, SERVER_SUBS } from "../../protocol/topics.js";
import { Schemas } from "../../protocol/schemas.js";
import { demoView, SimFleet } from "../../sim/fleet.js";
import { loadConfig } from "../config.js";
import { Db } from "../db.js";
import { Logger } from "../log.js";
import { DeviceManager } from "../manager.js";
import { startRig, until, waitSynced } from "./harness.js";

const SN = "MANAGED-01";
const DEVICE = `/api/devices/${SN}`;
const SUBS = "/api/mqtt/subscriptions";
const ONLINE = '{"online":true}';

it("在同一个 SQLite 文件中迁移旧设备表，并保留配置与既有记录", () => {
  const dir = mkdtempSync(path.join(tmpdir(), "fence-migration-"));
  const file = path.join(dir, "legacy.sqlite");
  try {
    const raw = new DatabaseSync(file);
    raw.exec(`
      CREATE TABLE devices (
        sn TEXT PRIMARY KEY, first_seen INTEGER NOT NULL, last_seen INTEGER NOT NULL, online INTEGER NOT NULL DEFAULT 0,
        fw TEXT, set_ver INTEGER, profile_rev INTEGER, fix TEXT, alarm INTEGER, lat REAL, lon REAL, gga TEXT,
        next_id INTEGER NOT NULL DEFAULT 1, sync_state TEXT NOT NULL DEFAULT 'unknown', sync_note TEXT, last_sync_at INTEGER, baseline_json TEXT
      );
      INSERT INTO devices(sn, first_seen, last_seen, online, fw, next_id, baseline_json)
        VALUES ('MANAGED-01', 101, 202, 1, 'legacy', 88, '{"legacy":true}');
    `);
    raw.close();

    let db = new Db(file);
    expect(db.getDevice(SN)).toMatchObject({
      alias: "", enabled: 1, first_seen: 101, last_seen: 202, online: 1, fw: "legacy", next_id: 88, baseline_json: '{"legacy":true}',
    });
    expect(db.createDevice(SN, "重复", false)).toBeUndefined();
    expect(db.getDiscoveryMode()).toBe("auto");
    db.updateDeviceMeta(SN, { alias: "北门", enabled: false });
    db.setDiscoveryMode("allowlist");
    db.addCustomSubscription("lab/#", 1, 303);
    db.close();
    db = new Db(file);
    expect(db.getDevice(SN)).toMatchObject({ alias: "北门", enabled: 0, online: 0, fw: "legacy" });
    expect(db.getDiscoveryMode()).toBe("allowlist");
    expect(db.listCustomSubscriptions()).toEqual([{ topic: "lab/#", qos: 1, created_at: 303 }]);
    db.close();
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
});

it("停用或删除设备时中断旧会话，防止重登记后迟到的任务回写", async () => {
  const db = new Db(":memory:");
  const emit = vi.fn();
  const publish = vi.fn();
  const subscribe = vi.fn();
  const unsubscribe = vi.fn();
  const manager = new DeviceManager(db, loadConfig({ MAX_DEVICES: "1" }), new Logger("error"), new Schemas(), emit);
  const online = () => manager.handleMessage(topics.online(SN), Buffer.from(ONLINE), 1, false);
  try {
    manager.setPublisher({ publish, subscribe, unsubscribe });
    expect(subscribe).toHaveBeenCalledWith(SERVER_SUBS);
    manager.setDiscoveryMode("allowlist");
    expect(unsubscribe).toHaveBeenCalledWith(SERVER_SUBS.map(({ topic }) => topic));
    manager.createDevice(SN);
    expect(() => manager.createDevice("OVER-LIMIT")).toThrow(expect.objectContaining({ status: 409, code: "device-limit" }));
    expect(subscribe.mock.lastCall?.[0]).toContainEqual({ topic: topics.online(SN), qos: 1 });
    online();
    const pending = manager.manualOp(SN, "dev.status", {});
    await Promise.resolve();
    expect(publish).toHaveBeenCalledTimes(1);
    manager.updateDevice(SN, { enabled: false });
    expect(unsubscribe.mock.lastCall?.[0]).toContain(topics.online(SN));
    expect(manager.detail(SN)).toMatchObject({ online: false, enabled: false });
    const quiet = db.queryLog({ sn: SN });
    online();
    expect(db.queryLog({ sn: SN })).toEqual(quiet);
    manager.updateDevice(SN, { enabled: true });
    await expect(pending).rejects.toMatchObject({ status: 409, code: "session-changed" });
    expect(subscribe.mock.lastCall?.[0]).toContainEqual({ topic: topics.online(SN), qos: 1 });
    manager.handleMessage(topics.evt(SN), Buffer.from('{"v":1,"evt":"dev.boot","set_ver":0,"fw":"test"}'), 1, false);
    expect(manager.detail(SN)).toMatchObject({ online: true, enabled: true });

    const deleted = manager.manualOp(SN, "dev.status", {});
    await Promise.resolve();
    expect(publish).toHaveBeenCalledTimes(2);
    manager.deleteDevice(SN, { purgeLogs: true });
    expect(publish).toHaveBeenLastCalledWith(topics.online(SN), "", 1, true);
    expect(emit).toHaveBeenCalledWith({ t: "device_deleted", sn: SN });
    manager.createDevice(SN, "新登记", false);
    await expect(deleted).rejects.toMatchObject({ status: 409, code: "session-changed" });
    expect(db.listEvents({ sn: SN })).toEqual([]);
    expect(db.queryLog({ sn: SN })).toEqual([]);
    expect(manager.detail(SN)).toMatchObject({ alias: "新登记", online: false });
    db.addEvent(1, SN, "online", { online: true });
    const sent = publish.mock.calls.length;
    manager.deleteDevice(SN, { clearRetained: false });
    expect(publish).toHaveBeenCalledTimes(sent);
    expect(db.listEvents({ sn: SN })).toHaveLength(1);
    manager.setDiscoveryMode("auto");
    manager.handleMessage(topics.resp(SN), Buffer.from('{"v":1,"id":2,"code":0,"msg":"OK"}'), 1, false);
    expect(manager.list()).toEqual([]);
  } finally {
    manager.stop();
    db.close();
  }
});

it("REST 可预登记、离线预配、停用与恢复设备，并删除关联数据和 Broker 保留态", async () => {
  const rig = await startRig({ sns: [] });
  const publisher = mqtt.connect(rig.broker.url, { clientId: "managed-device-test" });
  const fleet = new SimFleet({ url: rig.broker.url, sns: [SN], seed: false, telemetryMs: 0 });
  const broker = rig.broker.instance;
  try {
    await new Promise<void>((resolve) => publisher.once("connect", () => resolve()));
    const { http, app } = rig;
    expect((await http.post("/api/devices", { sn: "invalid/sn" })).status).toBe(400);
    expect((await http.post("/api/devices", { sn: SN, alias: "备注".repeat(33) })).status).toBe(400);
    expect((await http.post("/api/devices", { sn: SN, enabled: 1 })).status).toBe(400);
    const created = await http.post("/api/devices", { sn: SN, alias: "待部署", enabled: true });
    expect(created).toMatchObject({ status: 201, body: { device: { sn: SN, alias: "待部署", enabled: true, online: false } } });
    expect((await http.post("/api/devices", { sn: SN })).status).toBe(409);
    expect((await http.get("/api/devices")).body.devices).toContainEqual(expect.objectContaining({ sn: SN, alias: "待部署", enabled: true }));
    expect((await http.put(`${DEVICE}/fences/3`, demoView("preconfigured", 31.2, 121.4))).status).toBe(202);
    expect((await http.get(DEVICE)).body.queue).toMatchObject([{ intent: { op: "fence.put", args: { slot: 3, if_ver: 0 } }, status: "pending" }]);
    expect((await http.patch(DEVICE, { alias: "北门", enabled: false })).body.device).toMatchObject({ alias: "北门", enabled: false });
    expect((await http.put(`${DEVICE}/fences/4`, demoView("blocked", 31.2, 121.4))).status).toBe(409);
    expect((await http.patch(`${DEVICE}/fences/3`, { enable: 0 })).status).toBe(409);
    expect((await http.del(`${DEVICE}/fences/3`)).status).toBe(409);
    expect((await http.put(`${DEVICE}/profiles/0`, { mode: 1, sound: 0, blink_ms: 500, motor: 1 })).status).toBe(409);
    const before = (await http.get(DEVICE)).body;
    await new Promise<void>((resolve, reject) => publisher.publish(topics.online(SN), ONLINE, { qos: 1, retain: true }, (err) => err ? reject(err) : resolve()));
    // 同一条连接发出的后续观察报文充当屏障，确认服务端已处理先前的上行。
    expect((await http.post(SUBS, { topic: "lab/barrier", qos: 1 })).status).toBe(201);
    const watch = () => app.db.queryLog({ topic: "lab/barrier", dir: "in" }).length;
    await until(() => {
      if (watch() > 0) return true;
      publisher.publish("lab/barrier", "ready", { qos: 1 });
      return false;
    });
    expect((await http.get(DEVICE)).body).toEqual(before);
    expect(app.db.listEvents({ sn: SN, kind: "online" })).toEqual([]);
    expect((await http.patch(DEVICE, { enabled: true })).body.device.enabled).toBe(true);
    await fleet.start();
    await until(async () => (await http.get(DEVICE)).body.slots[3]?.view?.name === "preconfigured", 8000, "上线后下发预配围栏");
    app.db.addConflict(SN, 1, "slot", 3, {});
    const diagnostics = `p2/${SN}/diagnostics`;
    expect((await http.post(SUBS, { topic: diagnostics })).status).toBe(201);
    await until(() => {
      if (app.db.queryLog({ sn: SN, dir: "in", topic: diagnostics }).length) return true;
      publisher.publish(diagnostics, "ready");
      return false;
    });

    // 同时覆盖旧库中独立存在关联表的情况。
    app.db.sqlite.exec(`
      CREATE TABLE fences (sn TEXT); INSERT INTO fences VALUES ('MANAGED-01');
      CREATE TABLE profiles (sn TEXT); INSERT INTO profiles VALUES ('MANAGED-01');
      CREATE TABLE offline_queue (sn TEXT); INSERT INTO offline_queue VALUES ('MANAGED-01');
    `);
    const cleared = vi.fn();
    broker.on("publish", (packet, client) => {
      if (packet.topic === topics.online(SN) && client?.id === app.cfg.mqttClientId) cleared(packet);
    });
    expect((await http.del(`${DEVICE}?clearRetained=1&purgeLogs=1`)).body).toEqual({ ok: true, sn: SN });
    await until(() => cleared.mock.calls.length > 0, 5000, "保留态清理发布");
    expect(cleared.mock.lastCall?.[0]).toMatchObject({ qos: 1, retain: true, payload: Buffer.alloc(0) });
    expect((await http.get(DEVICE)).status).toBe(404);
    expect((await http.patch(DEVICE, { alias: "缺失" })).status).toBe(404);
    expect((await http.del(DEVICE)).status).toBe(404);
    expect(app.manager.queue.list(SN)).toEqual([]);
    expect(app.db.loadQueue()).toEqual([]);
    expect(app.db.listConflicts(SN)).toEqual([]);
    expect(app.db.listEvents({ sn: SN })).toEqual([]);
    expect(app.db.queryLog({ sn: SN })).toEqual([]);
    for (const table of ["fences", "profiles", "offline_queue"]) {
      expect(app.db.sqlite.prepare(`SELECT sn FROM ${table}`).all()).toEqual([]);
    }

    // 新订阅者只应收到随后发送的探测报文，Broker 不应重放已清除的 online。
    const messages: string[] = [];
    publisher.on("message", (t, p) => { if (t === topics.online(SN)) messages.push(p.toString()); });
    await new Promise<void>((resolve, reject) => publisher.subscribe(topics.online(SN), { qos: 1 }, (err) => err ? reject(err) : resolve()));
    publisher.publish(topics.online(SN), "", { qos: 1 });
    await until(() => messages.length > 0);
    expect(messages).toEqual([""]);
  } finally {
    await fleet.stop();
    await new Promise<void>((resolve) => publisher.end(true, {}, () => resolve()));
    await rig.stop();
  }
});

it("Broker 实时更新订阅，断线期间的变更在重连时按完整集合恢复", async () => {
  const rig = await startRig({ seed: false });
  const { broker: { instance: broker }, http, app } = rig;
  const publisher = mqtt.connect(rig.broker.url, { clientId: "subscription-test" });
  try {
    await new Promise<void>((resolve) => publisher.once("connect", () => resolve()));
    const original = "SN000001";
    await waitSynced(rig, original);
    const initial = await http.get(SUBS);
    expect(initial.body).toMatchObject({ mode: "auto", mqttConnected: true, active: SERVER_SUBS.map((s) => ({ ...s, source: "auto" })), custom: [] });
    expect((await http.put(`${SUBS}/mode`, { mode: "bad" })).status).toBe(400);
    for (const topic of ["", "a\u0000b", "a\u0085b", "a b", "a/#/z", "a+/", "楼".repeat(86)]) {
      expect((await http.post(SUBS, { topic })).status).toBe(400);
    }
    expect((await http.post(SUBS, { topic: "a", qos: 2 })).status).toBe(400);
    const subscribed = new Map<string, number>();
    const removed = new Set<string>();
    broker.on("subscribe", (filters, client) => {
      if (client.id === app.cfg.mqttClientId) {
        for (const { topic, qos } of filters) subscribed.set(topic, qos);
      }
    });
    broker.on("unsubscribe", (filters, client) => {
      if (client.id === app.cfg.mqttClientId) for (const topic of filters) removed.add(topic);
    });
    expect((await http.put(`${SUBS}/mode`, { mode: "allowlist" })).body.active).toContainEqual({ topic: topics.online(original), qos: 1, source: "device", sn: original });
    await until(() => SERVER_SUBS.every(({ topic }) => removed.has(topic)));
    const filter = "lab/+/status/#";
    expect((await http.post(SUBS, { topic: filter, qos: 1 })).status).toBe(201);
    expect((await http.post(SUBS, { topic: filter })).status).toBe(409);
    expect((await http.post(SUBS, { topic: "p2/+/online" })).status).toBe(201);
    await until(() => subscribed.has("p2/+/online") && subscribed.get(filter) === 1);
    publisher.publish("p2/UNLISTED/online", ONLINE, { qos: 1 });
    publisher.publish("lab/north/status", "original", { qos: 1 });
    await until(() => app.db.queryLog({ dir: "in" }).some((r) => r.payload === "original"));
    expect((await http.get("/api/devices/UNLISTED")).status).toBe(404);
    expect(app.db.queryLog({ dir: "in", sn: "UNLISTED" })).toHaveLength(1);

    const nextClient = once(broker, "clientReady");
    const sameId = mqtt.connect(rig.broker.url, { clientId: app.cfg.mqttClientId, reconnectPeriod: 0 });
    try {
      const [client] = await nextClient;
      expect(client.id).toBe(app.cfg.mqttClientId);
      await until(() => !app.bridge.connected);
      subscribed.clear();
      expect((await http.del(`${SUBS}?topic=${encodeURIComponent(filter)}`)).status).toBe(200);
      expect((await http.req("DELETE", SUBS, { topic: "p2/+/online" })).status).toBe(200);
      expect((await http.del(`${SUBS}?topic=${encodeURIComponent(filter)}`)).status).toBe(404);
      expect((await http.post(SUBS, { topic: "lab/new" })).status).toBe(201);
      expect((await http.post("/api/devices", { sn: SN })).status).toBe(201);
      expect((await http.patch(`/api/devices/${original}`, { enabled: false })).status).toBe(200);
    } finally {
      await new Promise<void>((resolve) => sameId.end(true, {}, () => resolve()));
    }

    await until(() => subscribed.has("lab/new") && subscribed.has(topics.online(SN)), 7000, "重连恢复新订阅集");
    expect([...subscribed.keys()].sort()).toEqual(["lab/new", topics.evt(SN), topics.online(SN), topics.resp(SN), topics.telemetry(SN)].sort());
    publisher.publish("lab/new", "restored", { qos: 0 });
    await until(() => app.db.queryLog({ dir: "in" }).some((r) => r.payload === "restored"));
    expect((await http.req("DELETE", DEVICE, { clearRetained: false })).status).toBe(200);
    await until(() => removed.has(topics.online(SN)));
    expect((await http.put(`${SUBS}/mode`, { mode: "auto" })).body.active).toContainEqual({ topic: "p2/+/online", qos: 1, source: "auto" });
    await until(() => SERVER_SUBS.every(({ topic }) => subscribed.has(topic)));
    publisher.publish("p2/UNLISTED/online", ONLINE, { qos: 1 });
    await until(async () => (await http.get("/api/devices/UNLISTED")).status === 200);
  } finally {
    await new Promise<void>((resolve) => publisher.end(true, {}, () => resolve()));
    await rig.stop();
  }
});
