// S0 v1.0 全部冻结向量的覆盖测试：records / operations / messages 每一条都被逐项断言，
// 并在末尾核对"向量总数 == 已断言总数"，防止向量增加后静默漏测。
import { readFileSync } from "node:fs";
import path from "node:path";
import { describe, expect, it } from "vitest";
import { ALLOWED_ERRORS, Code, OPS, PROTO } from "../codes.js";
import { crc32 } from "../crc32.js";
import { buildRequest, buildResponse, parseObject, parseRequest, parseResponse } from "../envelope.js";
import { joinPages, pageCapacity, pageCount, sliceRecord } from "../paging.js";
import { RecordError, decodeRecord, decodeRecordB64, encodeRecord, fromBase64, navDetailPayload, navFrameCrc, toBase64 } from "../record.js";
import { Schemas, resolveSpecDir } from "../schemas.js";
import { parseStrict } from "../json.js";

const spec = resolveSpecDir();
const schemas = new Schemas(spec);
const load = (n: string) => parseStrict(readFileSync(path.join(spec, "vectors", n), "utf8")).value as any;
const records = load("records.json");
const operations = load("operations.json");
const messages = load("messages.json");
const counted = { records: 0, invalid: 0, ops: 0, paged: 0, msgs: 0 };
const recByCase = new Map<string, Uint8Array>();

describe("records.json", () => {
  for (const v of records.valid) {
    it(`valid ${v.case}: base64/hex/CRC/视图往返`, () => {
      counted.records++;
      expect(schemas.check("common", "record_b64", v.rec)).toEqual([]);
      expect(schemas.check("common", "record_view", v.view)).toEqual([]);
      const raw = fromBase64(v.rec);
      expect(Buffer.from(raw).toString("hex")).toBe(v.hex);
      expect(toBase64(raw)).toBe(v.rec);
      expect(crc32(raw)).toBe(v.crc);
      const view = decodeRecord(raw, v.crc);
      expect(view).toEqual(v.view);
      expect(Buffer.from(encodeRecord(v.view))).toEqual(Buffer.from(raw));
      // JSON 序列化往返（-0 经 JSON.stringify 会丢符号：视图 → 编码须仍得原字节需保持 -0）
      expect(Buffer.from(encodeRecord(view))).toEqual(Buffer.from(raw));
      if (v.nav_detail_hex) expect(Buffer.from(navDetailPayload(raw)).toString("hex")).toBe(v.nav_detail_hex);
      if (v.nav_set_frame_crc !== undefined) expect(navFrameCrc(raw, 0, 2)).toBe(v.nav_set_frame_crc);
      if (v.nav_detail_frame_crc !== undefined) expect(navFrameCrc(navDetailPayload(raw), 1, 1)).toBe(v.nav_detail_frame_crc);
      recByCase.set(v.case, raw);
    });
  }
  it("negative-zero 保留符号位", () => {
    const view = decodeRecordB64(records.valid.find((v: any) => v.case === "negative-zero").rec, records.valid.find((v: any) => v.case === "negative-zero").crc);
    expect(Object.is(view.points[0].lat, -0)).toBe(true);
  });
  for (const v of records.invalid) {
    it(`invalid ${v.case} → code ${v.code}`, () => {
      counted.invalid++;
      let err: unknown;
      try {
        decodeRecordB64(v.rec, v.crc);
      } catch (e) {
        err = e;
      }
      expect(err).toBeInstanceOf(RecordError);
      expect((err as RecordError).code).toBe(v.code);
    });
  }
  it("线格式上限 255 点/类型 255 往返", () => {
    const seed = decodeRecord(recByCase.get("f1-triangle") ?? fromBase64(records.valid[0].rec), records.valid[0].crc);
    const view = { ...seed, type: 255, points: Array.from({ length: 255 }, (_, i) => ({ lat: i / 10, lon: i % 2 })) };
    expect(schemas.check("common", "record_view", view)).toEqual([]);
    const raw = encodeRecord(view);
    expect(raw.length).toBe(PROTO.MAX_RECORD_BYTES);
    const rec = toBase64(raw);
    expect(rec.length).toBe(5472);
    expect(schemas.check("common", "record_b64", rec)).toEqual([]);
    expect(decodeRecord(raw, crc32(raw))).toEqual(view);
  });
  it("最大分页信封恰为 152 B 且通过 Schema", () => {
    const big = { v: 1, id: 2 ** 32 - 1, code: 0, msg: "ok", data: { slot: 255, ver: 2 ** 32 - 1, set_ver: 2 ** 32 - 1, crc: 2 ** 32 - 1, rec: "", page: PROTO.MAX_PAGES - 1, pages: PROTO.MAX_PAGES } };
    expect(Buffer.byteLength(JSON.stringify(big))).toBe(PROTO.PAGE_OVERHEAD);
    big.data.rec = "AAAA";
    expect(schemas.check("operations", "fence.get.response", big)).toEqual([]);
  });
});

describe("operations.json", () => {
  const byCase = new Map<string, any>(operations.cases.map((c: any) => [c.case, c]));
  const known = (op: string) => (OPS as readonly string[]).includes(op);
  const coverage = new Map<string, Set<boolean>>();

  for (const c of operations.cases) {
    it(`case ${c.case}`, () => {
      counted.ops++;
      const reqText = JSON.stringify(c.request);
      const respText = JSON.stringify(c.response);
      expect(c.response.id).toBe(c.request.id);
      // 1) Schema：请求
      const root = schemas.check("operations", undefined, c.request);
      expect(root.length === 0).toBe(c.request_valid);
      if (schemas.hasOperation(c.request.op)) {
        expect(schemas.check("operations", `${c.request.op}.request`, c.request).length === 0).toBe(c.request_valid);
        const set = coverage.get(c.request.op) ?? new Set();
        set.add(c.response.code === 0);
        coverage.set(c.request.op, set);
      }
      // 2) Schema：应答（成功/错误/冲突形态）
      expect(schemas.checkResponse(c.request.op, c.response)).toEqual([]);
      if (c.response.code !== 0 && ALLOWED_ERRORS[c.request.op as keyof typeof ALLOWED_ERRORS]) {
        expect(ALLOWED_ERRORS[c.request.op as keyof typeof ALLOWED_ERRORS]).toContain(c.response.code);
      }
      // 3) 设备侧请求解析给出的码与向量一致
      const parsed = parseRequest(reqText, known);
      if (!c.request_valid) {
        expect(parsed.kind).toBe("reject");
        if (parsed.kind === "reject") {
          expect(parsed.code).toBe(c.response.code);
          expect(parsed.id).toBe(c.request.id);
        }
      } else {
        expect(parsed.kind).toBe("ok");
      }
      // 4) 应答信封可被服务器解析
      const pr = parseResponse(respText);
      expect(pr.ok).toBe(true);
      // 5) 构造器与向量逐字段一致
      if (c.request.v === 1 && !("ts" in c.request) && Object.keys(c.request).length === 4) {
        expect(JSON.parse(buildRequest(c.request.id, c.request.op, c.request.args))).toEqual(c.request);
      }
      if (Object.keys(c.response).length === 5) expect(JSON.parse(buildResponse(c.response.id, c.response.code, c.response.data, c.response.msg))).toEqual(c.response);
      expect(c.request_valid || [1, 2, 3].includes(c.response.code)).toBe(true);
      // 6) 记录相关
      if (c.request.op === "fence.put" && c.request_valid) {
        const raw = fromBase64(c.request.args.rec);
        if (c.response.code === 4) {
          expect(crc32(raw)).not.toBe(c.request.args.crc);
          expect(() => decodeRecord(raw, c.request.args.crc)).toThrowError(/CRC32/);
        } else if (c.response.code === 0) {
          decodeRecord(raw, c.request.args.crc);
          expect(Buffer.from(raw)).toEqual(Buffer.from(recByCase.get(c.record)!));
          expect(c.response.data.slot).toBe(c.request.args.slot);
          expect(c.response.data.txn).toBe(c.request.args.txn);
        }
      }
      if (c.request.op === "fence.list" && c.response.code === 0) {
        const slots = c.response.data.items.map((i: any) => i.slot);
        expect(slots).toEqual([...slots].sort((a, b) => a - b));
        expect(new Set(slots).size).toBe(slots.length);
      }
      if (c.request.op === "fence.sync.commit" && c.response.code === 0) {
        const slots: number[] = c.response.data.items.map((i: any) => i.slot);
        expect(slots).toEqual([...new Set<number>(slots)].sort((a: number, b: number) => a - b));
      }
      if (c.request.op === "fence.get" && c.response.code === 0) {
        const d = c.response.data;
        expect(c.response.msg).toBe("ok");
        expect(d.page).toBeLessThan(d.pages);
        if (!c.case.startsWith("fence.get-paged-")) {
          const raw = fromBase64(d.rec);
          decodeRecord(raw, d.crc);
          expect(d.page).toBe(0);
          expect(d.pages).toBe(1);
          expect(Buffer.from(raw)).toEqual(Buffer.from(recByCase.get(c.record)!));
        }
      }
      if (c.request.op === "dev.caps" && c.response.code === 0) {
        const d = c.response.data;
        const ops = d.ops.map((o: any) => o.op);
        expect(ops).toContain("dev.caps");
        expect(ops).toContain("dev.status");
        expect(new Set(ops).size).toBe(ops.length);
        if (ops.includes("fence.get")) expect(ops).toContain("fence.list");
        if (ops.some((o: string) => o.startsWith("alarm.profile."))) expect(d.limits.sounds).toBeDefined();
        expect(Buffer.byteLength(respText)).toBeLessThanOrEqual(d.limits.max_up_bytes);
      }
    });
  }

  it("每个操作均有成功与错误向量", () => {
    for (const op of OPS) expect(coverage.get(op), op).toEqual(new Set([true, false]));
  });

  for (const g of operations.paged) {
    it(`分页重组 ${g.record}`, () => {
      const raw = recByCase.get(g.record)!;
      const caps = byCase.get(g.caps_case).response.data;
      const limit = caps.limits.max_up_bytes;
      const cap = pageCapacity(limit);
      expect(cap).toBeGreaterThan(0);
      const first = byCase.get(g.cases[0]).response.data;
      expect(first.pages).toBe(g.cases.length);
      expect(first.pages).toBe(pageCount(raw.length, cap));
      expect(caps.ops.some((o: any) => o.op === "fence.get")).toBe(true);
      const parts: Uint8Array[] = [];
      g.cases.forEach((name: string, page: number) => {
        counted.paged++;
        const c = byCase.get(name);
        const args = c.request.args;
        const d = c.response.data;
        expect(c.record).toBe(g.record);
        expect(d.page).toBe(args.page ?? 0);
        expect(d.page).toBe(page);
        if (page > 0) expect(args.if_ver).toBe(d.ver);
        expect([d.slot, d.ver, d.set_ver, d.pages, d.crc]).toEqual([first.slot, first.ver, first.set_ver, first.pages, first.crc]);
        expect(c.payload_limit).toBe(limit);
        expect(Buffer.byteLength(JSON.stringify(c.response))).toBeLessThanOrEqual(limit);
        expect(sliceRecord(raw, cap, page)).toBe(d.rec);
        parts.push(fromBase64(d.rec));
      });
      const joined = joinPages(parts);
      expect(Buffer.from(joined)).toEqual(Buffer.from(raw));
      decodeRecord(joined, first.crc);
      expect(sliceRecord(raw, cap, g.cases.length)).toBeUndefined();
    });
  }

  it("向量计数完整", () => {
    expect(counted.ops).toBe(operations.cases.length);
    const pagedNames = operations.paged.flatMap((g: any) => g.cases);
    expect(counted.paged).toBe(pagedNames.length);
    for (const n of pagedNames) expect(byCase.has(n)).toBe(true);
  });
});

describe("messages.json", () => {
  const known = new Set<string>();
  for (const m of messages.cases) {
    it(`${m.schema} valid=${m.valid} ${JSON.stringify(m.payload).slice(0, 60)}`, () => {
      counted.msgs++;
      known.add(m.schema);
      expect(schemas.check("messages", m.schema, m.payload).length === 0).toBe(m.valid);
      if (!["online", "legacy.telemetry", "legacy.warning"].includes(m.schema)) {
        expect(schemas.check("messages", undefined, m.payload).length === 0).toBe(m.valid);
      }
      if (m.valid) expect(parseObject(JSON.stringify(m.payload)).ok).toBe(true);
    });
  }
  it("覆盖全部消息定义并计数完整", () => {
    expect(counted.msgs).toBe(messages.cases.length);
    expect([...known].sort()).toEqual(Object.keys(JSON.parse(readFileSync(path.join(spec, "schema/messages.json"), "utf8")).definitions).sort());
    expect(counted.records).toBe(records.valid.length);
    expect(counted.invalid).toBe(records.invalid.length);
  });
});

describe("错误码映射补充", () => {
  it("缺字段 → 1、越界 → 3、无 id → 丢弃、整数写成 1.0 → 1", () => {
    const k = () => true;
    expect(parseRequest('{"v":1,"id":5,"op":"fence.get","args":{}}', k)).toMatchObject({ kind: "reject", code: Code.BAD_REQUEST });
    expect(parseRequest('{"v":1,"id":5,"op":"fence.get","args":{"slot":256}}', k)).toMatchObject({ kind: "reject", code: Code.OUT_OF_RANGE });
    expect(parseRequest('{"v":1,"op":"dev.caps","args":{}}', k).kind).toBe("drop");
    expect(parseRequest('{"v":1,"id":5,"op":"fence.get","args":{"slot":1.0}}', k)).toMatchObject({ kind: "reject", code: Code.BAD_REQUEST });
    expect(parseRequest('{"v":1,"id":5,"id":6,"op":"dev.caps","args":{}}', k).kind).toBe("drop");
    expect(parseRequest(new Uint8Array([0xef, 0xbb, 0xbf, 0x7b, 0x7d]), k).kind).toBe("drop");
    expect(parseRequest('{"v":1,"id":5,"op":"fence.get","args":{"slot":1,"page":1}}', k)).toMatchObject({ kind: "reject", code: Code.BAD_REQUEST });
    expect(parseRequest('{"v":1,"id":5,"op":"alarm.profile.set","args":{"type":0,"if_profile_rev":0,"mode":1,"sound":0,"blink_ms":50,"motor":1}}', k)).toMatchObject({ code: Code.OUT_OF_RANGE });
  });
});
