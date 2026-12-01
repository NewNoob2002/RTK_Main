import { expect, it } from "vitest";
import { requestMessage } from "../../src/pages/system";

it("distinguishes a confirmed ACK, an unknown outcome and a cancelled request", () => {
    expect(requestMessage("en", { kind: "ok", reply: { t: "ack", id: 1, ok: true } })).toBe("");
    expect(requestMessage("en", { kind: "unknown" })).toBe("Outcome unknown. Reconnect to synchronize.");
    expect(requestMessage("zh", { kind: "unknown" })).toBe("结果未知，请重新连接以同步。");
    expect(requestMessage("en", { kind: "cancelled" })).toBe("Not applied");
});

it("keeps the original known, rejected and unrecognized protocol codes", () => {
    expect(requestMessage("en", { kind: "error", err: "bad_value" })).toBe("Invalid value. (bad_value)");
    expect(requestMessage("en", { kind: "rejected", err: "unsupported" })).toBe("Not supported (unsupported)");
    expect(requestMessage("en", { kind: "error", err: "constructor" })).toBe("Request rejected. (constructor)");
});
