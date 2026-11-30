// @vitest-environment happy-dom
import { describe, expect, it } from "vitest";
import { llhToEcef, ecefToEnu } from "../../src/charts/geo";
import { RingBuffer } from "../../src/charts/ring-buffer";
import { projectSky } from "../../src/charts/skyplot";
import { en } from "../../src/i18n/en";
import { zh } from "../../src/i18n/zh";
import { preferredLanguage, t } from "../../src/i18n";
import { filterPreset, restoreOutputDefaults } from "../../src/services/output-presets";
import { OTA_HEADER_BYTES, decodeUtf8, parseOtaHeader } from "../../src/services/ota-header";
import { h } from "../../src/ui/dom";

describe("pure helpers", () => {
    it("bounds and resets an ordered ring buffer, preserving gaps", () => {
        const ring = new RingBuffer<number | undefined>(3);
        ring.push(1);
        ring.push(undefined);
        expect(ring.snapshot()).toEqual([1, undefined]);
        ring.push(3);
        ring.push(4);
        expect(ring.snapshot()).toEqual([undefined, 3, 4]);
        ring.clear();
        expect(ring.snapshot()).toEqual([]);
        ring.push(5);
        expect(ring.snapshot()).toEqual([5]);
    });

    it("converts known WGS84 points to ECEF and ENU within a millimeter", () => {
        const origin = { latDeg: 0, lonDeg: 0, heightM: 0 };
        expect(llhToEcef(origin)).toEqual({ x: 6378137, y: 0, z: 0 });
        expect(llhToEcef({ latDeg: 90, lonDeg: 0, heightM: 0 }).z).toBeCloseTo(6356752.314245, 3);
        const at45 = llhToEcef({ latDeg: 45, lonDeg: 45, heightM: 0 });
        expect(at45.x).toBeCloseTo(3194419.145061, 3);
        expect(at45.y).toBeCloseTo(3194419.145061, 3);
        expect(at45.z).toBeCloseTo(4487348.408866, 3);
        const local = ecefToEnu({ x: 6378140, y: 1, z: 2 }, origin);
        expect(local).toEqual({ east: 1, north: 2, up: 3 });
        const rotated = ecefToEnu({ x: -1, y: 6378140, z: 2 }, { ...origin, lonDeg: 90 });
        expect(rotated.east).toBeCloseTo(1, 3);
        expect(rotated.north).toBeCloseTo(2, 3);
        expect(rotated.up).toBeCloseTo(3, 3);
    });

    it("projects sky positions north-up and clockwise, ignoring invalid observations", () => {
        expect(projectSky(0, 0, 100)).toEqual({ x: 0, y: -100 });
        expect(projectSky(45, 90, 100)?.x).toBeCloseTo(50);
        expect(projectSky(30, 180, 100)?.y).toBeCloseTo(100 * 2 / 3);
        expect(projectSky(0, 270, 100)?.x).toBeCloseTo(-100);
        expect(projectSky(90, 90, 100)?.x).toBe(0);
        expect(projectSky(-1, 90, 100)).toBeUndefined();
        expect(projectSky(30, NaN, 100)).toBeUndefined();
    });

    it("covers every English message exactly once and selects the first-run locale", () => {
        expect(Object.keys(zh).sort()).toEqual(Object.keys(en).sort());
        expect(Object.values(zh).every(Boolean)).toBe(true);
        expect(preferredLanguage("zh-CN")).toBe("zh");
        expect(preferredLanguage("fr")).toBe("en");
        expect(t("zh", "system")).toBe(zh.system);
    });

    it("parses bounded OTA image headers and preserves raw project name bytes", () => {
        const raw = new ArrayBuffer(OTA_HEADER_BYTES);
        const bytes = new Uint8Array(raw);
        expect(parseOtaHeader(raw)).toBeUndefined();
        bytes[0] = 0xe9;
        expect(parseOtaHeader(raw)).toBeUndefined();
        new DataView(raw).setUint32(32, 0xabcd5432, true);
        bytes.set([0xef, 0xbb, 0xbf, 0xf0, 0x9f, 0xab, 0x90, 0, 50], 48);
        bytes.set([0xc0, 0xaf, 0, 99], 80);
        expect(parseOtaHeader(raw)?.version).toBe("\ufeff\u{1fad0}");
        expect(parseOtaHeader(raw)?.projectBytes).toEqual(new Uint8Array([0xc0, 0xaf]));
        expect(parseOtaHeader(raw.slice(0, 287))).toBeUndefined();
        expect(parseOtaHeader(new ArrayBuffer(0))).toBeUndefined();
        expect(decodeUtf8(new Uint8Array([0xe2, 0x82, 0x61, 0xed, 0xa0, 0x80, 0xe2, 0x82])))
            .toBe("\ufffda\ufffd\ufffd\ufffd\ufffd");
        bytes.fill(65, 80, 112);
        expect(parseOtaHeader(raw)?.projectBytes).toHaveLength(32);
    });

    it("filters presets to known rows and picks the greatest eligible period by mask", () => {
        const catalog = {
            periods: [5000, 1000, 200, 0, 500],
            rows: { GGA: [500, 1000, 500, 29], GSV: [-1, 1000, 1000, 10], GST: [-1, 200, 200, 4] },
        } as const;
        expect(filterPreset(catalog, { GGA: 1200, GSV: 999, GST: 200, RMC: 1000 })).toEqual({
            requests: [{ t: "set", key: "gnss.out.gga", value: "0.5" }, { t: "set", key: "gnss.out.gst", value: "0.2" }],
            skipped: ["GSV", "RMC"],
        });
        expect(filterPreset(catalog, { GSV: 0, GST: 0 })).toEqual({
            requests: [{ t: "set", key: "gnss.out.gsv", value: "0" }],
            skipped: ["GST"],
        });
        expect(restoreOutputDefaults(catalog)).toEqual([{ t: "set", key: "gnss.out.gga", value: "default" }]);
    });

    it("renders untrusted device names literally and does not install inline event handlers", () => {
        const text = '<img src=x onerror="throw 1"><script>throw 2</script>';
        const el = h("div", { attrs: { onclick: "throw 3", srcdoc: text } }, [text, h("span", { text })]);
        expect(el.textContent).toBe(text + text);
        expect(el.querySelector("img,script")).toBeNull();
        expect(el.hasAttribute("onclick")).toBe(false);
        expect(el.hasAttribute("srcdoc")).toBe(false);
    });
});
