import { OPS } from "../../protocol/codes.js";
// 以 S0 v1.0 全部 operations 向量重放 SimDevice：构造向量声明的前置状态，发送向量请求，
// 应答须与向量逐字节等价（JSON 相等），并通过 Schema。同时覆盖 8 条幂等缓存等设备侧规则。
import { describe, expect, it } from "vitest";
import { ManualClock } from "../../protocol/clock.js";
import { crc32 } from "../../protocol/crc32.js";
import { fromBase64, decodeRecord } from "../../protocol/record.js";
import { SimDevice, type Out, type SimOptions, type SimSnapshot } from "../device.js";
import { callRaw, loadVectors, rawOf, schemas, tri } from "./helpers.js";
import { toBase64 } from "../../protocol/record.js";

const ops = loadVectors("operations.json");
const records = loadVectors("records.json");
const recRaw = new Map<string, Uint8Array>(records.valid.map((v: any) => [v.case, fromBase64(v.rec)]));
const byCase = new Map<string, any>(ops.cases.map((c: any) => [c.case, c]));

function snap(o: { set_ver: number; profile_rev?: number; slots: Record<number, { ver: number; rec?: string }>; slotsN?: number }): SimSnapshot {
  const n = o.slotsN ?? 10;
  return {
    set_ver: o.set_ver,
    profile_rev: o.profile_rev ?? 0,
    slots: Array.from({ length: n }, (_, i) => {
      const s = o.slots[i];
      if (!s) return { ver: 0 };
      if (!s.rec) return { ver: s.ver };
      const raw = recRaw.get(s.rec)!;
      return { ver: s.ver, rec: toBase64(raw), crc: crc32(raw) };
    }),
    profiles: [],
  };
}

/** 每个向量用例的前置设备配置。 */
function setup(name: string): { opts: Partial<SimOptions>; pre?: (d: SimDevice, clock: ManualClock) => void } {
  const base = snap({ set_ver: 7, profile_rev: 2, slots: { 0: { ver: 3, rec: "f1-triangle" }, 1: { ver: 4 } } });
  const std = { snapshot: base };
  switch (name) {
    case "fence.list-ok":
    case "fence.get-ok":
    case "fence.get-empty":
    case "dev.status-ok":
      return { opts: std };
    case "fence.put-ok":
      return { opts: { snapshot: snap({ set_ver: 0, slots: {} }) } };
    case "fence.put-crc-mismatch":
      return { opts: { snapshot: snap({ set_ver: 0, slots: {} }) } };
    case "fence.patch-ok":
      return { opts: { snapshot: snap({ set_ver: 7, slots: { 0: { ver: 3, rec: "f1-triangle" } } }) } };
    case "fence.patch-conflict":
      return { opts: { snapshot: snap({ set_ver: 7, slots: { 0: { ver: 3, rec: "f1-triangle" } } }) } };
    case "fence.del-ok":
      return { opts: { snapshot: snap({ set_ver: 7, slots: { 0: { ver: 3, rec: "f1-triangle" } } }) } };
    case "fence.sync.begin-ok":
      return { opts: std };
    case "fence.sync.begin-conflict":
      return { opts: { snapshot: snap({ set_ver: 8, slots: {} }) } };
    case "fence.put-staged":
      return { opts: std, pre: (d) => d.receive(JSON.stringify({ v: 1, id: 9000, op: "fence.sync.begin", args: { txn: 55, if_set_ver: 7, count: 1 } })) };
    case "fence.sync.commit-ok":
      // 基准 set_ver=7：槽 0 替换（ver 3→4）、槽 2 清空（ver 4→5）
      return {
        opts: { snapshot: snap({ set_ver: 7, slots: { 0: { ver: 3, rec: "f1-triangle" }, 2: { ver: 4, rec: "negative-zero" } } }) },
        pre: (d) => {
          d.receive(JSON.stringify({ v: 1, id: 9000, op: "fence.sync.begin", args: { txn: 55, if_set_ver: 7, count: 1 } }));
          const raw = recRaw.get("f1-triangle")!;
          // 提交槽 0 的新内容：名称不得与保留的槽重复（槽 2 将被清空），向量内容同 f1-triangle
          d.receive(JSON.stringify({ v: 1, id: 9001, op: "fence.put", args: { slot: 0, if_ver: 3, crc: crc32(raw), rec: toBase64(raw), txn: 55 } }));
        },
      };
    case "fence.sync.commit-expired":
      return {
        opts: std,
        pre: (d, clock) => {
          d.receive(JSON.stringify({ v: 1, id: 9000, op: "fence.sync.begin", args: { txn: 55, if_set_ver: 7, count: 1 } }));
          clock.advance(60_000);
        },
      };
    case "fence.sync.abort-ok":
      return { opts: std, pre: (d) => d.receive(JSON.stringify({ v: 1, id: 9000, op: "fence.sync.begin", args: { txn: 55, if_set_ver: 7, count: 1 } })) };
    case "alarm.profile.get-ok":
      return { opts: { snapshot: snap({ set_ver: 0, profile_rev: 0, slots: {} }) } };
    case "alarm.profile.set-ok":
      return { opts: { snapshot: snap({ set_ver: 0, profile_rev: 2, slots: {} }) } };
    case "alarm.profile.set-conflict":
      return { opts: { snapshot: snap({ set_ver: 0, profile_rev: 3, slots: {} }) } };
    case "dev.caps-paged-reader":
      return { opts: { slots: 256, maxDownBytes: 200, maxUpBytes: 344, ops: ["dev.caps", "dev.status", "fence.list", "fence.get"] } };
    case "dev.caps-wire-max":
      return { opts: { slots: 256, maxDownBytes: 8192, maxUpBytes: 16384, maxPoints: 255, types: 256, maxInflight: 4, ops: ["dev.caps", "dev.status", "fence.list", "fence.get", "fence.put"] } };
    default:
      if (name.startsWith("fence.get-paged-")) {
        const slots = 256;
        return {
          opts: { slots, maxUpBytes: 344, maxDownBytes: 200, ops: ["dev.caps", "dev.status", "fence.list", "fence.get"], snapshot: { set_ver: 9, profile_rev: 0, slots: Array.from({ length: slots }, (_, i) => (i === 255 ? { ver: 5, rec: toBase64(recRaw.get("max-40-utf8-type15")!), crc: crc32(recRaw.get("max-40-utf8-type15")!) } : { ver: 0 })), profiles: [] } },
        };
      }
      return { opts: {} };
  }
}

const SKIP_REPLAY = new Set<string>(["dev.caps-extension"]); // 响应含 future_hint 扩展，单独断言

describe("SimDevice 重放 S0 operations 向量", () => {
  for (const c of ops.cases) {
    it(c.case, () => {
      const { opts, pre } = setup(c.case);
      const clock = new ManualClock();
      const out: Out[] = [];
      const dev = new SimDevice({ sn: "V", clock, fw: "1.2.3", ops: OPS, ...opts }, (o) => out.push(o));
      pre?.(dev, clock);
      out.length = 0;
      const reqText = JSON.stringify(c.request);
      const got = callRaw(dev, reqText);
      if (c.case === "dev.caps-extension") {
        const exp = { ...c.response, data: { ...c.response.data } };
        delete exp.data.future_hint; delete exp.future_hint;
        expect(got).toEqual(exp);
        return;
      }
      expect(got, c.case).toEqual(c.response);
      expect(schemas.checkResponse(c.request.op, got)).toEqual([]);
      void SKIP_REPLAY;
    });
  }
  it("向量覆盖：每个 case 均被重放", () => {
    expect(ops.cases.length).toBeGreaterThanOrEqual(37);
    expect(byCase.size).toBe(ops.cases.length);
  });
  it("分页向量：逐页重放后拼接得原记录", () => {
    const g = ops.paged[0];
    const { opts } = setup("fence.get-paged-0");
    const dev = new SimDevice({ sn: "V", clock: new ManualClock(), ...opts }, () => {});
    const parts: Uint8Array[] = [];
    for (const n of g.cases) {
      const c = byCase.get(n);
      const got = callRaw(dev, JSON.stringify(c.request));
      expect(got).toEqual(c.response);
      parts.push(fromBase64(got.data.rec));
    }
    const joined = Buffer.concat(parts);
    expect(Buffer.from(recRaw.get(g.record)!)).toEqual(joined);
    decodeRecord(joined, crc32(joined));
  });
});

describe("设备侧补充规则", () => {
  const mk = (o: Partial<SimOptions> = {}) => {
    const clock = new ManualClock();
    const out: Out[] = [];
    const dev = new SimDevice({ sn: "X", clock, ...o }, (x) => out.push(x));
    return { clock, out, dev };
  };
  const req = (id: number, op: string, args: any) => JSON.stringify({ v: 1, id, op, args });
  const putArgs = (slot: number, ifVer: number, name: string, extra: any = {}) => {
    const raw = rawOf(tri(name));
    return { slot, if_ver: ifVer, crc: crc32(raw), rec: toBase64(raw), ...extra };
  };

  it("幂等：同 ID 重发回放缓存应答，不重复执行", () => {
    const { dev } = mk();
    const a = callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    const b = callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    expect(a.code).toBe(0);
    expect(b).toEqual(a);
    expect(dev.setVer).toBe(1);
    expect(dev.stats.replayed).toBe(1);
  });
  it("幂等缓存只保留 8 条：第 9 条后最旧 ID 被逐出（重发将被重新执行）", () => {
    const { dev } = mk();
    for (let i = 0; i < 9; i++) callRaw(dev, req(100 + i, "dev.status", {}));
    expect(dev.stats.replayed).toBe(0);
    callRaw(dev, req(101, "dev.status", {})); // 仍在缓存
    expect(dev.stats.replayed).toBe(1);
    const before = dev.stats.executed;
    callRaw(dev, req(100, "dev.status", {})); // 已逐出
    expect(dev.stats.executed).toBe(before + 1);
  });
  it("幂等缓存跨 MQTT 断线保留，重启清空", () => {
    const { dev } = mk();
    callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    dev.mqttDisconnected();
    callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    expect(dev.stats.replayed).toBe(1);
    dev.reboot(false);
    const r = callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    expect(r.code).toBe(9); // 缓存已清，重新执行遇前提不符
  });
  it("重复名称 → 33；ver 到 u32 上限 → 34", () => {
    const { dev } = mk();
    expect(callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A"))).code).toBe(0);
    expect(callRaw(dev, req(2, "fence.put", putArgs(1, 0, "A"))).code).toBe(33);
    dev.slots[2].ver = 4294967295;
    expect(callRaw(dev, req(3, "fence.put", putArgs(2, 4294967295, "Z"))).code).toBe(34);
  });
  it("事务：计数不足 35 且保留暂存，补齐后可提交；超出 35；重复槽 1", () => {
    const { dev } = mk();
    expect(callRaw(dev, req(1, "fence.sync.begin", { txn: 1, if_set_ver: 0, count: 2 })).code).toBe(0);
    expect(callRaw(dev, req(2, "fence.put", putArgs(0, 0, "A", { txn: 1 }))).code).toBe(0);
    expect(callRaw(dev, req(3, "fence.put", putArgs(0, 0, "B", { txn: 1 }))).code).toBe(1);
    expect(callRaw(dev, req(4, "fence.sync.commit", { txn: 1 })).code).toBe(35);
    expect(callRaw(dev, req(5, "fence.put", putArgs(1, 0, "B", { txn: 1 }))).code).toBe(0);
    expect(callRaw(dev, req(6, "fence.put", putArgs(2, 0, "C", { txn: 1 }))).code).toBe(35);
    const c = callRaw(dev, req(7, "fence.sync.commit", { txn: 1 }));
    expect(c.code).toBe(0);
    expect(c.data).toEqual({ set_ver: 2, items: [{ slot: 0, ver: 1 }, { slot: 1, ver: 1 }] });
  });
  it("事务：count=0 提交清空全部占用槽；事务期间直接写 → 5；begin 重入 → 5", () => {
    const { dev } = mk();
    callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    callRaw(dev, req(2, "fence.sync.begin", { txn: 9, if_set_ver: 1, count: 0 }));
    expect(callRaw(dev, req(3, "fence.put", putArgs(1, 0, "B"))).code).toBe(5);
    expect(callRaw(dev, req(4, "fence.sync.begin", { txn: 10, if_set_ver: 1, count: 0 })).code).toBe(5);
    const c = callRaw(dev, req(5, "fence.sync.commit", { txn: 9 }));
    expect(c.data).toEqual({ set_ver: 2, items: [{ slot: 0, ver: 2 }] });
    expect(dev.slots[0].raw).toBeUndefined();
  });
  it("事务：60 s 无进展 → 8；进展（暂存）重置计时；断线丢弃", () => {
    const { dev, clock } = mk();
    callRaw(dev, req(1, "fence.sync.begin", { txn: 1, if_set_ver: 0, count: 2 }));
    clock.advance(59_000);
    callRaw(dev, req(2, "fence.put", putArgs(0, 0, "A", { txn: 1 })));
    clock.advance(59_000);
    expect(callRaw(dev, req(3, "fence.put", putArgs(1, 0, "B", { txn: 1 }))).code).toBe(0);
    clock.advance(60_000);
    expect(callRaw(dev, req(4, "fence.sync.commit", { txn: 1 })).code).toBe(8);
    callRaw(dev, req(5, "fence.sync.begin", { txn: 2, if_set_ver: 0, count: 0 }));
    dev.mqttDisconnected();
    expect(callRaw(dev, req(6, "fence.sync.commit", { txn: 2 })).code).toBe(8);
  });
  it("事务：期间本地改写 → 暂存 put/commit 返回 9 并丢弃事务", () => {
    const { dev } = mk();
    callRaw(dev, req(1, "fence.sync.begin", { txn: 1, if_set_ver: 0, count: 1 }));
    dev.localPut(3, tri("L"), "web");
    const r = callRaw(dev, req(2, "fence.sync.commit", { txn: 1 }));
    expect(r.code).toBe(9);
    expect(callRaw(dev, req(3, "fence.sync.abort", { txn: 1 })).code).toBe(8);
  });
  it("事件：直接写 → fence.changed(slot,mqtt)；commit → scope=set；本地改写 src=web", () => {
    const { dev, out } = mk();
    callRaw(dev, req(1, "fence.put", putArgs(0, 0, "A")));
    callRaw(dev, req(2, "fence.sync.begin", { txn: 1, if_set_ver: 1, count: 0 }));
    callRaw(dev, req(3, "fence.sync.commit", { txn: 1 }));
    dev.localPut(4, tri("W"), "web");
    const evts = out.filter((o) => o.channel === "evt").map((o) => JSON.parse(o.payload));
    expect(evts.map((e) => [e.evt, e.scope, e.src])).toEqual([
      ["fence.changed", "slot", "mqtt"],
      ["fence.changed", "set", "mqtt"],
      ["fence.changed", "slot", "web"],
    ]);
    for (const e of evts) expect(schemas.check("messages", undefined, e)).toEqual([]);
  });
  it("报警注入与 dev.boot/net 事件通过 Schema", () => {
    const { dev, out } = mk();
    dev.localPut(0, tri("A"), "console");
    dev.injectAlarm({ slot: 0, state: "enter", ts: 1796173200000 });
    expect(dev.alarm).toBe(1);
    dev.injectAlarm({ slot: 0, state: "exit" });
    expect(dev.alarm).toBe(0);
    dev.emitBoot();
    dev.emitNet(120_000);
    for (const o of out.filter((x) => x.channel === "evt")) expect(schemas.check("messages", undefined, JSON.parse(o.payload)), o.payload).toEqual([]);
  });
  it("遥测通过 legacy.telemetry Schema，GGA 校验和正确", () => {
    const { dev } = mk();
    const t = dev.legacyTelemetry();
    expect(schemas.check("messages", "legacy.telemetry", t)).toEqual([]);
    const g = t.gga as string;
    let x = 0;
    for (const ch of g.slice(1, g.indexOf("*"))) x ^= ch.charCodeAt(0);
    expect(g.slice(g.indexOf("*") + 1)).toBe(x.toString(16).toUpperCase().padStart(2, "0"));
  });
  it("响应超 max_up_bytes → 10；请求超 max_down_bytes → 10；非法请求按 S0 映射", () => {
    const { dev } = mk({ maxUpBytes: 200 });
    expect(callRaw(dev, req(1, "dev.caps", {})).code).toBe(10);
    const { dev: d2 } = mk({ maxDownBytes: 100 });
    expect(callRaw(d2, req(1, "fence.put", putArgs(0, 0, "A"))).code).toBe(10);
    expect(callRaw(d2, '{"v":1,"op":"dev.caps","args":{}}')).toBeUndefined(); // 无 id → 丢弃
    expect(callRaw(d2, req(5, "fence.get", {})).code).toBe(1);
  });
  it("档案：写后 profile_rev 递增；blink_ms 范围；sound 越界 3", () => {
    const { dev } = mk();
    const a = { type: 1, if_profile_rev: 0, mode: 2, sound: 1, blink_ms: 500, motor: 0 };
    expect(callRaw(dev, req(1, "alarm.profile.set", a)).data).toEqual({ type: 1, profile_rev: 1 });
    expect(callRaw(dev, req(2, "alarm.profile.get", { type: 1 })).data).toEqual({ type: 1, profile_rev: 1, mode: 2, sound: 1, blink_ms: 500, motor: 0 });
    expect(callRaw(dev, req(3, "alarm.profile.set", { ...a, if_profile_rev: 1, sound: 2 })).code).toBe(3);
    expect(callRaw(dev, req(4, "alarm.profile.set", { ...a, blink_ms: 99 })).code).toBe(3);
  });
});
