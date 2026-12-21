import { describe, expect, it } from "vitest";
import { speakerBadge, speakerReadouts } from "../../src/pages/bluetooth";

describe("external speaker card", () => {
    it("maps link states to badges without inventing unknown values", () => {
        expect(speakerBadge("en", "v2")).toEqual({ text: "Online", tone: "primary", shape: "check" });
        expect(speakerBadge("en", "v1").tone).toBe("warn");
        expect(speakerBadge("zh", "offline")).toEqual({ text: "离线", tone: "danger", shape: "dash" });
        expect(speakerBadge("en", "none")).toEqual({ text: "Not paired", shape: "dash" });
        expect(speakerBadge("en", undefined)).toEqual({ text: "--", shape: "dash" });
        expect(speakerBadge("en", "future")).toEqual({ text: "--", shape: "dash" });
    });

    it("formats readouts in card order and leaves unknown fields as placeholders", () => {
        const online = speakerReadouts("en", {
            link: "v2", mac: "AA:BB:CC:DD:EE:FF", fw: "ES-1.2.3", sn: "SPK0001", pn: "P2-BUZ-1", hw: "V1.0",
            provisioned: true, batt: 66, chg: true, usb: true,
            low: false, amp_fault: true, state: "ringing", level: 2, sound: 3, hb_age_s: 1, params_src: "p2_acked",
            params: { volume: 80, level1: 0, level2: 1, level3: 2, mute_s: 300, lost_tone: 255, delay_s: 10,
                lost_volume: 255, led: 1, vibrate: 0 },
        });
        expect(online).toEqual([
            "Online", "AA:BB:CC:DD:EE:FF", "ES-1.2.3", "SPK0001", "P2-BUZ-1", "V1.0", "Provisioned", "66%",
            "charging, USB, amplifier fault", "Sounding", "2 / 3", "1 s", "P2, applied", "80%", "0 / 1 / 2", "300 s",
            "silent / 10 s / same as volume", "on / off",
        ]);
        // 离线：电量、供电、状态、等级、心跳未知；身份保留；全零 MAC 视为未知。
        const offline = speakerReadouts("zh", { link: "offline", mac: "00:00:00:00:00:00", fw: "", level: 0 });
        expect(offline.slice(0, 13)).toEqual([
            "离线", undefined, undefined, undefined, undefined, undefined, undefined,
            undefined, undefined, undefined, undefined, undefined, undefined,
        ]);
        expect(speakerReadouts("en", undefined)).toEqual([]);
        expect(speakerReadouts("en", { link: "v1", usb: false, provisioned: false })[6]).toBe("Unprovisioned");
        expect(speakerReadouts("en", { link: "v1", usb: false })[8]).toBe("battery");
    });
});
