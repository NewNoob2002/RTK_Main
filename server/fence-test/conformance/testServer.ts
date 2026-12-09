// 测服务器：本工具扮演 S0 设备（可观测的参考模拟器），连接与被测服务器相同的 broker，
// 经被测服务器的 REST 接口驱动其行为，并检查它下发的每一条 MQTT 请求是否符合 S0 v1.0。
import { crc32 } from "../protocol/crc32.js";
import { decodeRecord, fromBase64 } from "../protocol/record.js";
import { Schemas } from "../protocol/schemas.js";
import { parseStrict } from "../protocol/json.js";
import { topics } from "../protocol/topics.js";
import { demoView } from "../sim/fleet.js";
import { MqttSim } from "../sim/mqttSim.js";
import { assert, eq, Skip, type CaseDef } from "./runner.js";

export interface ServerSuiteOptions {
  /** 被测 fence-svc 基址，如 https://host:8443 */
  serverUrl: string;
  user: string;
  password: string;
  /** 与被测服务器共用的 broker */
  brokerUrl: string;
  brokerUser?: string;
  brokerPass?: string;
  /** 测试设备 SN（缺省随机） */
  sn?: string;
  schemas: Schemas;
  /** 允许自签证书（仅测试环境） */
  insecureTls?: boolean;
}

interface Seen {
  at: number;
  raw: string;
  json: any;
}

class Rest {
  cookie = "";
  constructor(
    private readonly base: string,
    insecure: boolean,
  ) {
    if (insecure) process.env.NODE_TLS_REJECT_UNAUTHORIZED = "0";
  }
  async req(method: string, p: string, body?: unknown, auth = true): Promise<{ status: number; body: any; headers: Headers }> {
    const headers: Record<string, string> = {};
    if (auth && this.cookie) headers.Cookie = this.cookie;
    let payload: string | undefined;
    if (body !== undefined) {
      headers["Content-Type"] = "application/json";
      payload = JSON.stringify(body);
    }
    const r = await fetch(this.base + p, { method, headers, body: payload, redirect: "manual" });
    const t = await r.text();
    let b: unknown;
    try {
      b = JSON.parse(t);
    } catch {
      b = t;
    }
    return { status: r.status, body: b as any, headers: r.headers };
  }
  async login(user: string, password: string): Promise<void> {
    const r = await this.req("POST", "/api/login", { username: user, password }, false);
    if (r.status !== 200) throw new Error(`登录失败：HTTP ${r.status}`);
    const sc = r.headers.get("set-cookie");
    if (!sc) throw new Error("登录应答缺少 Set-Cookie");
    this.cookie = sc.split(";")[0];
  }
}

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));
async function until<T>(fn: () => T | undefined | false | Promise<T | undefined | false>, ms: number, what: string): Promise<T> {
  const t0 = Date.now();
  for (;;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() - t0 > ms) throw new Error(`等待${what}超时（${ms} ms）`);
    await sleep(40);
  }
}

export interface ServerSuite {
  cases: CaseDef[];
  start(): Promise<void>;
  stop(): Promise<void>;
}

export function serverSuite(o: ServerSuiteOptions): ServerSuite {
  const sn = o.sn ?? `CF${Math.random().toString(36).slice(2, 8).toUpperCase()}`;
  const rest = new Rest(o.serverUrl, !!o.insecureTls);
  const seen: Seen[] = [];
  let sim: MqttSim;

  const makeSim = (): MqttSim => {
    const m = new MqttSim({ url: o.brokerUrl, username: o.brokerUser, password: o.brokerPass, device: { sn }, telemetryMs: 0, announceBoot: true });
    const orig = m.device.receive.bind(m.device);
    m.device.receive = (bytes: Uint8Array | string): void => {
      const raw = typeof bytes === "string" ? bytes : Buffer.from(bytes).toString("utf8");
      let json: any;
      try {
        json = parseStrict(raw).value;
      } catch {
        json = undefined;
      }
      seen.push({ at: Date.now(), raw, json });
      orig(bytes);
    };
    return m;
  };

  const dev = () => sim.device;
  const reqs = (from = 0, op?: string): Seen[] => seen.slice(from).filter((s) => s.json && typeof s.json.op === "string" && (!op || s.json.op === op));
  const detail = async (): Promise<any> => (await rest.req("GET", `/api/devices/${sn}`)).body;
  const synced = (ms = 15000) => until(async () => (await detail())?.sync_state === "synced" && (await detail()), ms, "设备同步完成");
  const view = (name: string, lat = 31.2, lon = 121.4) => demoView(name, lat, lon);
  const fencePath = (slot: number) => `/api/devices/${sn}/fences/${slot}`;

  const cases: CaseDef[] = [
    {
      id: "S-AUTH-401",
      title: "未登录访问任一 /api/*（含不存在路径）→ 401",
      ref: "任务书 §5",
      async run() {
        for (const [m, p] of [["GET", "/api/devices"], ["GET", "/api/events"], ["GET", "/api/mqtt-log/export?format=csv"], ["POST", "/api/devices/X/op"], ["GET", "/api/no-such"]] as const) {
          const r = await rest.req(m, p, m === "POST" ? {} : undefined, false);
          eq(r.status, 401, `${m} ${p}`);
        }
      },
    },
    {
      id: "S-ONLINE-RECONCILE",
      title: "设备上线后服务器按序 dev.caps → fence.list → fence.get，随后同步完成",
      ref: "S0 §6 对账",
      async run() {
        const d = await synced();
        const ops = reqs().map((s) => s.json.op as string);
        assert(ops.includes("dev.caps"), `未发 dev.caps：${ops.join(",")}`);
        assert(ops.includes("fence.list"), "未发 fence.list");
        assert(ops.indexOf("dev.caps") < ops.indexOf("fence.list"), "dev.caps 应先于 fence.list");
        const occupied = dev().slots.filter((s) => s.raw).length;
        const gets = new Set(reqs(0, "fence.get").map((s) => s.json.args.slot));
        assert(gets.size >= occupied, `fence.get 覆盖 ${gets.size} 个槽，设备共 ${occupied} 个占用槽`);
        eq(d.set_ver, dev().setVer, "基线 set_ver");
        return `${seen.length} 条请求`;
      },
    },
    {
      id: "S-REQ-SCHEMA",
      title: "服务器下发的每条请求均通过对应 Schema，v=1，id 为严格递增 u32",
      ref: "S0 §3 / Schema",
      async run() {
        const all = reqs();
        assert(all.length > 0, "尚无请求");
        let last = -1;
        for (const s of all) {
          eq(s.json.v, 1, `v（${s.raw.slice(0, 80)}）`);
          const errs = o.schemas.checkRequest(s.json.op, s.json);
          assert(errs.length === 0, `${s.json.op} 请求 Schema 不符：${errs[0]?.message}（${s.raw.slice(0, 100)}）`);
          assert(Number.isInteger(s.json.id) && s.json.id >= 0 && s.json.id <= 0xffffffff, `id 非 u32：${s.json.id}`);
          // 重发允许同 id；其余必须严格递增
          assert(s.json.id >= last, `id 回退：${last} → ${s.json.id}`);
          last = s.json.id;
        }
      },
    },
    {
      id: "S-V11-PROFILES",
      title: "刷新档案仅下发一次 alarm.profile.list，并返回全部档案",
      ref: "v1.1 §2.1",
      async run() {
        const d = await synced();
        assert(d.capabilities?.supportsProfileList && d.capabilities?.supportsRemoteAlarm && d.capabilities?.supportsCa3, "缺少设备能力摘要");
        const from = seen.length;
        const r = await rest.req("POST", `/api/devices/${sn}/profiles/refresh`);
        eq(r.status, 200, "档案刷新 HTTP");
        eq(r.body.profiles.length, 16, "档案数");
        eq(reqs(from).map((x) => x.json.op), ["alarm.profile.list"], "刷新使用单次请求");
        eq(o.schemas.checkRequest("alarm.profile.list", reqs(from)[0].json), [], "下行 Schema");
      },
    },
    {
      id: "S-V11-TELEMETRY",
      title: "结构化遥测进入设备详情、健康摘要和设备列表",
      ref: "v1.1 §§3–4",
      async run() {
        await synced();
        sim.publishTelemetry();
        const d = await until(async () => {
          const detailData = await detail();
          return detailData?.telemetry?.sats === 12 && detailData;
        }, 5000, "结构化遥测入库");
        eq(d.position, dev().position, "坐标");
        eq(d.health.soc, dev().soc, "电量");
        eq(d.health.csq, dev().csq, "信号");
        eq(d.health.remote_alarm, 0, "dev.status 远程报警字段");
        assert(Number.isInteger(d.health.uptime_s), "没有 dev.status uptime_s");
        const fleet = await rest.req("GET", "/api/devices");
        eq(fleet.body.devices.find((x: any) => x.sn === sn).telemetry, d.telemetry, "总览遥测");
      },
    },
    {
      id: "S-V11-REMOTE",
      title: "远程报警 REST 校验、下发及状态更新",
      ref: "v1.1 §2.2",
      mutates: true,
      async run() {
        await synced();
        const path = `/api/devices/${sn}/remote-alarm`;
        const from = seen.length;
        eq((await rest.req("POST", path, { active: "1" })).status, 400, "禁止字符串 active");
        eq(reqs(from, "alarm.remote").length, 0, "非法输入不下发");
        try {
          const start = await rest.req("POST", path, { active: 1 });
          eq(start.status, 200, "启动 HTTP");
          eq(start.body.active, 1, "启动应答");
          eq((await detail()).health.remote_alarm, 1, "报警激活状态");
          eq(o.schemas.checkRequest("alarm.remote", reqs(from, "alarm.remote")[0].json), [], "下行 Schema");
        } finally {
          eq((await rest.req("POST", path, { active: 0 })).status, 200, "停止 HTTP");
        }
        eq((await detail()).health.remote_alarm, 0, "报警停止状态");
      },
    },
    {
      id: "S-PUT-PRECOND",
      title: "Web 写入：fence.put 带 if_ver=设备当前 ver、crc 与记录一致、记录可解码",
      ref: "S0 §4.5",
      async run() {
        await synced();
        const slot = 6;
        const ver = dev().slots[slot].ver;
        const from = seen.length;
        const r = await rest.req("PUT", fencePath(slot), view("cf-put"));
        eq(r.status, 200, `HTTP（${JSON.stringify(r.body)}）`);
        const put = reqs(from, "fence.put")[0];
        assert(put, "设备未收到 fence.put");
        eq(put.json.args.slot, slot, "slot");
        eq(put.json.args.if_ver, ver, "if_ver 必须是服务器所知的槽版本");
        const raw = fromBase64(put.json.args.rec);
        eq(put.json.args.crc, crc32(raw), "crc 与记录 CRC32 一致");
        eq(decodeRecord(raw, put.json.args.crc).name, "cf-put", "记录名称");
        eq(dev().slots[slot].ver, ver + 1, "设备 ver+1");
      },
    },
    {
      id: "S-PATCH-DEL",
      title: "patch / del 均带 if_ver，并在设备生效",
      ref: "S0 §4.6/4.7",
      async run() {
        await synced();
        const slot = 6;
        let from = seen.length;
        let r = await rest.req("PATCH", fencePath(slot), { enable: 0 });
        eq(r.status, 200, `PATCH HTTP（${JSON.stringify(r.body)}）`);
        const pa = reqs(from).find((s) => s.json.op === "fence.patch" || s.json.op === "fence.put");
        assert(pa, "未下发 patch/put");
        assert(typeof pa.json.args.if_ver === "number", "patch 缺 if_ver");
        eq(dev().slots[slot].raw ? decodeRecord(dev().slots[slot].raw!, dev().slots[slot].crc!).enable : -1, 0, "enable 已改");
        from = seen.length;
        r = await rest.req("DELETE", fencePath(slot));
        eq(r.status, 200, `DELETE HTTP（${JSON.stringify(r.body)}）`);
        const de = reqs(from, "fence.del")[0];
        assert(de && typeof de.json.args.if_ver === "number", "del 缺 if_ver");
        assert(!dev().slots[slot].raw, "设备槽应已清空");
      },
    },
    {
      id: "S-CONFLICT-NO-OVERWRITE",
      title: "设备本地已改写 → 服务器收到 code=9 后不覆盖设备，向用户报 409，随后重新对账",
      ref: "S0 §5 冲突",
      async run() {
        const d = await synced();
        const slot = 5;
        const staleVer = d.slots[slot].ver;
        dev().localPut(slot, view("device-wins"), "web");
        const from = seen.length;
        const r = await rest.req("PUT", fencePath(slot), { ...view("server-loses"), if_ver: staleVer });
        eq(r.status, 409, `HTTP（${JSON.stringify(r.body)}）`);
        const sl = dev().slots[slot];
        eq(decodeRecord(sl.raw!, sl.crc!).name, "device-wins", "设备内容不得被过期写入覆盖");
        const puts = reqs(from, "fence.put").length;
        assert(puts <= 1, `冲突后不应自动重发 put（共 ${puts} 次）`);
        await until(async () => (await detail())?.slots?.[slot]?.view?.name === "device-wins", 8000, "冲突后重新对账");
        // 冲突登记后设备处于 conflict 态，直至用户裁决；此处选择“采用设备版本”并确认恢复 synced
        const cf = await rest.req("GET", `/api/conflicts?sn=${sn}&status=open`);
        const id = cf.body?.conflicts?.[0]?.id;
        assert(id !== undefined, `应登记冲突：${JSON.stringify(cf.body)}`);
        eq((await rest.req("POST", `/api/conflicts/${id}/resolve`, { action: "use-device" })).status, 200, "裁决 HTTP");
        await synced();
      },
    },
    {
      id: "S-EVT-RECONCILE",
      title: "设备本地改写产生 fence.changed → 服务器重新对账并更新基线",
      ref: "S0 §6",
      async run() {
        await synced();
        dev().localPut(4, view("local-4"), "bt");
        await until(async () => (await detail())?.slots?.[4]?.view?.name === "local-4", 10000, "事件触发对账");
      },
    },
    {
      id: "S-BATCH-TXN",
      title: "批量事务：begin(count=最终套数) → 暂存 put(txn) → commit，各一次且按序",
      ref: "S0 §4.8",
      async run() {
        const d = await synced();
        if (!dev().ops.includes("fence.sync.begin")) throw new Skip("设备未声明批量事务");
        const keep = (d.slots as any[]).filter((s) => s.occupied).map((s) => ({ slot: s.slot, ...s.view }));
        const from = seen.length;
        const fences = [...keep.filter((k) => k.slot !== 8), { slot: 8, ...view("batch-8") }];
        const r = await rest.req("POST", `/api/devices/${sn}/batch`, { fences });
        eq(r.status, 200, `HTTP（${JSON.stringify(r.body)}）`);
        const rs = reqs(from);
        const b = rs.filter((s) => s.json.op === "fence.sync.begin");
        const c = rs.filter((s) => s.json.op === "fence.sync.commit");
        eq(b.length, 1, "begin 次数");
        eq(c.length, 1, "commit 次数");
        eq(b[0].json.args.count, fences.length, "begin.count 等于最终套数");
        const txn = b[0].json.args.txn;
        const staged = rs.filter((s) => s.json.op === "fence.put" && s.json.args.txn === txn);
        eq(staged.length, fences.length, "暂存 put 数量");
        const idx = (s: Seen) => rs.indexOf(s);
        assert(idx(b[0]) < idx(staged[0]) && idx(staged.at(-1)!) < idx(c[0]), "顺序必须是 begin → put* → commit");
        eq(c[0].json.args.txn, txn, "commit txn");
        eq(decodeRecord(dev().slots[8].raw!, dev().slots[8].crc!).name, "batch-8", "设备槽 8 已写入");
      },
    },
    {
      id: "S-PROFILE-PRECOND",
      title: "报警档案写入带 if_profile_rev",
      ref: "S0 §4.10",
      async run() {
        const d = await synced();
        if (!dev().ops.includes("alarm.profile.set")) throw new Skip("设备未声明档案操作");
        const from = seen.length;
        const r = await rest.req("PUT", `/api/devices/${sn}/profiles/0`, { mode: 2, sound: 1, blink_ms: 500, motor: 0 });
        eq(r.status, 200, `HTTP（${JSON.stringify(r.body)}）`);
        const p = reqs(from, "alarm.profile.set")[0];
        assert(p, "未下发 alarm.profile.set");
        eq(p.json.args.if_profile_rev, d.profile_rev, "if_profile_rev");
        const errs = o.schemas.check("operations", "alarm.profile.set.request", p.json);
        assert(errs.length === 0, `Schema：${errs[0]?.message}`);
      },
    },
    {
      id: "S-MALFORMED-INPUT",
      title: "设备端发来畸形/超限 evt、resp、online 载荷 → 服务器保持可用",
      ref: "S0 §3.1 严格 JSON",
      async run() {
        await synced();
        const mqtt = (await import("mqtt")).default;
        const c = mqtt.connect(o.brokerUrl, { username: o.brokerUser, password: o.brokerPass, clientId: `cf-bad-${sn}` });
        await new Promise<void>((res, rej) => (c.once("connect", () => res()), c.once("error", rej)));
        const junk = ['{"evt":', '{"v":1,"evt":"fence.changed","scope":"slot","slot":"x"}', '{"v":1,"id":1e999,"code":0,"msg":"ok","data":{}}', "\u0000\u0001", '{"a":1,"a":2}', "x".repeat(70000), '{"online":"yes"}'];
        for (const j of junk) {
          for (const t of [topics.evt(sn), topics.resp(sn), topics.online(sn)]) {
            await new Promise<void>((r) => c.publish(t, j, { qos: 1 }, () => r()));
          }
        }
        // 恢复 retained 在线状态，避免遗留脏数据
        await new Promise<void>((r) => c.publish(topics.online(sn), JSON.stringify({ online: true }), { qos: 1, retain: true }, () => r()));
        await new Promise<void>((r) => c.end(false, {}, () => r()));
        const h = await rest.req("GET", "/healthz", undefined, false);
        eq(h.status, 200, "healthz");
        const r = await rest.req("POST", `/api/devices/${sn}/reconcile`, {});
        assert(r.status < 500, `畸形输入后对账 HTTP ${r.status}`);
        await synced();
      },
    },
    {
      id: "S-LWT-OFFLINE",
      title: "设备异常断线（LWT）→ 服务器标记离线；写入进入离线队列（202，带 TTL）；重新上线后下发",
      ref: "S0 §2 / §6 离线队列",
      async run() {
        await synced();
        await sim.goOffline(true);
        await until(async () => (await detail())?.online === false, 8000, "服务器标记离线");
        const slot = 7;
        const r = await rest.req("PUT", fencePath(slot), view("queued-7"));
        eq(r.status, 202, `离线写入 HTTP（${JSON.stringify(r.body)}）`);
        assert(r.body.expires_at && r.body.ttl_ms > 0, "应带 expires_at/ttl_ms");
        await sim.goOnline();
        await until(() => dev().slots[slot].raw !== undefined, 20000, "队列项在上线后下发");
        eq(decodeRecord(dev().slots[slot].raw!, dev().slots[slot].crc!).name, "queued-7", "队列项内容");
        await until(async () => (await detail())?.queue_pending === 0 && (await detail())?.sync_state === "synced", 15000, "队列清空并同步");
      },
    },
    {
      id: "S-RETRY-SAME-ID",
      title: "应答丢失 → 约 10 s 后以相同 id 与相同载荷重发（设备幂等缓存命中）",
      ref: "S0 §3.3 重试",
      slow: true,
      async run() {
        await synced();
        const slot = 9;
        // 等服务器的后台对账静默，确保被丢弃的恰好是 put 的应答
        await until(() => seen.length > 0 && Date.now() - seen.at(-1)!.at > 800, 10000, "后台对账静默");
        dev().faults.dropResponses = 1;
        const from = seen.length;
        const r = await rest.req("PUT", fencePath(slot), view("retry-9"));
        assert([200, 504].includes(r.status), `HTTP ${r.status}（${JSON.stringify(r.body)}）`);
        const puts = reqs(from, "fence.put");
        assert(puts.length >= 2, `应至少发 2 次，实际 ${puts.length}；HTTP ${r.status} ${JSON.stringify(r.body)}；请求序列：${reqs(from).map((x) => x.json.op + "#" + x.json.id + "@" + (x.at - reqs(from)[0].at)).join(" ")}`);
        eq(puts[1].json.id, puts[0].json.id, "重发 id 必须相同");
        eq(puts[1].raw, puts[0].raw, "重发载荷必须逐字节相同");
        assert(puts[1].at - puts[0].at >= 9000, `重发间隔应≈10 s，实际 ${puts[1].at - puts[0].at} ms`);
        eq(dev().slots[slot].ver, 1, "设备只执行一次（ver 仅 +1）");
      },
    },
  ];

  return {
    cases,
    async start() {
      sim = makeSim();
      await rest.login(o.user, o.password);
      dev().localPut(0, view("seed-0", 31.2, 121.4), "console");
      dev().localPut(1, view("seed-1", 31.3, 121.5), "console");
      await sim.start();
    },
    async stop() {
      await sim?.stop().catch(() => undefined);
      await rest.req("POST", `/api/devices/${sn}/reset`, {}).catch(() => undefined);
    },
  };
}
