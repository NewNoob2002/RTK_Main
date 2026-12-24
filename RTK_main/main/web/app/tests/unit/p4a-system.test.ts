import { expect, it } from "vitest";
import { hwComponentBadge, hwVerdict, requestMessage } from "../../src/pages/system";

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

it("formats PN verification flags in English and Chinese", () => {
    expect(hwVerdict("en", 128)).toEqual({ text: "Matched", tone: "primary", shape: "check" });
    expect(hwVerdict("zh", 129)).toEqual({ text: "未写入", tone: "neutral", shape: "dash" });
    expect(hwVerdict("zh", 130)).toEqual({ text: "格式错误", tone: "danger", shape: "square" });
    expect(hwVerdict("en", 128 | 4 | 8 | 16 | 32 | 64)).toEqual({
        text: "Mismatch: Product, GNSS, 4G, OLED; Unsupported option",
        tone: "danger",
        shape: "square",
    });
    expect(hwVerdict("zh", 128 | 8 | 16)).toEqual({
        text: "与硬件不符：GNSS、4G",
        tone: "danger",
        shape: "square",
    });
    expect(hwVerdict("en", 128 | 64)).toEqual({
        text: "Unsupported option",
        tone: "warn",
        shape: "diamond",
    });
});

it("never renders component fault as not installed", () => {
    expect(hwComponentBadge("en", "running")).toEqual({ text: "Running", tone: "primary", shape: "check" });
    expect(hwComponentBadge("en", "fault")).toEqual({ text: "Fault", tone: "danger", shape: "square" });
    expect(hwComponentBadge("zh", "fault")).toEqual({ text: "故障", tone: "danger", shape: "square" });
    expect(hwComponentBadge("zh", "not_installed")).toEqual({ text: "未安装", tone: "neutral", shape: "dash" });
    expect(hwComponentBadge("zh", "not_built")).toEqual({ text: "未编入", tone: "neutral", shape: "ring" });
    expect(hwComponentBadge("en", undefined).text).toBe("--");
});
