// P4b 领域服务：复用核心批次、共享表单保存锁、NTRIP 共享源表槽位与值解码。
import { hasCap } from "../core/caps";
import type { Caps, Catalog, Reply, Request } from "../core/protocol";
import type { RequestQueue, RequestResult } from "../core/request-queue";
import type { Store } from "../core/store";
import { SETTINGS, validSettingValue, type SettingValue } from "../schema/settings";
import { filterPreset, restoreOutputDefaults } from "./output-presets";

export interface SerialBatchItem { readonly key?: string; readonly label: string; readonly request: Request; }
export interface SerialBatchOutcome { readonly item: SerialBatchItem; readonly result: RequestResult; }
export interface SerialBatchReport {
    readonly applied: readonly SerialBatchOutcome[];
    readonly failedOrUnknown: readonly SerialBatchOutcome[];
    readonly notExecuted: readonly SerialBatchItem[];
    readonly hasUnknown: boolean;
}
export interface OutputPreset { readonly id: "rover" | "high" | "base" | "minimal"; readonly desiredMs: Readonly<Record<string, number>>; }

export const OUTPUT_PRESETS: readonly OutputPreset[] = [
    { id: "rover", desiredMs: { GGA: 1000, RMC: 1000, GSA: 1000, GSV: 1000, GST: 1000 } },
    { id: "high", desiredMs: { GGA: 200, RMC: 200, GST: 200, GSA: 1000, GSV: 1000 } },
    { id: "base", desiredMs: { RTCM1005: 1000, RTCM1033: 10000, RTCM1074: 1000, RTCM1084: 1000, RTCM1094: 1000, RTCM1124: 1000 } },
    { id: "minimal", desiredMs: { GGA: 1000, RMC: 1000, GSA: 0, GSV: 0, GST: 0, GLL: 0, VTG: 0, ZDA: 0 } },
];

/** Executes requests via RequestQueue.batch to inherit session generation protection. */
export async function runSerialBatch(
    requests: RequestQueue, items: readonly SerialBatchItem[],
    onProgress?: (done: number, total: number, current: SerialBatchItem) => void,
    onApplied?: (item: SerialBatchItem) => void,
): Promise<SerialBatchReport> {
    const res = await requests.batch(items.map((x) => x.request), {
        onStep: (i) => onProgress?.(i, items.length, items[i]!),
        onApplied: (i) => onApplied?.(items[i]!),
    });
    const applied = res.applied.map((e, i) => ({ item: items[i]!, result: e.result }));
    const failedOrUnknown = res.failedOrUnknown.map((e, i) => ({ item: items[applied.length + i]!, result: e.result }));
    const notExecuted = items.slice(applied.length + failedOrUnknown.length);
    const hasUnknown = failedOrUnknown.some((e) => e.result.kind === "unknown");
    return { applied, failedOrUnknown, notExecuted, hasUnknown };
}

/** Moves an enabling switch to the end so dependent parameters persist first. */
export function orderEnableLast(items: readonly SerialBatchItem[], key: string): SerialBatchItem[] {
    const out = items.slice();
    const i = out.findIndex((x) => x.request.t === "set" && x.request.key === key && x.request.value === "1");
    if (i >= 0) out.push(out.splice(i, 1)[0]!);
    return out;
}

/** Converts output set requests into labeled batch items. */
const outItems = (reqs: readonly Request[]): SerialBatchItem[] =>
    reqs.map((request) => ({ key: request.t === "set" ? request.key : undefined, label: request.t === "set" ? request.key.slice(9).toUpperCase() : "", request }));

/** Plans a preset against the live catalog and returns skipped messages. */
export function planPreset(catalog: Catalog, desiredMs: Readonly<Record<string, number>>) {
    const { requests, skipped } = filterPreset(catalog, desiredMs);
    return { items: outItems(requests), skipped };
}

/** Plans default restoration strictly for overridden catalog entries. */
export const planRestoreDefaults = (catalog: Catalog): readonly SerialBatchItem[] => outItems(restoreOutputDefaults(catalog));

/** Serializes a batch plan so confirm dialogs can detect catalog drift before executing. */
export const planSignature = (items: readonly SerialBatchItem[], skipped: readonly string[]): string =>
    items.map((x) => (x.request.t === "set" ? x.request.key + "=" + x.request.value : "")).join(",") + "|" + skipped.join(",");

/** Discards a draft only when its current value still equals the submitted value. */
export function discardMatchingDraft(store: Store, key: string, expectedValue: string): void {
    const cur = store.get("drafts")[key];
    if (cur && !cur.invalidated && cur.value === expectedValue) store.discardDraft(key);
}

interface FormSaveHub {
    readonly counts: Map<string, number>;
    readonly listeners: Set<() => void>;
}
const formHubs = new WeakMap<Store, FormSaveHub>();

/** Returns the shared per-store form save hub. */
function formHub(store: Store): FormSaveHub {
    let hub = formHubs.get(store);
    if (!hub) {
        hub = { counts: new Map(), listeners: new Set() };
        formHubs.set(store, hub);
    }
    return hub;
}

/** Marks a group of keys as actively saving across page remounts and returns a release handle. */
export function beginFormSave(store: Store, keys: readonly string[]): () => void {
    const hub = formHub(store);
    for (const k of keys) hub.counts.set(k, (hub.counts.get(k) ?? 0) + 1);
    hub.listeners.forEach((fn) => fn());
    let released = false;
    return () => {
        if (released) return;
        released = true;
        for (const k of keys) {
            const n = (hub.counts.get(k) ?? 1) - 1;
            if (n <= 0) hub.counts.delete(k);
            else hub.counts.set(k, n);
        }
        hub.listeners.forEach((fn) => fn());
    };
}

/** Checks whether any of the specified keys is currently being saved. */
export function isFormSaving(store: Store, keys: readonly string[]): boolean {
    const hub = formHubs.get(store);
    return Boolean(hub && keys.some((k) => (hub.counts.get(k) ?? 0) > 0));
}

/** Subscribes to shared form-save state transitions; caller must dispose on unmount. */
export function subscribeFormSave(store: Store, listener: () => void): () => void {
    const hub = formHub(store);
    hub.listeners.add(listener);
    return () => { hub.listeners.delete(listener); };
}

/** Decodes a confirmed boolean value. */
export const configBool = (v: SettingValue | undefined): boolean | undefined =>
    v === true || v === 1 || v === "1" ? true : v === false || v === 0 || v === "0" ? false : undefined;

/** Decodes a confirmed integer value. */
export const configInt = (v: SettingValue | undefined): number | undefined =>
    typeof v === "number" && Number.isInteger(v) ? v : typeof v === "string" && /^-?(0|[1-9][0-9]*)$/.test(v) ? Number(v) : undefined;

/** Decodes a displayable scalar string, omitting write-only secret markers. */
export const configString = (v: SettingValue | undefined): string | undefined =>
    v === undefined || typeof v === "object" ? undefined : typeof v === "boolean" ? (v ? "1" : "0") : String(v);

/** Checks whether a write-only secret is marked as set by the device. */
export const isSecretSet = (v: SettingValue | undefined): boolean => typeof v === "object" && v !== null && v.set === true;

/** Resolves integer bounds from live capabilities with a schema fallback. */
export function capRange(caps: Caps, key: string, min: number, max: number) {
    const d = hasCap(caps, key) ? caps[key] : undefined;
    return d && typeof d === "object" && !Array.isArray(d) && "min" in d && d.min !== undefined
        ? { min: d.min, max: d.max } : { min, max };
}

/** Resolves allowed option strings from live capabilities. */
export function capOptions(caps: Caps, key: string): readonly string[] {
    const d = hasCap(caps, key) ? caps[key] : undefined;
    if (Array.isArray(d)) return d.map(String);
    if (d && typeof d === "object" && "min" in d && d.min !== undefined) {
        const list: string[] = [];
        for (let v = d.min; v <= d.max && list.length < 32; v++) list.push(String(v));
        return list;
    }
    return [];
}

/** Formats raw user input into uppercase colon-separated MAC octets. */
export const formatMacInput = (raw: string): string =>
    raw.toUpperCase().replace(/[^0-9A-F]/g, "").slice(0, 12).replace(/(..)(?=.)/g, "$1:");

/** Validates a Bluetooth MAC against the canonical schema. */
export const isValidMac = (mac: string): boolean => validSettingValue(SETTINGS["bt.wl.add"], mac);

/** Formats cellular CSQ (0-31); 99 and invalid values display as unavailable. */
export const formatCsq = (csq: number | undefined): string =>
    typeof csq === "number" && Number.isInteger(csq) && csq >= 0 && csq <= 31 ? String(csq) : "--";

export type DiagReply = Extract<Reply, { readonly t: "diag" }>;
export type DiagTasksReply = Extract<Reply, { readonly t: "diag.tasks" }>;

/** Queries a typed diagnostic command and narrows its wire reply. */
export async function queryDiagnostic<T extends "diag" | "diag.tasks">(requests: RequestQueue, name: T): Promise<
    | { readonly kind: "ok"; readonly reply: Extract<Reply, { readonly t: T }> }
    | { readonly kind: "error" | "rejected"; readonly err: string }
    | { readonly kind: "unknown" | "cancelled" }
> {
    const r = await requests.request({ t: "cmd", name });
    if (r.kind !== "ok") return r;
    return r.reply.t === name ? { kind: "ok", reply: r.reply as Extract<Reply, { readonly t: T }> } : { kind: "error", err: "bad_json" };
}

export type SharedTableState =
    | { readonly kind: "idle" | "stale" | "loading" | "empty" | "timeout" | "disconnected" }
    | { readonly kind: "success"; readonly mounts: readonly string[] }
    | { readonly kind: "error"; readonly err: string };

/** Checks whether NTRIP caster host or port currently has an unsaved draft. */
export function casterDirty(store: Store): boolean {
    const d = store.get("drafts");
    return Boolean((d["ntrip.host"] && !d["ntrip.host"]!.invalidated) || (d["ntrip.port"] && !d["ntrip.port"]!.invalidated));
}

/** Computes the effective NTRIP caster host:port signature from drafts and confirmed config. */
export function casterSignature(store: Store): string {
    const d = store.get("drafts");
    const cfg = store.get("config");
    const host = (d["ntrip.host"] && !d["ntrip.host"]!.invalidated ? d["ntrip.host"]!.value : configString(cfg["ntrip.host"])) ?? "";
    const port = (d["ntrip.port"] && !d["ntrip.port"]!.invalidated ? d["ntrip.port"]!.value : configString(cfg["ntrip.port"])) ?? "";
    return host + ":" + port;
}

export interface TableController {
    readonly state: SharedTableState;
    readonly loading: boolean;
    subscribe(listener: () => void): () => void;
    sync(store: Store): void;
    fetch(store: Store, requests: RequestQueue): Promise<SharedTableState>;
}

const tableControllers = new WeakMap<Store, TableController>();

/** Returns the shared per-store NTRIP source-table controller surviving page navigation. */
export function getTableController(store: Store): TableController {
    let ctrl = tableControllers.get(store);
    if (ctrl) return ctrl;

    let state: SharedTableState = { kind: "idle" };
    let fetchedCaster: string | undefined;
    let fetching = false;
    const listeners = new Set<() => void>();
    const emit = () => { listeners.forEach((fn) => fn()); };

    /** Synchronizes cached mounts with current caster host/port without confusing disconnects for caster edits. */
    function sync(s: Store): void {
        const sig = casterSignature(s);
        const storeTable = s.get("table");
        if (fetching) return;
        if (state.kind === "success" || state.kind === "empty") {
            if (fetchedCaster !== undefined && sig !== fetchedCaster) {
                state = { kind: "stale" };
            } else if (storeTable && state.kind === "success" && storeTable !== state.mounts) {
                state = storeTable.length ? { kind: "success", mounts: storeTable } : { kind: "empty" };
            }
            return;
        }
        if (state.kind === "idle" && storeTable) {
            fetchedCaster = sig;
            state = storeTable.length ? { kind: "success", mounts: storeTable } : { kind: "empty" };
        }
    }

    /** Executes cmd ntrip.table on its dedicated 33 s slot and updates shared state. */
    async function fetch(s: Store, requests: RequestQueue): Promise<SharedTableState> {
        if (fetching) return state;
        const startCaster = casterSignature(s);
        fetching = true;
        state = { kind: "loading" };
        emit();
        const res = await requests.request({ t: "cmd", name: "ntrip.table" });
        fetching = false;
        const endCaster = casterSignature(s);
        if (res.kind === "ok" && res.reply.t === "ack") {
            if (endCaster !== startCaster) {
                state = { kind: "stale" };
            } else {
                fetchedCaster = startCaster;
                const mounts = res.reply.mounts ?? [];
                state = mounts.length ? { kind: "success", mounts } : { kind: "empty" };
            }
        } else if (res.kind === "unknown") {
            // 断线与本地 33 s 无回包区分展示，不误报 caster 变化。
            if (s.get("conn").state !== "online") state = { kind: "disconnected" };
            else if (endCaster !== startCaster) state = { kind: "stale" };
            else state = { kind: "timeout" };
        } else if (res.kind === "error" || res.kind === "rejected") {
            state = { kind: "error", err: res.err };
        } else {
            state = { kind: "idle" };
        }
        emit();
        return state;
    }

    ctrl = {
        get state() { return state; },
        get loading() { return fetching; },
        subscribe(listener) {
            listeners.add(listener);
            return () => { listeners.delete(listener); };
        },
        sync,
        fetch,
    };
    tableControllers.set(store, ctrl);
    return ctrl;
}
