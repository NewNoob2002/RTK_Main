// WebSocket v1 边界。仅向核心层暴露经校验的字段。
import { settingFor, type SettingValue } from "../schema/settings";

export const MAX_FRAME_BYTES = 1024;
export const MAX_REQUEST_ID = 65535;
const MAX_STRING_LENGTH = 128;
const MAX_PERIODS = 24;
const MAX_MOUNTPOINTS = 32;
const MOUNTPOINT_BYTES = 16;

export type Values = Readonly<Record<string, SettingValue>>;
export type CapDomain =
    | readonly (number | string)[]
    | Readonly<{ min: number; max: number }>
    | Readonly<{ max: number; min?: never }>
    | Readonly<{ maxLen: number }>
    | Readonly<{ slots: number; max_points: number; types: number; sounds: number }>
    | boolean;
export type Caps = Readonly<Record<string, CapDomain>>;

export type Request =
    | { readonly t: "set"; readonly key: string; readonly value: string }
    | { readonly t: "cmd"; readonly name: string; readonly args?: Readonly<Record<string, number | string>> }
    | { readonly t: "unlock"; readonly token: string };

export interface Hello {
    readonly t: "hello";
    readonly proto: 1;
    readonly board?: string;
    readonly fw?: string;
    readonly bt_name?: string;
    readonly console?: string;
    readonly factory?: boolean;
    /** Why the receiver started in first configuration; absent on a normal start. */
    readonly setup?: string;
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
    readonly fence?: Readonly<Partial<Record<"set_ver" | "profile_rev" | "alarm" | "slot", number>>>;
    readonly mqtt?: {
        readonly state?: string;
        readonly err?: number;
        readonly pub_ok?: number;
        readonly pub_fail?: number;
        readonly rx?: number;
        readonly warn?: number;
    };
    readonly hw?: Readonly<Partial<Record<"pn" | "cellular" | "oled" | "radio" | "tilt", string>>> &
        { readonly flags?: number; readonly faults?: readonly string[] };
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

export const PIN_STATES = ["none", "pending", "active", "disabled", "invalid"] as const;
export type PinState = typeof PIN_STATES[number];
export interface PinItem {
    readonly f: number;
    readonly d: number;
    readonly v?: number;
}
export interface FactoryPinsReply {
    readonly t: "factory.pins";
    readonly id: number;
    readonly state: PinState;
    readonly applied: boolean;
    readonly items: readonly PinItem[];
}

type Counts = Readonly<Record<string, number>>;
export type Reply =
    | { readonly t: "ack"; readonly id: number; readonly ok: boolean; readonly err?: string;
        readonly f?: number; readonly gpio?: number;
        readonly mounts?: readonly string[]; readonly catalog?: Catalog;
        readonly ver?: number; readonly set_ver?: number; readonly rev?: number; readonly ts_src?: string }
    | { readonly t: "diag"; readonly id: number; readonly heap_8bit?: Counts; readonly heap_internal?: Counts;
        readonly arena?: Readonly<Record<string, number | Counts>>; readonly truncated?: boolean }
    | FenceReply
    | FactoryPinsReply
    | { readonly t: "diag.tasks"; readonly id: number; readonly task_count?: number;
        readonly tasks?: Readonly<Record<string, Counts>> };
/** 围栏槽位摘要；空槽只有 slot/ver/n/src。 */
export interface FenceItem {
    readonly slot: number; readonly ver: number; readonly n: number; readonly src: string;
    readonly name?: string; readonly en?: number; readonly led?: number; readonly beep?: number;
    readonly motor?: number; readonly warn?: number; readonly type?: number;
}
export type FenceLogRow = readonly [t: number, tsSrc: string, src: string, op: string,
    slot: number, ver: number, code: number];
export type AlarmRow = readonly [mode: number, sound: number, blinkMs: number, motor: number];
export type FenceReply =
    | { readonly t: "fence.list"; readonly id: number; readonly set_ver: number; readonly page: number;
        readonly pages: number; readonly items: readonly FenceItem[] }
    | { readonly t: "fence.get"; readonly id: number; readonly slot: number; readonly ver: number;
        readonly page: number; readonly pages: number; readonly pts: readonly (readonly [number, number])[] }
    | { readonly t: "fence.log"; readonly id: number; readonly items: readonly FenceLogRow[] }
    | { readonly t: "alarm.profile"; readonly id: number; readonly rev: number; readonly items: readonly AlarmRow[] };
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

    const BASE64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    /** Decodes standard Base64 without DOM globals so core stays platform-independent. */
    function decodeBase64(text: string): string | undefined {
        if (text.length % 4 !== 0) return undefined;
        let out = "";
        for (let i = 0; i < text.length; i += 4) {
            const a = BASE64.indexOf(text[i]!);
            const b = BASE64.indexOf(text[i + 1]!);
            const cPad = text[i + 2] === "=";
            const dPad = text[i + 3] === "=";
            const c = cPad ? 0 : BASE64.indexOf(text[i + 2]!);
            const d = dPad ? 0 : BASE64.indexOf(text[i + 3]!);
            if (a < 0 || b < 0 || c < 0 || d < 0 || (cPad && !dPad) || ((cPad || dPad) && i + 4 !== text.length)) {
                return undefined;
            }
            const value = (a << 18) | (b << 12) | (c << 6) | d;
            out += String.fromCharCode((value >> 16) & 0xff);
            if (!cPad) out += String.fromCharCode((value >> 8) & 0xff);
            if (!dPad) out += String.fromCharCode(value & 0xff);
        }
        return out;
    }

    /** Reads the fixed-width source table used when escaped JSON exceeds the frame budget. */
    function packedMounts(value: unknown): string[] | undefined {
        const maxBytes = MAX_MOUNTPOINTS * MOUNTPOINT_BYTES;
        if (typeof value !== "string" || value.length > 4 * Math.ceil(maxBytes / 3)) return undefined;
        const bytes = decodeBase64(value);
        if (bytes === undefined || bytes.length > maxBytes || bytes.length % MOUNTPOINT_BYTES !== 0) return undefined;
        const result: string[] = [];
        for (let from = 0; from < bytes.length; from += MOUNTPOINT_BYTES) {
            const name = bytes.slice(from, from + MOUNTPOINT_BYTES).split("\0", 1)[0]!;
            if (/^[!-~]+$/.test(name)) result.push(name);
        }
        return result;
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
        const fence = [object.slots, object.max_points, object.types, object.sounds].map(intValue);
        if (fence.every((entry) => entry !== undefined)) {
            const [slots, max_points, types, sounds] = fence as number[];
            return { slots: slots!, max_points: max_points!, types: types!, sounds: sounds! };
        }
        const maxLen = intValue(object.maxLen);
        const min = intValue(object.min);
        const max = intValue(object.max);
        if (maxLen !== undefined && maxLen >= 0) return { maxLen };
        if (min !== undefined && max !== undefined && min <= max) return { min, max };
        return min === undefined && max !== undefined && max >= 0 ? { max } : undefined;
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
        const fence = objectValue(object.fence);
        const hw = objectValue(object.hw);
        return {
            ...(hw && { hw: fields(hw, {
                pn: stringValue,
                flags: (value) => bounded(value, 255),
                cellular: stringValue, oled: stringValue, radio: stringValue, tilt: stringValue,
                faults: (value) => strings(value, 32),
            }) }),
            ...(fence && { fence: fields(fence, {
                set_ver: uintValue, profile_rev: uintValue, alarm: (value) => bounded(value, 2),
                slot: (value) => { const n = intValue(value); return n !== undefined && n >= -1 && n <= 9 ? n : undefined; },
            }) }),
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
                if (!/^[A-Za-z0-9_-]+$/.test(key) || /\s/.test(key)) return undefined;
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

    /** 围栏回复必须整体合法，否则整帧丢弃以免界面显示半截数据。 */
    function fenceReply(t: FenceReply["t"], id: number, object: Record<string, unknown>): FenceReply | undefined {
        const page = uintValue(object.page);
        const pages = uintValue(object.pages);
        if (t === "fence.log") {
            const items = limit(object.items, 16)?.map((row) => {
                if (!Array.isArray(row) || row.length !== 7 || typeof row[1] !== "string" || typeof row[2] !== "string" ||
                    typeof row[3] !== "string") return undefined;
                const nums = [row[0], row[4], row[5], row[6]].map(uintValue);
                return nums.every((n) => n !== undefined)
                    ? [nums[0]!, row[1], row[2], row[3], nums[1]!, nums[2]!, nums[3]!] as const : undefined;
            });
            return items?.every((row) => row !== undefined) ? { t, id, items: items as FenceLogRow[] } : undefined;
        }
        if (t === "alarm.profile") {
            const rev = uintValue(object.rev);
            const items = limit(object.items, 16)?.map((row) => tuple(row, 4));
            return rev !== undefined && items?.every((row) => row !== undefined)
                ? { t, id, rev, items: items as unknown as AlarmRow[] } : undefined;
        }
        if (page === undefined || pages === undefined || pages < 1 || page >= pages) return undefined;
        if (t === "fence.get") {
            const slot = uintValue(object.slot);
            const ver = uintValue(object.ver);
            const pts = limit(object.pts, 16)?.map((row) => tuple(row, 2));
            return slot !== undefined && ver !== undefined && pts?.every((row) => row !== undefined)
                ? { t, id, slot, ver, page, pages, pts: pts as unknown as [number, number][] } : undefined;
        }
        const setVer = uintValue(object.set_ver);
        const rows = limit(object.items, 5)?.map((row) => {
            const item = objectValue(row);
            if (!item) return undefined;
            const read = fields(item, {
                slot: uintValue, ver: uintValue, n: uintValue, src: stringValue, name: stringValue, en: uintValue,
                led: uintValue, beep: uintValue, motor: uintValue, warn: uintValue, type: uintValue,
            });
            return read.slot !== undefined && read.ver !== undefined && read.n !== undefined && read.src !== undefined
                ? read as FenceItem : undefined;
        });
        return setVer !== undefined && rows?.every((row) => row !== undefined)
            ? { t, id, set_ver: setVer, page, pages, items: rows as FenceItem[] } : undefined;
    }

    /** 引脚覆盖快照必须整体合法，任一条目非法则整帧丢弃。 */
    function factoryPinsReply(id: number, object: Record<string, unknown>): FactoryPinsReply | undefined {
        const state = PIN_STATES.find((item) => item === object.state);
        const applied = boolValue(object.applied);
        const rawItems = limit(object.items, 32);
        if (!state || applied === undefined || !rawItems) return undefined;
        const seen = new Set<number>();
        const items: PinItem[] = [];
        for (const entry of rawItems) {
            const item = objectValue(entry);
            if (!item) return undefined;
            const f = uintValue(item.f);
            const d = intValue(item.d);
            if (f === undefined || f < 1 || seen.has(f) || d === undefined || d < -1 || d > 39) return undefined;
            seen.add(f);
            if (item.v === undefined) {
                items.push({ f, d });
            } else {
                const v = uintValue(item.v);
                if (v === undefined || v > 39) return undefined;
                items.push({ f, d, v });
            }
        }
        return { t: "factory.pins", id, state, applied, items };
    }

    /** Dispatches a validated root object to its frame reader. */
    function frame(object: Record<string, unknown>): Frame | undefined {
        const t = object.t;
        switch (t) {
            case "hello":
                if (object.proto !== 1) return undefined;
                return { t, proto: 1, ...fields(object, {
                    board: stringValue, fw: stringValue, bt_name: stringValue, console: stringValue,
                    factory: boolValue, setup: stringValue, caps,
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
            case "diag.tasks":
            case "fence.list":
            case "fence.get":
            case "fence.log":
            case "alarm.profile":
            case "factory.pins": {
                const id = intValue(object.id);
                if (id === undefined || id < 1 || id > MAX_REQUEST_ID) return undefined;
                if (t === "factory.pins") return factoryPinsReply(id, object);
                if (t === "fence.list" || t === "fence.get" || t === "fence.log" || t === "alarm.profile") {
                    return fenceReply(t, id, object);
                }
                if (t === "ack") {
                    const ok = boolValue(object.ok);
                    if (ok === undefined) return undefined;
                    const mounts = strings(object.mounts, MAX_MOUNTPOINTS) ?? packedMounts(object.mounts_b64);
                    return { t, id, ok, ...(mounts && { mounts }), ...fields(object, {
                        err: stringValue,
                        f: uintValue, gpio: intValue,
                        ver: uintValue, set_ver: uintValue, rev: uintValue, ts_src: stringValue,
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
    const known = ["hello", "caps", "config", "status", "bye", "ack", "diag", "diag.tasks", "sats", "pos",
        "fence.list", "fence.get", "fence.log", "alarm.profile", "factory.pins"];
    const decoded = frame(object);
    return { frame: decoded, dropped: !decoded && known.includes(object.t) ? 1 : 0, truncated };
}
