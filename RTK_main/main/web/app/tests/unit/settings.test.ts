import { describe, expect, it } from "vitest";
import { settingError } from "../../src/core/caps";
import type { Caps, Catalog } from "../../src/core/protocol";
import { settingFor, SETTINGS, validSettingValue, type Setting } from "../../src/schema/settings";

const BOOL_KEYS = [
    "ind.netlost.enable", "ind.netlost.beep", "spk.led", "spk.vibrate",
    "gnss.const.gps", "gnss.const.bds", "gnss.const.glo", "gnss.const.gal", "gnss.gga_gate.enabled",
    "bt.pair_next", "net.enable", "ntrip.enable", "ntrip.tls", "mqtt.enable", "mqtt.tls",
] as const;
const PERIOD_KEYS = ["gnss.out.gga", "gnss.out.gsa", "gnss.out.gsv", "gnss.out.gst", "gnss.out.rmc"] as const;
const ENUMS = [
    { key: "spk.lost_volume", values: [...Array.from({ length: 101 }, (_, i) => i), 255], invalid: "101", unit: undefined },
    { key: "gnss.rate", values: [1, 2, 5, 10, 20], invalid: "4", unit: "Hz" },
    { key: "net.auth", values: [0, 1, 2, 3], invalid: "4", unit: undefined },
    { key: "rtcm.source", values: ["auto", "phone", "ntrip"], invalid: "AUTO", unit: undefined },
] as const;
const INTEGERS = [
    { key: "ind.netlost.threshold_s", min: 10, max: 3600, unit: "s" },
    { key: "ind.netlost.mask", min: 1, max: 7, unit: undefined },
    { key: "spk.volume", min: 0, max: 100, unit: undefined },
    { key: "spk.mute_s", min: 0, max: 65535, unit: "s" },
    { key: "spk.delay_s", min: 0, max: 60, unit: "s" },
    { key: "spk.lost_tone", min: 0, max: 255, unit: undefined },
    { key: "gnss.cutoff", min: 0, max: 90, unit: "°" },
    { key: "gnss.gga_gate.min_sats", min: 0, max: 40, unit: "satellites" },
    { key: "mqtt.port", min: 1, max: 65535, unit: undefined },
    { key: "mqtt.interval", min: 1, max: 3600, unit: "s" },
    { key: "ntrip.port", min: 1, max: 65535, unit: undefined },
    { key: "ntrip.gga_interval", min: 0, max: 60, unit: "s" },
] as const;
const MAC = "aA:bb:cc:DD:00:ff";
const TEXT = [
    { key: "bt.wl.add", min: 17, max: 17, valid: MAC, invalid: ["gg:bb:cc:dd:00:ff", "aa-bb-cc-dd-00-ff"], clearBy: "status:bt" },
    { key: "bt.wl.del", min: 17, max: 17, valid: MAC, invalid: ["A:bb:cc:dd:ee:ff", "aabbccddeeff"], clearBy: "status:bt" },
    { key: "factory.sn", min: 1, max: 16, valid: "P2-001", invalid: ["", "x".repeat(17), "SN_001"], clearBy: "config" },
    { key: "factory.pn", min: 0, max: 13, valid: "1221160311112", invalid: ["122116031111", "12211603111121", "122116031111A"], clearBy: "config" },
    { key: "factory.hw_rev", min: 0, max: 12, valid: "V1.41", invalid: ["V1 41", "x".repeat(13)], clearBy: "config" },
    { key: "net.apn", min: 0, max: 31, valid: "data.apn", invalid: ['a"b', "a\\b"], clearBy: "config" },
    { key: "net.user", min: 0, max: 31, valid: "modem:user", invalid: ['a"b', "a\\b"], clearBy: "config" },
    { key: "net.pass", min: 0, max: 31, valid: "p@ss:!", invalid: ['a"b', "a\\b"], clearBy: "ack" },
    { key: "mqtt.host", min: 0, max: 63, valid: "Broker-1.example", invalid: ["b:1883", "x/y", "@x"], clearBy: "config" },
    { key: "mqtt.client_id", min: 0, max: 63, valid: "550e8400-e29b-41d4-a716-446655440000", invalid: ["a b", 'a"b', "a\\b", "a;b", "a,b", "é"], clearBy: "config" },
    { key: "mqtt.user", min: 0, max: 63, valid: "tok_0123456789abcdef0123456789ab", invalid: ["a b", 'a"b', "a\\b", "a;b", "a,b", "é"], clearBy: "config" },
    { key: "mqtt.pass", min: 0, max: 63, valid: "p@ss:!", invalid: ['a"b', "a\\b", "a;b"], clearBy: "ack" },
    { key: "ntrip.host", min: 0, max: 63, valid: "Cast-1.example", invalid: ["caster:2101", "x/y", "@x", "host_name"], clearBy: "config" },
    { key: "ntrip.mount", min: 0, max: 31, valid: 'M/"\\:', invalid: ["n ame"], clearBy: "config" },
    { key: "ntrip.user", min: 0, max: 63, valid: 'user@"\\', invalid: ["a:b"], clearBy: "config" },
    { key: "ntrip.pass", min: 0, max: 63, valid: 'p:a"\\', invalid: ["p ass"], clearBy: "ack" },
] as const;

/** Returns the declared setting and fails if a regression removed it. */
function requireSetting(key: string): Setting {
    const setting = settingFor(key);
    if (!setting) throw new Error("Missing setting " + key);
    return setting;
}

describe("V1 setting schema", () => {
    it("covers every static key with an explicit test case", () => {
        const covered = [...BOOL_KEYS, ...PERIOD_KEYS, ...ENUMS.map(({ key }) => key),
            ...INTEGERS.map(({ key }) => key), ...TEXT.map(({ key }) => key)];
        expect(Object.keys(SETTINGS).sort()).toEqual(covered.sort());
        expect(requireSetting("factory.sn").factory).toBe(true);
    });

    it.each(BOOL_KEYS)("%s accepts exactly the wire switch values", (key) => {
        const setting = requireSetting(key);
        expect(setting).toMatchObject({ cap: key, clearBy: "config", domain: { kind: "boolean" } });
        for (const value of ["0", "1"]) expect(validSettingValue(setting, value)).toBe(true);
        for (const value of ["", "2", "true", "01", "0\n"]) expect(validSettingValue(setting, value)).toBe(false);
    });

    it.each(ENUMS)("$key accepts its declared enum and no coerced values", ({ key, values, invalid, unit }) => {
        const setting = requireSetting(key);
        expect(setting).toMatchObject({ cap: key, clearBy: "config", unit, domain: { kind: "enum", values } });
        for (const value of values) expect(validSettingValue(setting, String(value))).toBe(true);
        for (const value of [invalid, "", " " + values[0]]) expect(validSettingValue(setting, value)).toBe(false);
    });

    it.each(INTEGERS)("$key uses inclusive, unpadded integer bounds", ({ key, min, max, unit }) => {
        const setting = requireSetting(key);
        expect(setting).toMatchObject({ cap: key, clearBy: "config", unit, domain: { kind: "integer", min, max } });
        for (const value of [min, max]) expect(validSettingValue(setting, String(value))).toBe(true);
        for (const value of [String(min - 1), String(max + 1), "01", "+1", "1.0", "0x01", "1e0", "1\n"]) {
            expect(validSettingValue(setting, value)).toBe(false);
        }
    });

    it.each(TEXT)("$key enforces the wire character set, length and pending source",
        ({ key, min, max, valid, invalid, clearBy }) => {
            const setting = requireSetting(key);
            expect(setting).toMatchObject({ cap: key, clearBy, domain: { kind: "text", min, max } });
            const fill = key === "factory.pn" ? "9" : "A";
            const first = min === 17 ? MAC : fill.repeat(min);
            const last = min === 17 ? MAC : fill.repeat(max);
            for (const value of [valid, first, last]) {
                expect(validSettingValue(setting, value)).toBe(true);
                expect(settingError({ [key]: true }, undefined, key, value)).toBeUndefined();
            }
            for (const value of [...invalid, valid + "\n", "设备", valid + "\0", "A".repeat(max + 1)]) {
                expect(validSettingValue(setting, value)).toBe(false);
                expect(settingError({ [key]: true }, undefined, key, value)).toBe("bad_value");
            }
        },
    );

    it.each([...PERIOD_KEYS, "gnss.out.rtcm1077"])("%s uses the catalog and bounded decimal seconds", (key) => {
        const setting = requireSetting(key);
        expect(setting).toMatchObject({ cap: "catalog", clearBy: "catalog", unit: "ms",
            domain: { kind: "period", min: 0, max: 128000, reset: "default" } });
        for (const value of ["0", "0.001", "1.125", "128", "default"]) expect(validSettingValue(setting, value)).toBe(true);
        for (const value of ["", "-1", "128.001", "0.0001", "00.1", ".1", "1.", "default\n"]) {
            expect(validSettingValue(setting, value)).toBe(false);
        }
    });
});

describe("validation with device capabilities", () => {
    it("distinguishes unregistered keys, missing capabilities and narrowed domains", () => {
        const caps: Caps = {
            "gnss.rate": [1, 5], "gnss.cutoff": { min: 15, max: 45 }, "net.apn": { maxLen: 4 },
            "factory.sn": { min: 2, max: 8 }, "rtcm.source": ["phone", "ntrip"],
        };
        const cases = [
            ["constructor", "1", "unknown_key"], ["gnss.out.", "1", "unknown_key"],
            ["gnss.out.gga\n", "1", "unknown_key"], ["gnss.const.gps", "1", "unsupported"],
            ["gnss.rate", "5", undefined], ["gnss.rate", "20", "bad_value"], ["gnss.rate", "50", "bad_value"],
            ["gnss.cutoff", "14", "bad_value"], ["gnss.cutoff", "15", undefined],
            ["gnss.cutoff", "45", undefined], ["gnss.cutoff", "46", "bad_value"],
            ["net.apn", "data", undefined], ["net.apn", "data2", "bad_value"],
            ["factory.sn", "12345678", undefined], ["factory.sn", "1", "bad_value"],
            ["rtcm.source", "phone", undefined], ["rtcm.source", "auto", "bad_value"],
        ] as const;
        for (const [key, value, result] of cases) expect(settingError(caps, undefined, key, value)).toBe(result);
    });

    it("enforces the catalog mask, including Off and factory defaults", () => {
        const catalog: Catalog = {
            periods: [0, 100, 1001, 128000],
            rows: { GGA: [-1, 100, 100, 13], RTCM1077: [-1, 100, 100, 2] },
        };
        expect(settingError({}, undefined, "gnss.out.gga", "0")).toBe("unsupported");
        expect(settingError({}, catalog, "gnss.out.gll", "default")).toBe("unsupported");
        for (const value of ["0", "1.001", "128", "default"]) {
            expect(settingError({}, catalog, "gnss.out.gga", value)).toBeUndefined();
        }
        for (const value of ["0.1", "128.001"]) expect(settingError({}, catalog, "gnss.out.gga", value)).toBe("bad_value");
        expect(settingError({}, catalog, "gnss.out.rtcm1077", "0")).toBe("bad_value");
        expect(settingError({}, catalog, "gnss.out.rtcm1077", "0.1")).toBeUndefined();
    });
});
