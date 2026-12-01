// P4b 领域服务：串行批量、值解码、目录修订拉取与诊断查询。
import { hasCap } from "../core/caps";
import type { Caps, Catalog, Reply, Request } from "../core/protocol";
import type { RequestQueue, RequestResult } from "../core/request-queue";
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

/** Executes requests strictly serially and halts on the first non-ok outcome. */
export async function runSerialBatch(
    requests: RequestQueue, items: readonly SerialBatchItem[],
    onProgress?: (done: number, total: number, current: SerialBatchItem) => void,
    onApplied?: (item: SerialBatchItem) => void,
): Promise<SerialBatchReport> {
    const applied: SerialBatchOutcome[] = [];
    const failedOrUnknown: SerialBatchOutcome[] = [];
    const notExecuted: SerialBatchItem[] = [];
    let hasUnknown = false;
    for (let i = 0; i < items.length; i++) {
        const item = items[i]!;
        onProgress?.(i, items.length, item);
        const result = await requests.request(item.request);
        if (result.kind === "ok") { applied.push({ item, result }); onApplied?.(item); continue; }
        if (result.kind === "unknown") hasUnknown = true;
        (result.kind === "cancelled" ? notExecuted.push(item) : failedOrUnknown.push({ item, result }));
        notExecuted.push(...items.slice(i + 1));
        break;
    }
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
    return d && typeof d === "object" && !Array.isArray(d) && "min" in d ? { min: d.min, max: d.max } : { min, max };
}

/** Resolves allowed option strings from live capabilities. */
export function capOptions(caps: Caps, key: string): readonly string[] {
    const d = hasCap(caps, key) ? caps[key] : undefined;
    if (Array.isArray(d)) return d.map(String);
    if (d && typeof d === "object" && "min" in d) {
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

/** Creates a revision-tracked coalescing fetcher for gnss.catalog. */
export function createCatalogFetcher() {
    let rev = 0;
    let busy = false;
    let dirty = false;
    /** Coalesces concurrent requests and reports the latest revision state. */
    async function refresh(requests: RequestQueue, onState: (s: "loading" | "ok" | "error" | "unknown", err?: string) => void): Promise<void> {
        if (busy) { dirty = true; return; }
        const cur = ++rev;
        busy = true;
        dirty = false;
        onState("loading");
        const res = await requests.request({ t: "cmd", name: "gnss.catalog" });
        if (cur !== rev) return;
        busy = false;
        if (res.kind === "ok" || res.kind === "unknown") onState(res.kind);
        else if (res.kind === "error" || res.kind === "rejected") onState("error", res.err);
        if (dirty) { dirty = false; void refresh(requests, onState); }
    }
    return { get loading() { return busy; }, reset() { rev++; busy = dirty = false; }, refresh };
}
