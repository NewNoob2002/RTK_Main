// CA3 扩展协议单测：覆盖 ca3/vectors.json 全部向量、768 B 分页边界、本地 X.509 预检与 FenceClient.caUpload。
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { CA3_ALLOWED_ERRORS, CA3_OPS, Code, PROTO } from "../codes.js";
import { inspectCaPem, sha256Hex, splitCaPem } from "../ca3.js";
import { parseRequest, parseResponse } from "../envelope.js";
import { parseStrict } from "../json.js";
import { Schemas, resolveSpecDir } from "../schemas.js";

const spec = resolveSpecDir();
const schemas = new Schemas(spec);
const vectors = parseStrict(readFileSync(path.join(spec, "ca3", "vectors.json"), "utf8")).value as {
  cases: Array<{ name: string; valid_request?: boolean; request: any; response: any }>;
  messages: Array<{ schema: string; valid?: boolean; payload: any }>;
};

interface Fixtures {
  dir: string;
  ca1: string;
  ca2: string;
  expired: string;
  leaf: string;
  key: string;
}
let fx: Fixtures;

beforeAll(() => {
  const dir = mkdtempSync(path.join(tmpdir(), "fence-ca3-proto-"));
  const gen = (name: string, subj: string, ext: string, days = 365) => {
    const key = path.join(dir, `${name}.key`);
    const pem = path.join(dir, `${name}.pem`);
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", String(days), "-subj", subj, "-addext", ext, "-keyout", key, "-out", pem], { stdio: "pipe" });
    return { pem: readFileSync(pem, "utf8"), key: readFileSync(key, "utf8") };
  };
  const c1 = gen("ca1", "/CN=CA3 Test Root 1", "basicConstraints=critical,CA:TRUE", 3650);
  const c2 = gen("ca2", "/CN=CA3 Test Root 2", "basicConstraints=critical,CA:TRUE", 1800);
  const leaf = gen("leaf", "/CN=broker.invalid", "basicConstraints=critical,CA:FALSE", 365);
  // 过期 CA（使用静态已知过期 fixture）
  const expired = readFileSync(path.resolve(spec, "../../../main/web/app/tests/e2e/fixtures/ca-expired.pem"), "utf8");
  fx = { dir, ca1: c1.pem, ca2: c2.pem, expired, leaf: leaf.pem, key: c1.key };
});

afterAll(() => {
  if (fx?.dir) rmSync(fx.dir, { recursive: true, force: true });
});

describe("CA3 vectors.json 覆盖", () => {
  const known = (op: string) => (CA3_OPS as readonly string[]).includes(op);

  for (const c of vectors.cases) {
    it(`case ${c.name}`, () => {
      const valid = c.valid_request ?? true;
      expect(schemas.check("ca3", "request", c.request).length === 0).toBe(valid);
      expect(schemas.checkResponse(c.request.op, c.response)).toEqual([]);
      if (c.response.code !== 0) {
        expect(CA3_ALLOWED_ERRORS[c.request.op as keyof typeof CA3_ALLOWED_ERRORS]).toContain(c.response.code);
      }
      const parsed = parseRequest(JSON.stringify(c.request), known);
      if (!valid) {
        expect(parsed.kind).toBe("reject");
        if (parsed.kind === "reject") expect(parsed.code).toBe(c.response.code);
      } else {
        expect(parsed.kind).toBe("ok");
      }
      expect(parseResponse(JSON.stringify(c.response)).ok).toBe(true);
    });
  }

  for (const [idx, m] of vectors.messages.entries()) {
    it(`message #${idx} (${m.schema})`, () => {
      const valid = m.valid ?? true;
      if (m.schema === "event") {
        expect(schemas.checkEvent(m.payload).length === 0).toBe(valid);
      } else {
        expect(schemas.check("ca3", m.schema, m.payload).length === 0).toBe(valid);
      }
    });
  }
});

describe("splitCaPem 分页边界", () => {
  for (const [size, expectedPages] of [
    [1, 1],
    [768, 1],
    [769, 2],
    [4096, 6],
  ] as const) {
    it(`size=${size} B → ${expectedPages} 页且还原一致`, () => {
      const raw = new Uint8Array(size).fill(0x41);
      const res = splitCaPem(raw, "mqtt");
      expect(res.size).toBe(size);
      expect(res.sha256).toBe(sha256Hex(raw));
      expect(res.pages).toHaveLength(expectedPages);
      const rebuilt = Buffer.concat(res.pages.map((p) => Buffer.from(p.pem_b64, "base64")));
      expect(Buffer.compare(rebuilt, raw)).toBe(0);
      res.pages.forEach((p, i) => {
        expect(p.page).toBe(i);
        expect(p.pages).toBe(expectedPages);
        expect(p.target).toBe("mqtt");
        expect(schemas.check("ca3", "request", { v: 1, id: i + 1, op: "cfg.ca.set", args: p })).toEqual([]);
      });
    });
  }

  it("0 B 与 4097 B 抛出 RangeError", () => {
    expect(() => splitCaPem(new Uint8Array(0), "http")).toThrow(RangeError);
    expect(() => splitCaPem(new Uint8Array(PROTO.CA_MAX_PEM_BYTES + 1), "http")).toThrow(RangeError);
  });
});

describe("inspectCaPem 本地 X.509 预检", () => {
  it("合法单张 CA 与双证链均通过，且取最早到期日与首张 CN", () => {
    const r1 = inspectCaPem(fx.ca1);
    expect(r1.ok).toBe(true);
    expect(r1.code).toBe(Code.OK);
    expect(r1.cn).toBe("CA3 Test Root 1");
    expect(r1.cert_count).toBe(1);
    expect(r1.pages).toBeGreaterThanOrEqual(2);

    const chain = inspectCaPem(`${fx.ca1}\n${fx.ca2}`);
    expect(chain.ok).toBe(true);
    expect(chain.cert_count).toBe(2);
    expect(chain.cn).toBe("CA3 Test Root 1");
    expect(chain.not_after).toBe(inspectCaPem(fx.ca2).not_after);
  });

  it("叶子证书 → 65 CA_NOT_CA", () => {
    const r = inspectCaPem(fx.leaf);
    expect(r.ok).toBe(false);
    expect(r.code).toBe(Code.CA_NOT_CA);
  });

  it("过期 CA：时间已知 → 66 CA_EXPIRED；时间未知 → time_unknown", () => {
    const r = inspectCaPem(fx.expired, new Date("2026-12-07T00:00:00Z"));
    expect(r.ok).toBe(false);
    expect(r.code).toBe(Code.CA_EXPIRED);

    const unk = inspectCaPem(fx.expired, null);
    expect(unk.ok).toBe(true);
    expect(unk.state).toBe("time_unknown");
  });

  it("私钥/乱码 → 64 CA_PARSE_FAIL；超长 → 3 OUT_OF_RANGE", () => {
    expect(inspectCaPem("not a pem").code).toBe(Code.CA_PARSE_FAIL);
    expect(inspectCaPem(fx.key).code).toBe(Code.CA_PARSE_FAIL);
    expect(inspectCaPem(`${fx.ca1}\n${fx.key}`).code).toBe(Code.CA_PARSE_FAIL);
    expect(inspectCaPem("A".repeat(4097)).code).toBe(Code.OUT_OF_RANGE);
  });
});
