// WebSocket v1 边界。仅向核心层暴露经校验的字段。
import { settingFor, type SettingValue } from "../schema/settings";

export const MAX_FRAME_BYTES = 1024;
export const MAX_REQUEST_ID = 65535;
const MAX_STRING_LENGTH = 128;
const MAX_PERIODS = 24;

export type Values = Readonly<Record<string, SettingValue>>;
export type CapDomain =
    | readonly (number | string)[]
    | Readonly<{ min: number; max: number }>
    | Readonly<{ maxLen: number }>
    | boolean;
export type Caps = Readonly<Record<string, CapDomain>>;

export type Request =
    | { readonly t: "set"; readonly key: string; readonly value: string }
    | { readonly t: "cmd"; readonly name: string }
    | { readonly t: "unlock"; readonly token: string };

export interface Hello {
    readonly t: "hello";
    readonly proto: 1;
    readonly board?: string;
    readonly fw?: string;
    readonly bt_name?: string;
    readonly console?: string;
    readonly factory?: boolean;
    readonly caps?: Caps;
}

export interface StatusGroups {
    readonly dev?: Readonly<Partial<Record<
        "uptime_s" | "heap_free" | "heap_min" | "heap_largest" | "heap_int_free" | "heap_int_min", number
    >>> & { readonly reset?: string };
    readonly gnss?: Readonly<Partial<Record<"state" | "model" | "fw" | "fix", string>>> &
        Readonly<Partial<Record<"sats" | "hacc_mm" | "hz", number>>>;
    readonly bt?: { readonly whitelist?: readonly string[] };
    readonly cellular?: Readonly<Partial<Record<"phase" | "sim" | "ip" | "ntrip", string>>> &
        { readonly csq?: number; readonly enable_pending?: boolean };
    readonly corr?: Readonly<Partial<Record<"mode" | "active" | "link", string>>> & {
        readonly age_ms?: number;
        readonly rx?: Readonly<Partial<Record<"ntrip" | "phone", number>>>;
        readonly drop?: number;
    };
    readonly mqtt?: {
        readonly state?: string;
        readonly err?: number;
        readonly pub_ok?: number;
        readonly pub_fail?: number;
        readonly rx?: number;
        readonly warn?: number;
    };
}

export type CatalogRow = readonly [configured: number, defaultMs: number, applied: number, mask: number];
export interface Catalog {
    readonly rows: Readonly<Record<string, CatalogRow>>;
    readonly periods: readonly number[];
    readonly model?: string;
    readonly ignored?: number;
}
export interface Satellite {
    readonly system: number;
    readonly prn: number;
    readonly elevation: number;
    readonly azimuth: number;
    readonly cn0: number;
    readonly used: boolean;
}
export interface Sats {
    readonly t: "sats";
    readonly age_ms?: number;
    readonly rows: readonly Satellite[];
}
const FIX_TYPES = ["none", "single", "dgps", "float", "fixed"] as const;
type FixType = typeof FIX_TYPES[number];
export type Pos = Readonly<{ t: "pos"; fix: FixType }> &
    Readonly<Partial<Record<"lat" | "lon" | "utc", string>>> &
    Readonly<Partial<Record<"age_ms" | "alt_mm" | "geoid_mm" | "sats" | "hdop" | "pdop" | "vdop" |
        "diff_age_ds" | "station" | "hacc_mm" | "speed_mmps" | "course_cdeg", number>>>;

type Counts = Readonly<Record<string, number>>;
export type Reply =
    | { readonly t: "ack"; readonly id: number; readonly ok: boolean; readonly err?: string;
        readonly mounts?: readonly string[]; readonly catalog?: Catalog }
    | { readonly t: "diag"; readonly id: number; readonly heap_8bit?: Counts; readonly heap_internal?: Counts;
        readonly arena?: Readonly<Record<string, number | Counts>>; readonly truncated?: boolean }
    | { readonly t: "diag.tasks"; readonly id: number; readonly task_count?: number;
        readonly tasks?: Readonly<Record<string, Counts>> };
export type Frame = Hello | Reply | Sats | Pos
    | { readonly t: "caps"; readonly cellular: boolean; readonly caps: Caps }
    | { readonly t: "config"; readonly values: Values }
    | { readonly t: "status"; readonly groups: StatusGroups }
    | { readonly t: "bye"; readonly reason?: string };

export interface DecodedFrame {
    readonly frame?: Frame;
    readonly dropped: number;
    readonly truncated: number;
}

/** Returns the UTF-8 byte length, including replacement bytes for unpaired surrogates. */
export function utf8Bytes(text: string): number {
    let bytes = 0;
    for (const codePoint of text) {
        const code = codePoint.charCodeAt(0);
        bytes += codePoint.length === 2 ? 4 : code < 0x80 ? 1 : code < 0x800 ? 2 : 3;
    }
    return bytes;
}

/** Narrows a JSON value to a non-array object. */
export function objectValue(value: unknown): Record<string, unknown> | undefined {
    return typeof value === "object" && value !== null && !Array.isArray(value)
        ? value as Record<string, unknown> : undefined;
}

/** Reads a bounded string. */
export function stringValue(value: unknown): string | undefined {
    return typeof value === "string" && value.length <= MAX_STRING_LENGTH ? value : undefined;
}

/** Reads a signed 32-bit integer. */
export function intValue(value: unknown): number | undefined {
    return typeof value === "number" && Number.isInteger(value) && value >= -2147483648 && value <= 2147483647
        ? value : undefined;
}

/** Reads an unsigned 32-bit integer. */
function uintValue(value: unknown): number | undefined {
    return typeof value === "number" && Number.isInteger(value) && value >= 0 && value <= 4294967295
        ? value : undefined;
}

/** Reads a boolean without coercion. */
export function boolValue(value: unknown): boolean | undefined {
    return typeof value === "boolean" ? value : undefined;
}

/** Describes the valid fields of a closed protocol object. */
type Readers = Readonly<Record<string, (value: unknown) => unknown>>;

/** Reads the declared fields and omits absent or malformed values. */
function fields<T extends Readers>(object: Record<string, unknown>, readers: T): {
    readonly [K in keyof T]?: Exclude<ReturnType<T[K]>, undefined>;
} {
    const result: Record<string, unknown> = {};
    for (const [key, reader] of Object.entries(readers)) {
        const value = reader(object[key]);
        if (value !== undefined) result[key] = value;
    }
    return result as { readonly [K in keyof T]?: Exclude<ReturnType<T[K]>, undefined> };
}

/** Tests a single telemetry stream advertised in hello.caps. */
export function hasTelemetry(caps: Caps | undefined, stream: "sats" | "pos"): boolean {
    const tele = caps?.tele;
    return Array.isArray(tele) && tele.includes(stream);
}

/** Decodes a complete packed satellite snapshot atomically. */
function readSats(object: Record<string, unknown>): Sats | undefined {
    const { n, d, age_ms } = object;
    const count = uintValue(n);
    const age = uintValue(age_ms);
    if (count === undefined || count > 63 || typeof d !== "string" || d.length !== count * 12 ||
        /[^0-9a-f]/.test(d) || ((count > 0 || age_ms !== undefined) && (age === undefined || age > 2147483647))) {
        return undefined;
    }
    const rows: Satellite[] = [];
    const bytes = d.match(/../g)?.map((pair) => parseInt(pair, 16)) ?? [];
    for (let offset = 0; offset < bytes.length; offset += 6) {
        const flags = bytes[offset]!;
        const prn = bytes[offset + 1]!;
        const elevByte = bytes[offset + 2]!;
        const elevation = elevByte < 128 ? elevByte : elevByte - 256;
        const azimuth = bytes[offset + 3]! * 256 + bytes[offset + 4]!;
        const cn0 = bytes[offset + 5]!;
        const system = flags & 15;
        if (system > 7 || (flags & 112) !== 0 || elevation < -90 || elevation > 90 || azimuth > 359) return undefined;
        rows.push({ system, prn, elevation, azimuth, cn0, used: (flags & 128) !== 0 });
    }
    return { t: "sats", rows, ...(age !== undefined && { age_ms: age }) };
}

/** Preserves the wire precision of a bounded decimal-degree coordinate. */
function coordinate(value: unknown, limit: number): string | undefined {
    return typeof value === "string" && value.trim() === value && /^-?\d{1,3}\.\d{9}$/.test(value) &&
        Math.abs(Number(value)) <= limit
        ? value : undefined;
}

/** Narrows an unsigned integer to the field range and excludes unknown sentinels. */
function bounded(value: unknown, max: number): number | undefined {
    const number = uintValue(value);
    return number !== undefined && number <= max ? number : undefined;
}

const POSITION_FIELDS = {
    age_ms: uintValue,
    lat: (value: unknown) => coordinate(value, 90),
    lon: (value: unknown) => coordinate(value, 180),
    alt_mm: intValue, geoid_mm: intValue,
    sats: (value: unknown) => bounded(value, 255),
    hdop: u16Known, pdop: u16Known, vdop: u16Known, diff_age_ds: u16Known, station: u16Known,
    hacc_mm: (value: unknown) => bounded(value, 4294967294),
    speed_mmps: uintValue,
    course_cdeg: (value: unknown) => bounded(value, 35999),
    utc: (value: unknown) => typeof value === "string" && value.length === 12 &&
        /^(?:[01]\d|2[0-3]):[0-5]\d:[0-5]\d\.\d{3}$/.test(value)
        ? value : undefined,
};

function u16Known(value: unknown): number | undefined {
    return bounded(value, 65534);
}

/** Treats an invalid supplied position field as a malformed snapshot. */
function readPos(object: Record<string, unknown>): Pos | undefined {
    const fix = FIX_TYPES.find((type) => type === object.fix);
    if (!fix) return undefined;
    const pos: Record<string, string | number> = {};
    for (const [key, read] of Object.entries(POSITION_FIELDS)) {
        if (object[key] === undefined) continue;
        const value = read(object[key]);
        if (value === undefined) return undefined;
        pos[key] = value;
    }
    if (fix === "none" && ["lat", "lon", "alt_mm", "geoid_mm", "hacc_mm", "speed_mmps", "course_cdeg"]
        .some((key) => pos[key] !== undefined)) return undefined;
    return { t: "pos", fix, ...pos };
}

/** Decodes a single payload and reports invalid frames and bounded truncations. */
export function decodeFrame(raw: unknown): DecodedFrame {
    let truncated = 0;
    /** Bounds a protocol array before visiting its entries. */
    function limit(value: unknown, max: number): unknown[] | undefined {
        if (!Array.isArray(value)) return undefined;
        if (value.length > max) truncated++;
        return value.slice(0, max);
    }

    /** Bounds an object with dynamic protocol keys and validates each entry. */
    function map<T>(
        object: Record<string, unknown>, max: number, read: (value: unknown, key: string) => T | undefined,
    ): Record<string, T> {
        const keys = Object.keys(object);
        if (keys.length > max) truncated++;
        const result: Record<string, T> = Object.create(null) as Record<string, T>;
        for (const key of keys.slice(0, max)) {
            if (key.length > MAX_STRING_LENGTH) continue;
            const value = read(object[key], key);
            if (value !== undefined) result[key] = value;
        }
        return result;
    }

    /** Reads an array of strings, skipping malformed entries. */
    function strings(value: unknown, max: number): string[] | undefined {
        return limit(value, max)?.map(stringValue).filter((entry) => entry !== undefined);
    }

    /** Reads integer tuples atomically because their positions carry meaning. */
    function tuple(value: unknown, size: number): number[] | undefined {
        if (!Array.isArray(value) || value.length !== size) return undefined;
        const values = value.map(intValue);
        return values.every((entry) => entry !== undefined) ? values : undefined;
    }

    /** Reads a single advertised capability domain. */
    function domain(value: unknown): CapDomain | undefined {
        const flag = boolValue(value);
        if (flag !== undefined) return flag;
        const list = limit(value, MAX_PERIODS);
        if (list) return list.map((entry) => intValue(entry) ?? stringValue(entry)).filter((entry) => entry !== undefined);
        const object = objectValue(value);
        if (!object) return undefined;
        const maxLen = intValue(object.maxLen);
        const min = intValue(object.min);
        const max = intValue(object.max);
        if (maxLen !== undefined && maxLen >= 0) return { maxLen };
        return min !== undefined && max !== undefined && min <= max ? { min, max } : undefined;
    }

    /** Reads an entire capability bucket. */
    function caps(value: unknown): Caps | undefined {
        const object = objectValue(value);
        return object && map(object, 64, domain);
    }

    /** Reads the confirmed wire type of a known setting and strips password contents. */
    function setting(value: unknown, key: string): SettingValue | undefined {
        const spec = settingFor(key);
        if (!spec) return undefined;
        if (spec.clearBy === "ack") {
            const set = boolValue(objectValue(value)?.set);
            return set === undefined ? undefined : { set };
        }
        switch (spec.domain.kind) {
            case "boolean": {
                const number = intValue(value);
                return boolValue(value) ?? (number === 0 || number === 1 ? number : undefined);
            }
            case "period":
            case "integer": return intValue(value);
            case "text": return stringValue(value);
            case "enum": return typeof spec.domain.values[0] === "number" ? intValue(value) : stringValue(value);
        }
    }

    /** Normalizes the legacy GGA group into the settings namespace. */
    function config(object: Record<string, unknown>): Values {
        const result = map(object, 128, setting);
        const gate = objectValue(object.gga_gate);
        for (const key of ["enabled", "min_sats"]) {
            const name = "gnss.gga_gate." + key;
            const value = setting(gate?.[key], name);
            if (result[name] === undefined && value !== undefined) result[name] = value;
        }
        return result;
    }

    /** Reads only known status groups and preserves valid empty groups. */
    function status(object: Record<string, unknown>): StatusGroups {
        const dev = objectValue(object.dev);
        const gnss = objectValue(object.gnss);
        const bt = objectValue(object.bt);
        const cellular = objectValue(object.cellular);
        const corr = objectValue(object.corr);
        const mqtt = objectValue(object.mqtt);
        return {
            ...(dev && { dev: fields(dev, {
                uptime_s: intValue, heap_free: intValue, heap_min: intValue, heap_largest: intValue,
                heap_int_free: intValue, heap_int_min: intValue, reset: stringValue,
            }) }),
            ...(gnss && { gnss: fields(gnss, {
                state: stringValue, model: stringValue, fw: stringValue, fix: stringValue,
                sats: intValue, hacc_mm: intValue, hz: intValue,
            }) }),
            ...(bt && { bt: fields(bt, { whitelist: (value) => strings(value, 4) }) }),
            ...(cellular && { cellular: fields(cellular, {
                phase: stringValue, sim: stringValue, csq: intValue, ip: stringValue,
                ntrip: stringValue, enable_pending: boolValue,
            }) }),
            ...(corr && { corr: fields(corr, {
                mode: stringValue, active: stringValue, link: stringValue, age_ms: uintValue,
                drop: uintValue,
                rx: (value) => {
                    const rx = objectValue(value);
                    return rx && fields(rx, { ntrip: uintValue, phone: uintValue });
                },
            }) }),
            ...(mqtt && { mqtt: fields(mqtt, {
                state: stringValue, err: intValue, pub_ok: uintValue, pub_fail: uintValue, rx: uintValue,
                warn: (value) => bounded(value, 2),
            }) }),
        };
    }

    /** Reads a catalog while preserving the relation between periods and mask bits. */
    function catalog(object: Record<string, unknown>): Catalog | undefined {
        const rows = objectValue(object.rows);
        const periods = limit(object.periods, MAX_PERIODS)?.map(intValue);
        if (!rows || !periods?.every((entry) => entry !== undefined)) return undefined;
        return {
            rows: map(rows, 64, (value, key) => {
                if (!/^[A-Za-z0-9_]+$/.test(key)) return undefined;
                const row = tuple(value, 4);
                return row as CatalogRow | undefined;
            }),
            periods,
            ...fields(object, { model: stringValue, ignored: intValue }),
        };
    }

    /** Reads counters from a bounded diagnostic object. */
    function counts(value: unknown): Counts | undefined {
        const object = objectValue(value);
        return object && map(object, 16, intValue);
    }

    /** Dispatches a validated root object to its frame reader. */
    function frame(object: Record<string, unknown>): Frame | undefined {
        const t = object.t;
        switch (t) {
            case "hello":
                if (object.proto !== 1) return undefined;
                return { t, proto: 1, ...fields(object, {
                    board: stringValue, fw: stringValue, bt_name: stringValue, console: stringValue,
                    factory: boolValue, caps,
                }) };
            case "caps": {
                const value = caps(object.caps);
                return value && { t, cellular: object.cellular === true, caps: value };
            }
            case "config": return { t, values: config(object) };
            case "status": return { t, groups: status(object) };
            case "bye": return { t, ...fields(object, { reason: stringValue }) };
            case "sats": return readSats(object);
            case "pos": return readPos(object);
            case "ack":
            case "diag":
            case "diag.tasks": {
                const id = intValue(object.id);
                if (id === undefined || id < 1 || id > MAX_REQUEST_ID) return undefined;
                if (t === "ack") {
                    const ok = boolValue(object.ok);
                    if (ok === undefined) return undefined;
                    return { t, id, ok, ...fields(object, {
                        err: stringValue, mounts: (value) => strings(value, 15),
                    }), ...(ok && { catalog: catalog(object) }) };
                }
                if (t === "diag.tasks") {
                    const tasks = objectValue(object.tasks);
                    return { t, id, ...fields(object, { task_count: intValue }),
                        ...(tasks && { tasks: map(tasks, 64, counts) }) };
                }
                const arena = objectValue(object.arena);
                return { t, id, ...fields(object, {
                    heap_8bit: counts, heap_internal: counts, truncated: boolValue,
                }), ...(arena && { arena: map(arena, 64, (value) => intValue(value) ?? counts(value)) }) };
            }
            default: return undefined;
        }
    }

    if (typeof raw !== "string" || raw.length > MAX_FRAME_BYTES || utf8Bytes(raw) > MAX_FRAME_BYTES) {
        return { dropped: 1, truncated };
    }
    let parsed: unknown;
    try { parsed = JSON.parse(raw); } catch { return { dropped: 1, truncated }; }
    const object = objectValue(parsed);
    if (!object || typeof object.t !== "string") return { dropped: 1, truncated };
    // 未知帧留给未来协议扩展，诊断统计只记录无效的已知帧。
    const known = ["hello", "caps", "config", "status", "bye", "ack", "diag", "diag.tasks", "sats", "pos"];
    const decoded = frame(object);
    return { frame: decoded, dropped: !decoded && known.includes(object.t) ? 1 : 0, truncated };
}
