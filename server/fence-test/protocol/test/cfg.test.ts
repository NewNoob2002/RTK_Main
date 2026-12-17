// G6 cfg.* 协议单测：cfg/vectors.json 全部向量须能通过服务端请求/应答校验（回归：cfg.* 应答因缺 Schema 被丢弃）。
import { readFileSync } from "node:fs";
import path from "node:path";
import { describe, expect, it } from "vitest";
import { parseStrict } from "../json.js";
import { Schemas, resolveSpecDir } from "../schemas.js";

const spec = resolveSpecDir();
const schemas = new Schemas(spec);
const vectors = parseStrict(readFileSync(path.join(spec, "cfg", "vectors.json"), "utf8")).value as {
  cases: Array<{ name: string; valid_request?: boolean; request: any; response: any }>;
};

describe("cfg vectors.json 覆盖", () => {
  it("cfg.* 已登记为可校验操作", () => {
    for (const op of ["cfg.keys", "cfg.get", "cfg.set"]) expect(schemas.hasOperation(op)).toBe(true);
  });
  for (const c of vectors.cases) {
    it(`case ${c.name}`, () => {
      expect(schemas.checkRequest(c.request.op, c.request).length === 0).toBe(c.valid_request ?? true);
      expect(schemas.checkResponse(c.request.op, c.response)).toEqual([]);
    });
  }
});
