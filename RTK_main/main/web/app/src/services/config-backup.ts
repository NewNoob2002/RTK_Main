// 纯前端配置导出/导入规划与诊断报告构建（不导出密码和工厂只读字段）。
import { settingError } from "../core/caps";
import type { Caps, Hello, StatusGroups, Values } from "../core/protocol";
import type { Conn } from "../core/store";
import { SETTINGS, validSettingValue, type SettingValue } from "../schema/settings";
import { orderEnableLast, type DiagReply, type DiagTasksReply, type SerialBatchItem } from "./config-service";

export const CONFIG_FORMAT = "rtk-config-v1";
export const DIAG_FORMAT = "rtk-diag-v1";

export interface ConfigSnapshot {
    readonly format: typeof CONFIG_FORMAT;
    readonly exportedAt: string;
    readonly board?: string;
    readonly fw?: string;
    readonly settings: Readonly<Record<string, string>>;
}

export interface ConfigDiffItem {
    readonly key: string;
    readonly from: string;
    readonly to: string;
    readonly item: SerialBatchItem;
}

export type ConfigImportPlan =
    | { readonly kind: "error"; readonly reason: "bad_json" | "bad_format" }
    | { readonly kind: "ok"; readonly changes: readonly ConfigDiffItem[]; readonly unchanged: number; readonly skipped: number };

/** Converts a confirmed setting value to its wire string representation. */
function wireValue(value: SettingValue | undefined): string | undefined {
    if (typeof value === "boolean") return value ? "1" : "0";
    if (typeof value === "number" || typeof value === "string") return String(value);
    return undefined;
}

/** Checks whether a settings key is safe to include in user configuration backups. */
function isBackupKey(key: string): key is keyof typeof SETTINGS {
    if (!Object.prototype.hasOwnProperty.call(SETTINGS, key)) return false;
    const spec = SETTINGS[key as keyof typeof SETTINGS];
    return spec.clearBy === "config" && !("factory" in spec && spec.factory);
}

/** Builds a clean, secret-free configuration backup snapshot from confirmed device config. */
export function exportConfigSnapshot(hello: Hello | undefined, config: Values, now = new Date()): ConfigSnapshot {
    const settings: Record<string, string> = {};
    for (const key of Object.keys(SETTINGS)) {
        if (!isBackupKey(key)) continue;
        const wire = wireValue(config[key]);
        if (wire === undefined) continue;
        if (validSettingValue(SETTINGS[key], wire)) settings[key] = wire;
    }
    return {
        format: CONFIG_FORMAT,
        exportedAt: now.toISOString(),
        ...(hello?.board && { board: hello.board }),
        ...(hello?.fw && { fw: hello.fw }),
        settings,
    };
}

/** Parses and validates a backup JSON file against live device capabilities and current config. */
export function planConfigImport(raw: string, current: Values, caps: Caps): ConfigImportPlan {
    let parsed: unknown;
    try { parsed = JSON.parse(raw); } catch { return { kind: "error", reason: "bad_json" }; }
    if (typeof parsed !== "object" || parsed === null || Array.isArray(parsed)) {
        return { kind: "error", reason: "bad_format" };
    }
    const obj = parsed as Record<string, unknown>;
    const rawSettings = obj.settings;
    if (obj.format !== CONFIG_FORMAT || typeof rawSettings !== "object" || rawSettings === null || Array.isArray(rawSettings)) {
        return { kind: "error", reason: "bad_format" };
    }
    const rawChanges: ConfigDiffItem[] = [];
    let unchanged = 0;
    let skipped = 0;
    for (const [key, val] of Object.entries(rawSettings as Record<string, unknown>)) {
        if (!isBackupKey(key)) { skipped++; continue; }
        const wire = typeof val === "boolean" ? (val ? "1" : "0")
            : typeof val === "number" || typeof val === "string" ? String(val) : undefined;
        if (wire === undefined || !validSettingValue(SETTINGS[key], wire) || settingError(caps, undefined, key, wire)) {
            skipped++;
            continue;
        }
        const cur = wireValue(current[key]) ?? "";
        if (cur === wire) { unchanged++; continue; }
        rawChanges.push({
            key, from: cur, to: wire,
            item: { key, label: key, request: { t: "set", key, value: wire } },
        });
    }
    // 启用类开关排到最后，保证 APN/主机/端口等依赖参数先落盘。
    let ordered = rawChanges.map((c) => c.item);
    for (const enKey of ["net.enable", "mqtt.enable", "ntrip.enable"]) ordered = orderEnableLast(ordered, enKey);
    const byKey = new Map(rawChanges.map((c) => [c.key, c]));
    const changes = ordered.map((it) => byKey.get(it.key!)!).filter(Boolean);
    return { kind: "ok", changes, unchanged, skipped };
}

/** Builds a secret-free diagnostic report snapshot for field troubleshooting. */
export function buildDiagReport(input: {
    hello?: Hello;
    conn: Conn;
    status: StatusGroups;
    config: Values;
    caps: Caps;
    frontend: {
        transport: { dropped: number; truncated: number; reconnects: number };
        requests: { late: number; timeouts: number };
    };
    diag?: DiagReply;
    tasks?: DiagTasksReply;
    now?: Date;
}) {
    const now = input.now ?? new Date();
    return {
        format: DIAG_FORMAT,
        exportedAt: now.toISOString(),
        device: input.hello ?? null,
        connection: input.conn,
        status: input.status,
        config: exportConfigSnapshot(input.hello, input.config, now).settings,
        capKeys: Object.keys(input.caps).sort(),
        frontend: input.frontend,
        diag: input.diag ?? null,
        tasks: input.tasks ?? null,
    };
}

/** Builds a filesystem-safe UTC stamp like 20261208-101500. */
export function fileStamp(now = new Date()): string {
    return now.toISOString().replace(/[-:]/g, "").replace(/\..+$/, "").replace("T", "-");
}

/** Sanitizes a device identifier for use inside an exported filename. */
export function safeTag(raw?: string): string {
    const clean = (raw ?? "").replace(/[^0-9A-Za-z_-]+/g, "-").replace(/^-+|-+$/g, "");
    return clean || "device";
}
