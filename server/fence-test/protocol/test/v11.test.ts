import { readFileSync } from "node:fs";
import path from "node:path";
import { describe, expect, it } from "vitest";
import { V11_ALLOWED_ERRORS, V11_OPS } from "../codes.js";
import { parseObject, parseRequest } from "../envelope.js";
import { Schemas } from "../schemas.js";
import { parseP2Topic, topics } from "../topics.js";

const schemas = new Schemas();
const vectors = JSON.parse(readFileSync(path.join(schemas.specDir, "v1_1", "vectors.json"), "utf8")) as {
  cases: Array<{ name: string; valid_request?: boolean; request: { op: string; id: number }; response: { code: number } }>;
  messages: Array<{ name: string; schema: string; valid?: boolean; payload: unknown }>;
};

describe("MQTT v1.1 规范向量", () => {
  it.each(vectors.cases)("$name", ({ request, response, valid_request }) => {
    const valid = valid_request !== false;
    expect(schemas.checkRequest(request.op, request).length === 0).toBe(valid);
    expect(schemas.checkResponse(request.op, response)).toEqual([]);
    expect(Buffer.byteLength(JSON.stringify(response))).toBeLessThanOrEqual(1024);
    const parsed = parseRequest(JSON.stringify(request), () => true);
    if (valid) expect(parsed.kind).toBe("ok");
    else expect(parsed).toMatchObject({ kind: "reject", id: request.id, code: response.code });
    if (response.code !== 0 && V11_OPS.some((op) => op === request.op)) {
      expect(V11_ALLOWED_ERRORS[request.op as (typeof V11_OPS)[number]]).toContain(response.code);
    }
  });

  it.each(vectors.messages)("$name", ({ schema, payload, valid }) => {
    expect(schemas.check("v1_1", schema, payload).length === 0).toBe(valid !== false);
  });

  it("遥测主题使用 SN，拒绝通配符、额外层级和非整数字段", () => {
    expect(parseP2Topic(topics.telemetry("P20001"))).toEqual({ sn: "P20001", kind: "telemetry" });
    expect(parseP2Topic("p2/+/telemetry")).toBeNull();
    expect(parseP2Topic("p2/a/b/telemetry")).toBeNull();
    expect(parseObject('{"soc":1e0}').ok).toBe(false);
  });
});
