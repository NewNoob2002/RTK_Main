import { expect, it } from "vitest";
import type { Caps, Values } from "../../src/core/protocol";
import { formatMqttErr } from "../../src/pages/network";
import {
    buildDiagReport, CONFIG_FORMAT, DIAG_FORMAT, exportConfigSnapshot, planConfigImport,
} from "../../src/services/config-backup";
import { deleteProfile, loadProfiles, saveProfile } from "../../src/services/profiles";

const CAPS: Caps = {
    "gnss.rate": [1, 5, 10],
    "gnss.cutoff": { min: 0, max: 90 },
    "net.enable": [0, 1],
    "net.apn": { maxLen: 31 },
    "mqtt.enable": [0, 1],
    "mqtt.host": { maxLen: 63 },
    "mqtt.port": { min: 1, max: 65535 },
    "mqtt.tls": [0, 1],
};

it("exports non-secret configuration and plans validated, enable-last imports", () => {
    const config: Values = {
        "gnss.rate": 10,
        "gnss.cutoff": 15,
        "factory.sn": "P2-SECRET-SN",
        "net.enable": true,
        "net.apn": "cmnet",
        "net.pass": { set: true },
        "mqtt.enable": false,
        "mqtt.host": "old.broker",
        "mqtt.port": 8883,
        "mqtt.tls": true,
        "mqtt.pass": { set: true },
    };
    const snap = exportConfigSnapshot({ t: "hello", proto: 1, board: "P2", fw: "3.1.2" }, config);
    expect(snap.format).toBe(CONFIG_FORMAT);
    expect(snap.settings["gnss.rate"]).toBe("10");
    expect(snap.settings["net.enable"]).toBe("1");
    expect(snap.settings["factory.sn"]).toBeUndefined();
    expect(snap.settings["net.pass"]).toBeUndefined();
    expect(snap.settings["mqtt.pass"]).toBeUndefined();

    const imported = JSON.stringify({
        format: CONFIG_FORMAT,
        settings: {
            "mqtt.enable": "1",
            "mqtt.host": "new.broker",
            "mqtt.pass": "never-allowed",
            "factory.sn": "HACK",
            "gnss.rate": "10",
            "gnss.cutoff": "999",
            "unknown.key": "1",
        },
    });
    const plan = planConfigImport(imported, config, CAPS);
    expect(plan.kind).toBe("ok");
    if (plan.kind === "ok") {
        expect(plan.unchanged).toBe(1);
        expect(plan.skipped).toBe(4);
        expect(plan.changes.map((c) => c.key)).toEqual(["mqtt.host", "mqtt.enable"]);
    }
    expect(planConfigImport("{bad", config, CAPS)).toEqual({ kind: "error", reason: "bad_json" });
    expect(planConfigImport('{"format":"wrong"}', config, CAPS)).toEqual({ kind: "error", reason: "bad_format" });
});

it("builds a secret-free diagnostic report including heap and task snapshots", () => {
    const report = buildDiagReport({
        hello: { t: "hello", proto: 1, board: "P2", fw: "3.1.2", bt_name: "P2-0056" },
        conn: { state: "online" },
        status: { dev: { uptime_s: 120, heap_free: 40000 } },
        config: { "mqtt.host": "broker.test", "mqtt.pass": { set: true }, "factory.sn": "1826M0056" },
        caps: CAPS,
        frontend: { transport: { dropped: 0, truncated: 0, reconnects: 1 }, requests: { late: 0, timeouts: 0 } },
        diag: { t: "diag", id: 1, heap_8bit: { free: 40000 } },
        tasks: { t: "diag.tasks", id: 2, task_count: 1, tasks: { main: { stack: 4096, hwm: 1024 } } },
    });
    expect(report.format).toBe(DIAG_FORMAT);
    expect(report.config["mqtt.host"]).toBe("broker.test");
    expect(report.config["mqtt.pass"]).toBeUndefined();
    expect(report.config["factory.sn"]).toBeUndefined();
    expect(report.diag?.heap_8bit?.free).toBe(40000);
    expect(report.tasks?.task_count).toBe(1);
});

it("stores local server profiles without passwords and handles delete/corrupt storage", () => {
    const map = new Map<string, string>();
    const storage = {
        getItem: (k: string) => map.get(k) ?? null,
        setItem: (k: string, v: string) => { map.set(k, v); },
    };
    const saved = saveProfile("mqtt", "VPS TLS", {
        "mqtt.host": "34.150.68.236", "mqtt.port": "8883", "mqtt.tls": "1", "mqtt.pass": "TOP-SECRET",
    }, storage);
    expect(saved).toHaveLength(1);
    expect(saved[0]!.values["mqtt.host"]).toBe("34.150.68.236");
    expect(saved[0]!.values["mqtt.pass"]).toBeUndefined();
    expect(loadProfiles("mqtt", storage)).toEqual(saved);
    expect(deleteProfile("mqtt", "VPS TLS", storage)).toEqual([]);

    map.set("rtk.profiles.v1.ntrip", "{corrupt");
    expect(loadProfiles("ntrip", storage)).toEqual([]);
});

it("formats firmware MQTT error codes with readable EN/ZH descriptions while keeping raw codes", () => {
    expect(formatMqttErr("zh", 0)).toBe("0 · 无");
    expect(formatMqttErr("zh", -104)).toContain("-104");
    expect(formatMqttErr("zh", -104)).toContain("未导入 CA");
    expect(formatMqttErr("en", -103)).toContain("CA checksum mismatch");
    expect(formatMqttErr("zh", 5)).toContain("TLS");
    expect(formatMqttErr("en", 128)).toContain("Subscription rejected");
    expect(formatMqttErr("en", -5)).toBe("-5");
});
