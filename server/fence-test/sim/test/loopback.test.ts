// 服务器协议栈（DeviceSession/FenceClient/reconcile/BatchTxn/OfflineQueue）对 SimDevice 的回环测试。
import { describe, expect, it } from "vitest";
import { OfflineQueue } from "../../protocol/offlineQueue.js";
import { reconcile } from "../../protocol/sync.js";
import { planBatch, runBatch, PlanError } from "../../protocol/txn.js";
import { crc32 } from "../../protocol/crc32.js";
import { toBase64 } from "../../protocol/record.js";
import { makeLoop, rawOf, tri } from "./helpers.js";

describe("DeviceSession 重试与未知结果", () => {
  it("应答丢失 → 10 s 同 ID 重发，设备回放缓存，写只生效一次", async () => {
    const l = makeLoop();
    await l.client.getCaps();
    l.dev.faults.dropResponses = 1;
    const p = l.client.put(0, 0, rawOf(tri("A")));
    await Promise.resolve();
    expect(l.dev.setVer).toBe(1);
    l.clock.advance(10_000);
    const r = await p;
    expect(r).toMatchObject({ kind: "ok", attempts: 2 });
    expect(l.dev.setVer).toBe(1);
    expect(l.dev.stats.replayed).toBe(1);
    const tx = l.trace.filter((t) => t.dir === "tx" && t.op === "fence.put");
    expect(tx).toHaveLength(2);
    expect(tx[0].payload).toBe(tx[1].payload);
  });
  it("请求丢失 3 次重发后仍无应答 → unknown，对账可确认结果", async () => {
    const l = makeLoop();
    await l.client.getCaps();
    l.dev.faults.dropRequests = 4;
    const p = l.client.put(0, 0, rawOf(tri("A")));
    for (let i = 0; i < 3; i++) l.clock.advance(10_000);
    l.clock.advance(10_000);
    const r = await p;
    expect(r.kind).toBe("unknown");
    expect(l.dev.setVer).toBe(0);
    const rc = await reconcile(l.client);
    expect(rc.ok).toBe(true);
    expect(rc.baseline!.set_ver).toBe(0);
  });
  it("设备离线：在途请求立即 unknown；离线期间新请求 rejected", async () => {
    const l = makeLoop();
    await l.client.getCaps();
    l.dev.faults.dropRequests = 1;
    const p = l.client.status();
    l.session.setOnline(false);
    expect((await p).kind).toBe("unknown");
    expect((await l.client.status()).kind).toBe("rejected");
  });
  it("请求报文超过 max_down_bytes：本地拒绝不发送", async () => {
    const l = makeLoop({ maxDownBytes: 120 });
    await l.client.getCaps();
    const before = l.trace.filter((t) => t.dir === "tx").length;
    const r = await l.client.put(0, 0, rawOf(tri("A")));
    expect(r.kind).toBe("rejected");
    expect(l.trace.filter((t) => t.dir === "tx").length).toBe(before);
  });
  it("ID 回绕：u32 末尾后回到 0", () => {
    let saved = 0;
    const l = makeLoop();
    (l.session as any).nextIdValue = 4294967295;
    expect(l.session.allocId()).toBe(4294967295);
    expect(l.session.allocId()).toBe(0);
    void saved;
  });
});

describe("对账", () => {
  it("首次对账拉取全部占用槽与档案；二次对账只拉变化槽", async () => {
    const l = makeLoop();
    await l.client.getCaps();
    await l.client.put(0, 0, rawOf(tri("A")));
    await l.client.put(1, 0, rawOf(tri("B")));
    const r1 = await reconcile(l.client);
    expect(r1.ok).toBe(true);
    expect(r1.changedSlots.sort()).toEqual([0, 1, 2, 3, 4, 5, 6, 7, 8, 9].sort());
    expect(r1.baseline!.slots[0].rec!.view.name).toBe("A");
    expect(Object.keys(r1.baseline!.profiles)).toHaveLength(16);
    l.dev.localPut(1, tri("B2"), "web");
    const gets0 = l.trace.filter((t) => t.op === "fence.get" && t.dir === "tx").length;
    const r2 = await reconcile(l.client, { prev: r1.baseline });
    expect(r2.changedSlots).toEqual([1]);
    expect(r2.baseline!.slots[1].rec!.view.name).toBe("B2");
    expect(l.trace.filter((t) => t.op === "fence.get" && t.dir === "tx").length - gets0).toBe(1);
    expect(r2.setVerChanged).toBe(true);
  });
  it("墓碑：删除后 ver 变化被识别；档案变化触发重拉", async () => {
    const l = makeLoop();
    await l.client.getCaps();
    await l.client.put(0, 0, rawOf(tri("A")));
    const r1 = await reconcile(l.client);
    l.dev.localDelete(0);
    l.dev.localProfile(2, { mode: 2, sound: 1, blink_ms: 200, motor: 0 });
    const r2 = await reconcile(l.client, { prev: r1.baseline });
    expect(r2.changedSlots).toEqual([0]);
    expect(r2.profileChanged).toBe(true);
    expect(r2.baseline!.profiles[2].blink_ms).toBe(200);
  });
  it("分页设备（max_up 344、40 点）：readSlot 自动分页并校验 CRC", async () => {
    const l = makeLoop({ maxUpBytes: 344, maxDownBytes: 1500 });
    await l.client.getCaps();
    const pts = Array.from({ length: 40 }, (_, i) => ({ lat: 30 + Math.sin(i / 6.4) * 0.01, lon: 120 + Math.cos(i / 6.4) * 0.01 }));
    const v = tri("围栏测区界A", { points: pts, type: 15 });
    const put = await l.client.put(3, 0, rawOf(v));
    expect(put.kind).toBe("ok");
    const g = await l.client.readSlot(3);
    expect(g.kind).toBe("ok");
    if (g.kind === "ok") {
      expect(Buffer.from(g.data.raw)).toEqual(Buffer.from(rawOf(v)));
      expect(l.trace.filter((t) => t.op === "fence.get" && t.dir === "tx").length).toBeGreaterThan(1);
    }
  });
  it("分页期间槽被本地改写 → readSlot 得 code 9", async () => {
    const l = makeLoop({ maxUpBytes: 344 });
    await l.client.getCaps();
    const pts = Array.from({ length: 40 }, (_, i) => ({ lat: 30 + i * 0.0001, lon: 120 + (i % 2) * 0.0001 }));
    await l.client.put(0, 0, rawOf(tri("A", { points: pts })));
    // 第 1 页读取后改写：用 mutate 钩子在第二个 fence.get 前改写
    let n = 0;
    const orig = l.session.request.bind(l.session);
    l.session.request = (async (op: string, a: any, e?: any) => {
      if (op === "fence.get" && ++n === 2) l.dev.localPut(0, tri("A", { points: pts, enable: 0 }), "web");
      return orig(op, a, e);
    }) as any;
    const g = await l.client.readSlot(0);
    expect(g).toMatchObject({ kind: "error", code: 9 });
  });
});

describe("批量事务", () => {
  async function base() {
    const l = makeLoop();
    await l.client.getCaps();
    await l.client.put(0, 0, rawOf(tri("A")));
    await l.client.put(2, 0, rawOf(tri("C")));
    const rc = await reconcile(l.client);
    return { l, b: rc.baseline! };
  }
  it("replace + clear + add 整套事务提交成功", async () => {
    const { l, b } = await base();
    const plan = planBatch(b, new Map([[0, rawOf(tri("A2"))], [1, rawOf(tri("N"))]]));
    expect(plan.cleared).toEqual([2]);
    let t = 100;
    const r = await runBatch(l.client, plan, { allocTxn: () => ++t });
    expect(r.state).toBe("committed");
    expect(r.items!.map((i) => i.slot)).toEqual([0, 1, 2]);
    expect(l.dev.slots[2].raw).toBeUndefined();
    expect(l.dev.slots[1].raw).toBeDefined();
  });
  it("提交前设备被本地改写 → conflict，需要对账", async () => {
    const { l, b } = await base();
    const plan = planBatch(b, new Map([[0, rawOf(tri("A2"))]]));
    l.dev.localPut(5, tri("L"), "web");
    const r = await runBatch(l.client, plan, { allocTxn: () => 7 });
    expect(r).toMatchObject({ state: "conflict", needReconcile: true, code: 9 });
  });
  it("预检：名称重复/槽越界/超 max_down_bytes 不发包", async () => {
    const { b } = await base();
    expect(() => planBatch(b, new Map([[0, rawOf(tri("X"))], [1, rawOf(tri("X"))]]))).toThrow(PlanError);
    expect(() => planBatch(b, new Map([[10, rawOf(tri("X"))]]))).toThrow(PlanError);
    expect(() => planBatch(b, new Map([[0, rawOf(tri("X"))]]), 100)).toThrow(PlanError);
  });
  it("commit 应答丢失 → unknown + needReconcile，对账看到已提交", async () => {
    const { l, b } = await base();
    const plan = planBatch(b, new Map([[0, rawOf(tri("A2"))]]));
    const orig = l.session.request.bind(l.session);
    l.session.request = (async (op: string, args: any, e?: any) => {
      if (op === "fence.sync.commit") l.dev.faults.dropResponses = 4; // 提交生效但应答全部丢失
      return orig(op, args, e);
    }) as any;
    const p = runBatch(l.client, plan, { allocTxn: () => 9 });
    for (let i = 0; i < 40; i++) {
      await Promise.resolve();
      l.clock.advance(10_000);
    }
    const r = await p;
    expect(r).toMatchObject({ state: "unknown", needReconcile: true });
    const rc = await reconcile(l.client, { prev: b });
    expect(rc.ok).toBe(true);
    expect(rc.baseline!.set_ver).toBe(b.set_ver + 2);
    expect(rc.baseline!.slots[0].rec!.view.name).toBe("A2");
  });
});

describe("离线排队 TTL", () => {
  async function setup() {
    const l = makeLoop();
    await l.client.getCaps();
    await l.client.put(0, 0, rawOf(tri("A")));
    let rc = await reconcile(l.client);
    return { l, base: () => rc.baseline, refresh: async () => void (rc = await reconcile(l.client, { prev: rc.baseline })) };
  }
  it("TTL 内且前提仍有效 → 发送成功", async () => {
    const { l, base, refresh } = await setup();
    const q = new OfflineQueue(() => l.clock.now());
    const raw = rawOf(tri("A", { enable: 0 }));
    q.enqueue("T1", { op: "fence.put", args: { slot: 0, if_ver: 1, crc: crc32(raw), rec: toBase64(raw) } });
    l.clock.advance(299_999);
    const items = await q.drain("T1", l.client, base, refresh);
    expect(items[0].status).toBe("done");
  });
  it("设备同时上线时，一台设备的慢应答不阻塞另一台设备的离线队列", async () => {
    const first = await setup();
    const second = await setup();
    const q = new OfflineQueue(() => first.l.clock.now());
    const intent = { op: "fence.patch", args: { slot: 0, if_ver: 1, enable: 0 } } as const;
    q.enqueue("T1", intent);
    q.enqueue("T2", intent);
    first.l.dev.faults.dropResponses = 1;
    const pending = q.drain("T1", first.l.client, first.base);
    const sent = await q.drain("T2", second.l.client, second.base);
    first.l.clock.advance(10_000);
    expect((await pending)[0].status).toBe("done");
    expect(sent[0]?.status).toBe("done");
  });
  it("恰好到 TTL（now>=expires_at）→ expired 不发送", async () => {
    const { l, base } = await setup();
    const q = new OfflineQueue(() => l.clock.now());
    const raw = rawOf(tri("A", { enable: 0 }));
    q.enqueue("T1", { op: "fence.put", args: { slot: 0, if_ver: 1, crc: crc32(raw), rec: toBase64(raw) } });
    l.clock.advance(300_000);
    const sent0 = l.trace.filter((t) => t.dir === "tx").length;
    const items = await q.drain("T1", l.client, base);
    expect(items[0].status).toBe("expired");
    expect(l.trace.filter((t) => t.dir === "tx").length).toBe(sent0);
  });
  it("离线期间设备被本地改写 → 前提过期 conflict，不发送不自动改前提", async () => {
    const { l, base, refresh } = await setup();
    const q = new OfflineQueue(() => l.clock.now());
    q.enqueue("T1", { op: "fence.patch", args: { slot: 0, if_ver: 1, enable: 0 } });
    l.dev.localPut(0, tri("A", { enable: 1, led_warn: 0 }), "web");
    await refresh();
    const items = await q.drain("T1", l.client, base);
    expect(items[0].status).toBe("conflict");
    expect(l.dev.slots[0].ver).toBe(2);
  });
  it("sweep 将过期待处理项置 expired；discardAll 丢弃（SN 复用）", async () => {
    const { l } = await setup();
    const q = new OfflineQueue(() => l.clock.now());
    q.enqueue("T1", { op: "fence.del", args: { slot: 0, if_ver: 1 } });
    q.enqueue("T2", { op: "fence.del", args: { slot: 0, if_ver: 1 } });
    l.clock.advance(300_000);
    expect(q.sweep()).toBe(2);
    q.enqueue("T1", { op: "fence.del", args: { slot: 0, if_ver: 1 } });
    q.discardAll("T1", "SN 重新登记");
    expect(q.list("T1").map((i) => i.status)).toEqual(["expired", "discarded"]);
  });
});

describe("S0 §2.3 兼容旧版 N3a dev.caps", () => {
  it("旧版 N3a 设备缺少 ops/limits/fw 时仍可对账 dev.status 且不发 fence.list", async () => {
    const l = makeLoop();
    const orig = l.dev.receive.bind(l.dev);
    l.dev.receive = (raw: string) => {
      const parsed = JSON.parse(raw) as { id: number; op: string };
      if (parsed.op === "dev.caps") {
        l.session.handleResponse(
          JSON.stringify({
            v: 1,
            id: parsed.id,
            code: 0,
            msg: "ok",
            data: { slots: 0, max_points: 0, types: 0, sounds: 0, proto: [1] },
          }),
        );
        return;
      }
      orig(raw);
    };
    const r = await reconcile(l.client, { now: () => l.clock.now() });
    expect(r.ok).toBe(true);
    expect(r.baseline?.caps.fw).toBe("legacy-n3a");
    expect(r.baseline?.caps.limits.slots).toBe(0);
    expect(l.client.supports("dev.status")).toBe(true);
    expect(l.client.supports("fence.list")).toBe(false);
    expect(l.trace.some((t) => t.dir === "tx" && t.op === "fence.list")).toBe(false);
  });
});
