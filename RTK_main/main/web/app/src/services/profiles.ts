// 本地常用服务器配置模板（仅存于浏览器 localStorage，绝不保存密码字段）。
export type ProfileKind = "mqtt" | "ntrip";

export interface ServerProfile {
    readonly name: string;
    readonly values: Readonly<Record<string, string>>;
}

export const PROFILE_KEYS: Readonly<Record<ProfileKind, readonly string[]>> = {
    mqtt: ["mqtt.host", "mqtt.port", "mqtt.tls", "mqtt.client_id", "mqtt.user", "mqtt.interval"],
    ntrip: ["ntrip.host", "ntrip.port", "ntrip.tls", "ntrip.mount", "ntrip.user", "ntrip.gga_interval"],
};

const STORAGE_PREFIX = "rtk.profiles.v1.";
const MAX_PROFILES = 12;

/** Filters a value map down to the allowed non-secret keys for one profile kind. */
function sanitizeValues(kind: ProfileKind, raw: unknown): Record<string, string> {
    const out: Record<string, string> = {};
    if (typeof raw !== "object" || raw === null || Array.isArray(raw)) return out;
    const obj = raw as Record<string, unknown>;
    for (const key of PROFILE_KEYS[kind]) {
        const val = obj[key];
        if (typeof val === "string") out[key] = val;
    }
    return out;
}

/** Reads saved templates for one service kind, returning empty when storage is unavailable. */
export function loadProfiles(kind: ProfileKind, storage: Pick<Storage, "getItem"> | undefined = defaultStorage()): ServerProfile[] {
    if (!storage) return [];
    let raw: string | null = null;
    try { raw = storage.getItem(STORAGE_PREFIX + kind); } catch { return []; }
    if (!raw) return [];
    let parsed: unknown;
    try { parsed = JSON.parse(raw); } catch { return []; }
    if (!Array.isArray(parsed)) return [];
    const seen = new Set<string>();
    const out: ServerProfile[] = [];
    for (const entry of parsed) {
        if (out.length >= MAX_PROFILES) break;
        if (typeof entry !== "object" || entry === null || Array.isArray(entry)) continue;
        const rec = entry as Record<string, unknown>;
        const name = typeof rec.name === "string" ? rec.name.trim().slice(0, 32) : "";
        if (!name || seen.has(name)) continue;
        seen.add(name);
        out.push({ name, values: sanitizeValues(kind, rec.values) });
    }
    return out;
}

/** Saves or replaces a named template (never storing password fields) and returns the updated list. */
export function saveProfile(
    kind: ProfileKind,
    rawName: string,
    values: Readonly<Record<string, string>>,
    storage: Pick<Storage, "getItem" | "setItem"> | undefined = defaultStorage(),
): ServerProfile[] {
    const name = rawName.trim().slice(0, 32);
    const list = loadProfiles(kind, storage);
    if (!name) return list;
    const next = list.filter((p) => p.name !== name);
    next.unshift({ name, values: sanitizeValues(kind, values) });
    const bounded = next.slice(0, MAX_PROFILES);
    try { storage?.setItem(STORAGE_PREFIX + kind, JSON.stringify(bounded)); } catch { /* ignore quota/private mode */ }
    return bounded;
}

/** Deletes a named template and returns the updated list. */
export function deleteProfile(
    kind: ProfileKind,
    name: string,
    storage: Pick<Storage, "getItem" | "setItem"> | undefined = defaultStorage(),
): ServerProfile[] {
    const next = loadProfiles(kind, storage).filter((p) => p.name !== name);
    try { storage?.setItem(STORAGE_PREFIX + kind, JSON.stringify(next)); } catch { /* ignore quota/private mode */ }
    return next;
}

/** Safely accesses browser localStorage without failing in Node tests or restricted iframes. */
function defaultStorage(): Storage | undefined {
    try { return typeof localStorage !== "undefined" ? localStorage : undefined; } catch { return undefined; }
}
