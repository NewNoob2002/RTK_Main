// 测设备：本工具扮演 S0 服务器，经 MQTT 对真实设备（或模拟器）执行协议用例。
// 只读/安全用例默认运行；会改变设备状态的用例需 --write（仅使用空闲槽并在结束时清理）。
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { crc32 } from "../protocol/crc32.js";
import { CA3_OPS, CA3_TARGETS, V11_OPS } from "../protocol/codes.js";
import { inspectCaPem, sha256Hex } from "../protocol/ca3.js";
import { encodeRecord, toBase64, type RecordView } from "../protocol/record.js";
import { parseStrict } from "../protocol/json.js";
import type { Schemas } from "../protocol/schemas.js";
import { describe, type ApiResult } from "../protocol/client.js";
import { assert, eq, Skip, type CaseDef } from "./runner.js";
import type { ServerSide } from "./serverSide.js";

function generateTestCerts(): { caPem: string; leafPem: string } | null {
  const dir = mkdtempSync(path.join(tmpdir(), "fence-ca3-cf-"));
  try {
    const caKey = path.join(dir, "ca.key");
    const caCert = path.join(dir, "ca.pem");
    const leafKey = path.join(dir, "leaf.key");
    const leafCert = path.join(dir, "leaf.pem");
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "365", "-subj", "/CN=FenceTest CA3 Conformance", "-addext", "basicConstraints=critical,CA:TRUE", "-keyout", caKey, "-out", caCert], { stdio: "pipe" });
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "365", "-subj", "/CN=leaf.invalid", "-addext", "basicConstraints=critical,CA:FALSE", "-keyout", leafKey, "-out", leafCert], { stdio: "pipe" });
    return { caPem: readFileSync(caCert, "utf8"), leafPem: readFileSync(leafCert, "utf8") };
  } catch {
    return null;
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

const view = (name: string, o: Partial<RecordView> = {}): RecordView => ({
  name,
  enable: 1,
  led_warn: 1,
  beep_warn: 1,
  motor_warn: 0,
  warn_type: 1,
  type: 0,
  points: [
    { lat: 10, lon: 10 },
    { lat: 10, lon: 10.01 },
    { lat: 10.01, lon: 10 },
  ],
  ...o,
});

export interface DeviceSuiteOptions {
  schemas: Schemas;
  specDir: string;
  /** 测试用围栏名前缀 */
  prefix?: string;
}

function ok<T>(r: ApiResult<T>, what: string): T & {} {
  if (r.kind !== "ok") throw new Error(`${what} 失败：${describe(r)}`);
  if (r.schemaErrors.length) throw new Error(`${what} 应答 Schema 不符：${r.schemaErrors.join("; ")}`);
  return r.data as T & {};
}
function code(r: ApiResult<unknown>, expected: number, what: string): void {
  if (r.kind === "error") {
    eq(r.code, expected, `${what} 错误码`);
    if (r.schemaErrors.length) throw new Error(`${what} 错误应答 Schema 不符：${r.schemaErrors.join("; ")}`);
    return;
  }
  throw new Error(`${what}：期望错误码 ${expected}，实际 ${describe(r)}`);
}

export function deviceSuite(s: ServerSide, o: DeviceSuiteOptions): CaseDef[] {
  const f = s.fence;
  const pre = o.prefix ?? "cf-";
  const vec = (n: string): any => parseStrict(readFileSync(path.join(o.specDir, "vectors", n), "utf8")).value;
  let slots = 0;
  let free: number[] = [];
  const touched = new Set<number>();
  let profileSaved: { type: number; p: any } | undefined;

  // 记录本工具开启过的事务；用例失败可能遗留未结事务，下次列表前先 abort，避免设备 BUSY 级联失败
  const openTxns = new Set<number>();
  const begin = async (txn: number, ifSetVer: number, count: number) => {
    const r = await f.begin(txn, ifSetVer, count);
    if (r.kind === "ok") openTxns.add(txn);
    return r;
  };
  const refreshList = async () => {
    for (const t of openTxns) await f.abort(t);
    openTxns.clear();
    const l = ok(await f.list(), "fence.list");
    free = l.items.filter((i) => i.crc === undefined).map((i) => i.slot);
    return l;
  };
  /** 删除测试写入的围栏，释放槽位（尽力而为）。 */
  const drop = async (...sls: number[]): Promise<void> => {
    const l = await f.list();
    if (l.kind !== "ok") return;
    for (const sl of sls) {
      const it = l.data.items[sl];
      if (it && it.crc !== undefined) await f.del(sl, it.ver);
    }
  };
  const scratch = (n = 0): number => {
    if (free.length <= n) throw new Skip(`没有足够的空闲槽（需要 ${n + 1}）`);
    const sl = free.at(-1 - n)!;
    touched.add(sl);
    return sl;
  };

  const cases: CaseDef[] = [
    {
      id: "D-ONLINE",
      title: "online 主题含保留的 {online:true}，并符合 Schema",
      ref: "S0 §2.3",
      async run() {
        const last = s.online.at(-1);
        assert(last, "订阅后未收到保留的 online 消息");
        const errs = o.schemas.check("messages", "online", last.json);
        assert(errs.length === 0, `online Schema 不符：${errs[0]?.message}`);
        assert(last.json.online === true, "online 应为 true");
      },
    },
    {
      id: "D-CAPS",
      title: "dev.caps 应答合法，limits 自洽，声明 proto 含 1",
      ref: "S0 §4.1",
      async run() {
        const c = ok(await f.getCaps(), "dev.caps");
        assert(c.proto.includes(1), `proto 必须含 1：${JSON.stringify(c.proto)}`);
        const L = c.limits;
        assert(L.slots >= 1 && L.max_points >= 3 && L.max_inflight >= 1, "limits 取值非法");
        assert(L.max_up_bytes > 152 + 12, `max_up_bytes=${L.max_up_bytes} 小于最小分页容量`);
        slots = L.slots;
        assert(f.supports("fence.list") && f.supports("fence.get"), "必须支持 fence.list 与 fence.get");
        return `fw=${c.fw} slots=${L.slots} max_points=${L.max_points} up=${L.max_up_bytes} down=${L.max_down_bytes}`;
      },
    },
    {
      id: "D-STATUS",
      title: "dev.status 应答合法",
      ref: "S0 §4.2",
      async run() {
        const st = ok(await f.status(), "dev.status");
        assert([0, 1, 2].includes(st.alarm), "alarm 取值 0/1/2");
        return `net=${st.net} fix=${st.fix} set_ver=${st.set_ver}`;
      },
    },
    {
      id: "D-V11-STATUS",
      title: "v1.1 dev.status 包含 profile_rev，健康字段符合扩展 Schema",
      ref: "v1.1 §3",
      async run() {
        if (!V11_OPS.some((op) => f.supports(op))) throw new Skip("设备未声明 v1.1 操作");
        const st = ok(await f.status(), "dev.status");
        assert(st.profile_rev !== undefined, "v1.1 dev.status 须包含 profile_rev");
      },
    },
    {
      id: "D-V11-PROFILES",
      title: "alarm.profile.list 单包、完整、升序，与逐项结果一致",
      ref: "v1.1 §2.1",
      async run() {
        if (!f.supports("alarm.profile.list")) throw new Skip("设备未声明 alarm.profile.list");
        const from = s.trace.length;
        const list = ok(await f.profileList(), "alarm.profile.list");
        eq(list.items.length, f.caps!.limits.types, "档案数");
        const response = s.trace.slice(from).find((t) => t.dir === "rx" && t.op === "alarm.profile.list");
        assert(response?.bytes && response.bytes <= Math.min(1024, f.caps!.limits.max_up_bytes), "档案应答超过单包上限");
        if (f.supports("alarm.profile.get")) {
          const single = ok(await f.profileGet(0), "alarm.profile.get");
          eq(single.profile_rev, list.profile_rev, "档案全表修订号");
          for (const key of ["type", "mode", "sound", "blink_ms", "motor"] as const) {
            eq(single[key], list.items[0][key], `档案 0 ${key}`);
          }
        }
      },
    },
    {
      id: "D-V11-TELEMETRY",
      title: "p2/<SN>/telemetry 遵守主题、包长、QoS 及 Schema",
      ref: "v1.1 §4",
      async run() {
        if (!V11_OPS.some((op) => f.supports(op))) throw new Skip("设备未声明 v1.1 操作");
        const t = await s.waitTelemetry();
        assert(t, "12 秒内未收到结构化遥测，请确认设备遥测间隔");
        eq(t.qos, 0, "遥测 QoS");
        eq(t.retain, false, "遥测不会保留");
        assert(Buffer.byteLength(t.text) <= 1024, "遥测超过 1024 B");
        const errs = o.schemas.check("v1_1", "telemetry", t.json ?? null);
        assert(errs.length === 0, `遥测 Schema 不符：${errs[0]?.message}`);
      },
    },
    {
      id: "W-V11-REMOTE",
      title: "alarm.remote 严格校验 active，启动后停止并查询状态",
      ref: "v1.1 §2.2",
      mutates: true,
      async run() {
        if (!f.supports("alarm.remote")) throw new Skip("设备未声明 alarm.remote");
        if (ok(await f.status(), "dev.status").remote_alarm === 1) throw new Skip("设备已有远程报警");
        for (const [value, expected] of [['"1"', 1], ["1.0", 1], ["2", 3]] as const) {
          const id = s.session.allocId();
          const bad = await s.raw(`{"v":1,"id":${id},"op":"alarm.remote","args":{"active":${value}}}`, id);
          eq(bad.json.code, expected, `active=${value} 错误码`);
        }
        try {
          eq(ok(await f.remoteAlarm(1), "启动远程报警").active, 1, "启动应答");
          const active = ok(await f.status(), "dev.status").remote_alarm;
          if (active !== undefined) eq(active, 1, "状态为已启动");
        } finally {
          eq(ok(await f.remoteAlarm(0), "停止远程报警").active, 0, "停止应答");
        }
        const active = ok(await f.status(), "dev.status").remote_alarm;
        if (active !== undefined) eq(active, 0, "状态为已停止");
      },
    },
    {
      id: "D-LIST",
      title: "fence.list 条目升序、覆盖全部槽、空槽无 crc、set_ver 与 status 一致",
      ref: "S0 §4.3",
      async run() {
        const l = await refreshList();
        eq(l.items.length, slots, "条目数应等于 limits.slots");
        l.items.forEach((it, i) => eq(it.slot, i, "槽号升序"));
        const st = ok(await f.status(), "dev.status");
        eq(l.set_ver, st.set_ver, "list.set_ver 与 status.set_ver");
        return `${l.items.filter((i) => i.crc !== undefined).length}/${slots} 槽占用`;
      },
    },
    {
      id: "D-GET",
      title: "fence.get（含分页重组）：CRC 与 list 一致，记录通过解码规则",
      ref: "S0 §4.4, 附录 A",
      async run() {
        const l = await refreshList();
        const occ = l.items.filter((i) => i.crc !== undefined).slice(0, 4);
        if (!occ.length) throw new Skip("设备无已占用槽");
        for (const it of occ) {
          const r = await f.readSlot(it.slot);
          assert(r.kind === "ok", `槽 ${it.slot} 读取失败：${describe(r)}`);
          eq(r.data.crc, it.crc, `槽 ${it.slot} crc`);
          eq(r.data.ver, it.ver, `槽 ${it.slot} ver`);
        }
        return `核对 ${occ.length} 槽`;
      },
    },
    {
      id: "D-GET-EMPTY",
      title: "读空槽 → code 32",
      ref: "S0 §5",
      async run() {
        await refreshList();
        if (!free.length) throw new Skip("没有空槽");
        const r = await f.session.request("fence.get", { slot: free[0] });
        assert(r.kind === "response", "无应答");
        eq(r.resp.code, 32, "空槽错误码");
      },
    },
    {
      id: "D-GET-RANGE",
      title: "槽号越界 → code 3",
      ref: "S0 §5",
      async run() {
        const r = await f.session.request("fence.get", { slot: slots });
        assert(r.kind === "response", "无应答");
        eq(r.resp.code, 3, "越界错误码");
      },
    },
    {
      id: "D-GET-PAGE-RANGE",
      title: "page ≥ pages → code 3；page≥1 缺 if_ver → code 1",
      ref: "S0 §4.4",
      async run() {
        const l = await refreshList();
        const it = l.items.find((i) => i.crc !== undefined);
        if (!it) throw new Skip("无已占用槽");
        const r1 = await f.session.request("fence.get", { slot: it.slot, page: 999, if_ver: it.ver });
        assert(r1.kind === "response", "无应答");
        assert(r1.resp.code === 3 || r1.resp.code === 9, `page 越界应为 3，实际 ${r1.resp.code}`);
        const r2 = await f.session.request("fence.get", { slot: it.slot, page: 1 });
        assert(r2.kind === "response", "无应答");
        assert(r2.resp.code === 1 || r2.resp.code === 3, `page≥1 缺 if_ver 应为 1（或单页时 3），实际 ${r2.resp.code}`);
      },
    },
    {
      id: "D-VERSION",
      title: "未知协议版本 v:2 → code 2，应答 v=1",
      ref: "S0 §3.1",
      async run() {
        const id = s.session.allocId();
        const c = await s.raw(JSON.stringify({ v: 2, id, op: "dev.status", args: {} }), id);
        eq(c.json.code, 2, "code");
        eq(c.json.v, 1, "应答 v");
        eq(c.json.id, id, "id 回显");
      },
    },
    {
      id: "D-UNKNOWN-OP",
      title: "未知操作 → code 2",
      ref: "S0 §3.1",
      async run() {
        const id = s.session.allocId();
        const c = await s.raw(JSON.stringify({ v: 1, id, op: "cfg.future", args: {} }), id);
        eq(c.json.code, 2, "code");
      },
    },
    {
      id: "D-BAD-REQUEST",
      title: "参数类型错误/缺失 → code 1；数值越界 → code 3",
      ref: "S0 §3.3",
      async run() {
        let id = s.session.allocId();
        let c = await s.raw(JSON.stringify({ v: 1, id, op: "fence.get", args: { slot: "0" } }), id);
        eq(c.json.code, 1, "slot 为字符串");
        id = s.session.allocId();
        c = await s.raw(JSON.stringify({ v: 1, id, op: "fence.get", args: {} }), id);
        eq(c.json.code, 1, "缺 slot");
        id = s.session.allocId();
        c = await s.raw(`{"v":1,"id":${id},"op":"fence.get","args":{"slot":0.0}}`, id);
        eq(c.json.code, 1, "整数写成小数");
        id = s.session.allocId();
        c = await s.raw(JSON.stringify({ v: 1, id, op: "fence.get", args: { slot: -1 } }), id);
        assert(c.json.code === 3 || c.json.code === 1, `slot=-1 应为 3（或 1），实际 ${c.json.code}`);
      },
    },
    {
      id: "D-DUP-KEY",
      title: "重复 JSON 键的请求被拒绝（code 1）或丢弃",
      ref: "S0 §3.1 严格 JSON",
      async run() {
        const id = s.session.allocId();
        const payload = `{"v":1,"id":${id},"op":"dev.status","args":{},"args":{}}`;
        try {
          const c = await s.raw(payload, id, 2500);
          eq(c.json.code, 1, "重复键应判 code 1");
        } catch {
          // 无法确认合法 → 丢弃亦可接受
          return "设备静默丢弃（可接受）";
        }
      },
    },
    {
      id: "D-NO-ID-DROP",
      title: "无可提取 id 的请求不得产生应答",
      ref: "S0 §3.1",
      async run() {
        const before = s.trace.length;
        s.sendNoReply('{"v":1,"op":"dev.status","args":{}}');
        s.sendNoReply("not json at all");
        await new Promise((r) => setTimeout(r, 800));
        // 此后设备仍应正常工作
        ok(await f.status(), "后续 dev.status");
        assert(s.trace.slice(before).every((e) => e.dir !== "rx" || e.id !== undefined), "不应出现无 id 应答");
      },
    },
    {
      id: "D-IDEMP-READ",
      title: "同 id 同载荷重放返回逐字相同的缓存应答",
      ref: "S0 §3.2 幂等缓存",
      async run() {
        const id = s.session.allocId();
        const p = JSON.stringify({ v: 1, id, op: "dev.status", args: {} });
        const a = await s.raw(p, id);
        const b = await s.raw(p, id);
        eq(b.text, a.text, "重放应答");
      },
    },
    {
      id: "D-PUT-CRC",
      title: "fence.put CRC 不符 → code 4，设备状态不变",
      ref: "S0 §4.5",
      async run() {
        await refreshList();
        if (!free.length) throw new Skip("没有空闲槽");
        const sl = free.at(-1)!;
        const before = ok(await f.list(), "list");
        const raw = encodeRecord(view(pre + "crc"));
        const r = await f.session.request("fence.put", { slot: sl, if_ver: before.items[sl].ver, crc: (crc32(raw) ^ 1) >>> 0, rec: toBase64(raw) });
        assert(r.kind === "response", "无应答");
        eq(r.resp.code, 4, "code");
        const after = ok(await f.list(), "list");
        eq(after.set_ver, before.set_ver, "set_ver 不应变化");
      },
    },
    {
      id: "D-PUT-INVALID-RECORDS",
      title: "S0 向量中的非法记录全部被正确错误码拒绝",
      ref: "S0 附录 A / records.json",
      async run() {
        const l = await refreshList();
        if (!free.length) throw new Skip("没有空闲槽");
        const sl = free.at(-1)!;
        const bad = vec("records.json").invalid as Array<{ case: string; rec: string; crc: number; code: number }>;
        const fails: string[] = [];
        for (const v of bad) {
          const r = await f.session.request("fence.put", { slot: sl, if_ver: l.items[sl].ver, crc: v.crc, rec: v.rec });
          if (r.kind !== "response") fails.push(`${v.case}: 无应答`);
          else if (r.resp.code !== v.code) fails.push(`${v.case}: 期望 ${v.code} 实际 ${r.resp.code}`);
        }
        assert(fails.length === 0, fails.join("; "));
        const after = ok(await f.list(), "list");
        eq(after.set_ver, l.set_ver, "拒绝后 set_ver 不变");
        return `${bad.length} 条`;
      },
    },
    {
      id: "D-PRECOND",
      title: "if_ver 与设备版本不符 → code 9，data 含 {slot,ver,set_ver}",
      ref: "S0 §6 版本与冲突",
      async run() {
        const l = await refreshList();
        const sl = l.items[l.items.length - 1];
        const raw = encodeRecord(view(pre + "pre"));
        const r = await f.put(sl.slot, sl.ver + 1000, raw);
        code(r, 9, "put 过期 if_ver");
        if (r.kind === "error") {
          assert(r.data.slot === sl.slot && typeof r.data.ver === "number" && typeof r.data.set_ver === "number", `冲突 data 形态不符：${JSON.stringify(r.data)}`);
          eq(r.data.ver, sl.ver, "冲突 data.ver 应为设备当前版本");
        }
        eq(ok(await f.list(), "list").set_ver, l.set_ver, "set_ver 不变");
      },
    },
    {
      id: "D-PROFILE-GET",
      title: "alarm.profile.get 合法且 profile_rev 自洽",
      ref: "S0 §4.9",
      async run() {
        if (!f.supports("alarm.profile.get")) throw new Skip("设备未声明 alarm.profile.get");
        const p = ok(await f.profileGet(0), "profile.get");
        assert(p.mode >= 0 && p.mode <= 3, "mode 0..3");
        const st = ok(await f.status(), "status");
        if (st.profile_rev !== undefined) eq(st.profile_rev, p.profile_rev, "status.profile_rev 与 profile.get 一致");
      },
    },
    {
      id: "D-PROFILE-BAD",
      title: "alarm.profile.get 参数非法 → code 1/3",
      ref: "S0 §4.9",
      async run() {
        if (!f.supports("alarm.profile.get")) throw new Skip("设备未声明 alarm.profile.get");
        const id = s.session.allocId();
        const c = await s.raw(JSON.stringify({ v: 1, id, op: "alarm.profile.get", args: { type: "x" } }), id);
        eq(c.json.code, 1, "type 非整数");
      },
    },

    // ------------------------------------------------------------------ 写用例
    {
      id: "W-PUT-GET",
      title: "fence.put 到空闲槽：ver+1、set_ver+1，读回一致，并产生 fence.changed 事件",
      ref: "S0 §4.5, §7",
      mutates: true,
      async run() {
        const l = await refreshList();
        const sl = scratch();
        const base = l.items[sl];
        const raw = encodeRecord(view(pre + "put"));
        const evFrom = s.events.length;
        const r = ok(await f.put(sl, base.ver, raw), "fence.put");
        eq(r.slot, sl, "slot");
        eq(r.ver, base.ver + 1, "ver");
        eq(r.set_ver, l.set_ver + 1, "set_ver");
        const g = await f.readSlot(sl);
        assert(g.kind === "ok", `读回失败：${describe(g)}`);
        eq(Buffer.from(g.data.raw).toString("hex"), Buffer.from(raw).toString("hex"), "读回记录");
        const ev = await s.waitEvent((j) => j.evt === "fence.changed" && j.slot === sl, 4000, evFrom);
        if (ev) {
          const errs = o.schemas.check("messages", undefined, ev);
          assert(errs.length === 0, `fence.changed Schema 不符：${errs[0]?.message}`);
          eq(ev.src, "mqtt", "事件 src");
        } else return "（警告：4 s 内未收到 fence.changed；事件允许丢失）";
      },
    },
    {
      id: "W-IDEMP-WRITE",
      title: "写请求同 id 重放：返回缓存应答且不重复执行",
      ref: "S0 §3.2",
      mutates: true,
      async run() {
        const l = await refreshList();
        const sl = scratch(0);
        const raw = encodeRecord(view(pre + "idem"));
        const id = s.session.allocId();
        const p = JSON.stringify({ v: 1, id, op: "fence.put", args: { slot: sl, if_ver: l.items[sl].ver, crc: crc32(raw), rec: toBase64(raw) } });
        const a = await s.raw(p, id);
        const sv = ok(await f.list(), "list").set_ver;
        const b = await s.raw(p, id);
        eq(b.text, a.text, "重放应答");
        eq(ok(await f.list(), "list").set_ver, sv, "重放不得再次推进 set_ver");
      },
    },
    {
      id: "W-DUP-NAME",
      title: "不同槽使用相同名称（UTF-8 字节比较）→ code 33",
      ref: "S0 §4.5",
      mutates: true,
      async run() {
        const l = await refreshList();
        const a = scratch(0);
        const b = scratch(1);
        const name = pre + "dup";
        ok(await f.put(a, l.items[a].ver, encodeRecord(view(name))), "put A");
        const r = await f.put(b, l.items[b].ver, encodeRecord(view(name)));
        code(r, 33, "put 重名");
      },
    },
    {
      id: "W-PATCH",
      title: "fence.patch 修改 enable：ver+1，读回一致",
      ref: "S0 §4.6",
      mutates: true,
      async run() {
        if (!f.supports("fence.patch")) throw new Skip("设备未声明 fence.patch");
        const l = await refreshList();
        const sl = scratch(0);
        ok(await f.put(sl, l.items[sl].ver, encodeRecord(view(pre + "patch"))), "put");
        const cur = (ok(await f.list(), "list")).items[sl];
        const r = ok(await f.patch(sl, cur.ver, { enable: 0 }), "patch");
        eq(r.ver, cur.ver + 1, "ver");
        const g = await f.readSlot(sl);
        assert(g.kind === "ok", "读回失败");
        eq(g.data.view.enable, 0, "enable");
      },
    },
    {
      id: "W-DEL",
      title: "fence.del：ver+1，读空槽 → 32",
      ref: "S0 §4.7",
      mutates: true,
      async run() {
        const l = await refreshList();
        const sl = scratch(0);
        ok(await f.put(sl, l.items[sl].ver, encodeRecord(view(pre + "del"))), "put");
        const cur = ok(await f.list(), "list").items[sl];
        const r = ok(await f.del(sl, cur.ver), "del");
        eq(r.ver, cur.ver + 1, "ver");
        const g = await f.session.request("fence.get", { slot: sl });
        assert(g.kind === "response", "无应答");
        eq(g.resp.code, 32, "已删除槽读取");
      },
    },
    {
      id: "W-TXN-COMMIT",
      title: "批量事务：begin → 暂存 put → commit，原子生效且 set_ver 按写入槽数推进",
      ref: "S0 §4.8",
      mutates: true,
      async run() {
        if (!f.supports("fence.sync.begin")) throw new Skip("设备未声明批量事务");
        const l = await refreshList();
        const a = scratch(0);
        const b = scratch(1);
        const txn = 1000 + Math.floor(Math.random() * 1000);
        // commit 是整套替换：未暂存的已占用槽会被清空，因此必须把现有围栏原样重新暂存，避免破坏设备数据。
        const keep = l.items.filter((i) => i.crc !== undefined && i.slot !== a && i.slot !== b);
        const count = keep.length + 2;
        ok(await begin(txn, l.set_ver, count), "begin");
        for (const it of keep) {
          const cur = await f.readSlot(it.slot);
          assert(cur.kind === "ok", `读取现有槽 ${it.slot} 失败`);
          ok(await f.put(it.slot, it.ver, cur.data.raw, txn), `staged put 保留槽 ${it.slot}`);
        }
        const ra = ok(await f.put(a, l.items[a].ver, encodeRecord(view(pre + "tx-a")), txn), "staged put A");
        eq(ra.txn, txn, "staged 回显 txn");
        const mid = ok(await f.list(), "list").set_ver;
        eq(mid, l.set_ver, "暂存期间 set_ver 不变");
        ok(await f.put(b, l.items[b].ver, encodeRecord(view(pre + "tx-b")), txn), "staged put B");
        const c = ok(await f.commit(txn), "commit");
        eq(c.set_ver, l.set_ver + count, "commit set_ver（每个写入槽 +1，含原样保留的槽）");
        eq(c.items.map((i) => i.slot), [...keep.map((i) => i.slot), a, b].sort((x, y) => x - y), "items 升序");
      },
    },
    {
      id: "W-TXN-ABORT",
      title: "abort 丢弃暂存；之后 commit → code 8",
      ref: "S0 §4.8",
      mutates: true,
      async run() {
        if (!f.supports("fence.sync.begin")) throw new Skip("设备未声明批量事务");
        const l = await refreshList();
        const a = scratch(0);
        const txn = 2000 + Math.floor(Math.random() * 1000);
        ok(await begin(txn, l.set_ver, 1), "begin");
        ok(await f.put(a, l.items[a].ver, encodeRecord(view(pre + "ab")), txn), "staged put");
        ok(await f.abort(txn), "abort");
        eq(ok(await f.list(), "list").set_ver, l.set_ver, "abort 后 set_ver 不变");
        code(await f.commit(txn), 8, "abort 后 commit");
      },
    },
    {
      id: "W-TXN-COUNT",
      title: "commit 数量与 begin.count 不符 → code 35",
      ref: "S0 §4.8",
      mutates: true,
      async run() {
        if (!f.supports("fence.sync.begin")) throw new Skip("设备未声明批量事务");
        const l = await refreshList();
        const a = scratch(0);
        const txn = 3000 + Math.floor(Math.random() * 1000);
        ok(await begin(txn, l.set_ver, 2), "begin");
        ok(await f.put(a, l.items[a].ver, encodeRecord(view(pre + "cnt")), txn), "staged put");
        code(await f.commit(txn), 35, "少于 count 的 commit");
        await f.abort(txn);
      },
    },
    {
      id: "W-TXN-CONFLICT",
      title: "begin 的 if_set_ver 过期 → code 9，data 含 set_ver",
      ref: "S0 §4.8",
      mutates: true,
      async run() {
        if (!f.supports("fence.sync.begin")) throw new Skip("设备未声明批量事务");
        const l = await refreshList();
        const r = await begin(4000 + Math.floor(Math.random() * 1000), l.set_ver + 1000, 1);
        code(r, 9, "begin 过期");
        if (r.kind === "error") eq(r.data.set_ver, l.set_ver, "data.set_ver");
      },
    },
    {
      id: "W-TXN-TIMEOUT",
      title: "事务 60 s 无进展 → 超时，commit → code 8",
      ref: "S0 §4.8 / §3.4",
      slow: true,
      mutates: true,
      async run() {
        if (!f.supports("fence.sync.begin")) throw new Skip("设备未声明批量事务");
        const l = await refreshList();
        const txn = 5000 + Math.floor(Math.random() * 1000);
        ok(await begin(txn, l.set_ver, 1), "begin");
        await new Promise((r) => setTimeout(r, 61_000));
        code(await f.commit(txn), 8, "超时后 commit");
      },
    },
    {
      id: "W-PROFILE",
      title: "alarm.profile.set：profile_rev+1；过期 if_profile_rev → code 9",
      ref: "S0 §4.10",
      mutates: true,
      async run() {
        if (!f.supports("alarm.profile.set")) throw new Skip("设备未声明 alarm.profile.set");
        const type = 0;
        const cur = ok(await f.profileGet(type), "profile.get");
        profileSaved = { type, p: cur };
        const next = { mode: (cur.mode + 1) % 4, sound: cur.sound, blink_ms: cur.blink_ms, motor: cur.motor === 1 ? 0 : 1 };
        const r = ok(await f.profileSet(type, cur.profile_rev, next), "profile.set");
        eq(r.profile_rev, cur.profile_rev + 1, "profile_rev");
        const back = ok(await f.profileGet(type), "profile.get");
        eq(back.mode, next.mode, "mode 读回");
        const stale = await f.profileSet(type, cur.profile_rev, next);
        code(stale, 9, "过期 if_profile_rev");
        if (stale.kind === "error") eq(stale.data.profile_rev, cur.profile_rev + 1, "冲突 data.profile_rev");
      },
    },
    {
      id: "CA-GET-READ",
      title: "CA3 cfg.ca.get：三目标元数据符合 ca3.json（未宣告 CA3 时跳过）",
      ref: "CA3 README",
      async run() {
        if (!CA3_OPS.every((op) => f.supports(op))) throw new Skip("设备未宣告全部 cfg.ca.* 操作");
        const states: string[] = [];
        for (const t of CA3_TARGETS) {
          const d = ok(await f.caGet(t), `cfg.ca.get(${t})`);
          eq(d.target, t, "target");
          if (t === "mqtt") assert("pending_sha256" in d && d.pending_sha256 === null, "mqtt get 须返回 pending_sha256:null");
          else assert(!("pending_sha256" in d), `${t} 不应含 pending_sha256`);
          states.push(`${t}=${d.state}`);
        }
        return states.join(" ");
      },
    },
    {
      id: "CA-BAD-TARGET",
      title: "CA3 非法 target → code 1 BAD_REQUEST",
      ref: "CA3 README",
      async run() {
        if (!CA3_OPS.every((op) => f.supports(op))) throw new Skip("设备未宣告 CA3");
        const id = s.session.allocId();
        const r = await s.raw(JSON.stringify({ v: 1, id, op: "cfg.ca.get", args: { target: "ftp" } }), id);
        eq(r.json?.code, 1, "非法 target");
      },
    },
    {
      id: "W-CA-ERRORS",
      title: "CA3 负向校验：错页序(8)、非 PEM(64)、SHA-256 不符(4)、叶子证书(65)、超长(3)",
      ref: "CA3 README / vectors.json",
      mutates: true,
      async run() {
        if (!CA3_OPS.every((op) => f.supports(op))) throw new Skip("设备未宣告 CA3");
        const certs = generateTestCerts();
        if (!certs) throw new Skip("本机缺少 openssl，无法生成测试证书");
        const aBytes = new TextEncoder().encode("a");
        const aHash = sha256Hex(aBytes);
        // 1) 首片 page=1 → 8 TXN_INVALID
        code(await f.caSetPage({ target: "http", sha256: aHash, size: 1000, page: 1, pages: 2, pem_b64: toBase64(new Uint8Array(232)) }), 8, "首片 page=1");
        // 2) 1 B 非 PEM → 64 CA_PARSE_FAIL
        code(await f.caSetPage({ target: "http", sha256: aHash, size: 1, page: 0, pages: 1, pem_b64: toBase64(aBytes) }), 64, "1 B 非 PEM");
        // 3) SHA-256 不符 → 4 CRC_MISMATCH
        const wrongHash = "0".repeat(64);
        code(await f.caSetPage({ target: "http", sha256: wrongHash, size: 1, page: 0, pages: 1, pem_b64: toBase64(aBytes) }), 4, "SHA-256 不符");
        // 4) 叶子证书 CA:FALSE → 65 CA_NOT_CA
        const leafUp = await f.caUpload("http", certs.leafPem);
        code(leafUp.result, 65, "叶子证书");
        // 5) size=4097 → 3 OUT_OF_RANGE
        const id = s.session.allocId();
        const over = await s.raw(JSON.stringify({ v: 1, id, op: "cfg.ca.set", args: { target: "http", sha256: aHash, size: 4097, page: 0, pages: 6, pem_b64: "YQ==" } }), id);
        eq(over.json?.code, 3, "size=4097");
        return "5 项负向错误码全匹配";
      },
    },
    {
      id: "W-CA-HTTP-LIFECYCLE",
      title: "CA3 http 槽全生命周期：多页 cfg.ca.set → applied=true → get 对账 → reset → 空槽 32",
      ref: "CA3 README",
      mutates: true,
      async run() {
        if (!CA3_OPS.every((op) => f.supports(op))) throw new Skip("设备未宣告 CA3");
        const before = ok(await f.caGet("http"), "cfg.ca.get(http)");
        if (before.state !== "none") throw new Skip("http CA 槽非空，为避免覆盖现有证书跳过");
        const certs = generateTestCerts();
        if (!certs) throw new Skip("本机缺少 openssl，无法生成测试证书");
        const expectMeta = inspectCaPem(certs.caPem);
        assert(expectMeta.ok && expectMeta.pages >= 2, "测试 CA 应 ≥2 页");
        try {
          const pages: Array<{ staged: boolean; applied: boolean }> = [];
          const up = await f.caUpload("http", certs.caPem, {
            onPage: ({ result }) => {
              if (result.kind === "ok") pages.push({ staged: result.data.staged, applied: result.data.applied });
            },
          });
          const fin = ok(up.result, "cfg.ca.set(http)");
          eq(fin.staged, false, "http 末页 staged");
          eq(fin.applied, true, "http 末页 applied");
          eq(fin.sha256, expectMeta.sha256, "返回 sha256");
          eq(pages[0].staged, false, "首页 staged");
          eq(pages[0].applied, false, "首页 applied");
          const got = ok(await f.caGet("http"), "cfg.ca.get(http)");
          eq(got.sha256, expectMeta.sha256, "读回 sha256");
          eq(got.size, expectMeta.size, "读回 size");
          eq(got.not_after, expectMeta.not_after, "读回 not_after");
          eq(got.cn, expectMeta.cn, "读回 cn");
          const del = ok(await f.caReset("http"), "cfg.ca.reset(http)");
          eq(del.target, "http", "reset target");
          code(await f.caReset("http"), 32, "空槽 reset");
          return `${up.pages} 页上传/对账/删除通过`;
        } finally {
          await f.caReset("http").catch(() => undefined);
        }
      },
    },
    {
      id: "W-CLEANUP",
      title: "清理：删除本次测试写入的围栏，恢复报警档案",
      ref: "—",
      mutates: true,
      async run() {
        let n = 0;
        const l = await refreshList();
        for (const sl of touched) {
          const it = l.items[sl];
          if (it.crc === undefined) continue;
          const r = await f.del(sl, it.ver);
          if (r.kind === "ok") n++;
        }
        if (profileSaved && f.supports("alarm.profile.set")) {
          const cur = ok(await f.profileGet(profileSaved.type), "profile.get");
          const p = profileSaved.p;
          await f.profileSet(profileSaved.type, cur.profile_rev, { mode: p.mode, sound: p.sound, blink_ms: p.blink_ms, motor: p.motor });
        }
        return `清理 ${n} 个测试槽`;
      },
    },
  ];
  // 每个写用例结束后立即释放其占用的测试槽，避免耗尽空闲槽
  for (const c of cases) {
    if (!c.mutates || c.id === "W-CLEANUP") continue;
    const run = c.run.bind(c);
    c.run = async () => {
      try {
        return await run();
      } finally {
        await refreshList().catch(() => undefined);
        await drop(...touched).catch(() => undefined);
      }
    };
  }
  return cases;
}
