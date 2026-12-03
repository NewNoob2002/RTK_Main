// 围栏页纯函数：UTF-8 长度、SVG 等比投影、改动记录时间格式与外部修改判定（无 DOM，便于单测）。
import type { FenceItem } from "../core/protocol";

export const FENCE_SLOTS = 10;
export const NO_SLOT = 255;
export const FENCE_PAGE_POINTS = 16;
export type FencePoint = readonly [lat: number, lon: number];
const M_LAT = 110574;
const M_LON = 111320;

export interface Projection {
    readonly pts: readonly (readonly [number, number])[];
    readonly spanEw: number;
    readonly spanNs: number;
    readonly barM: number;
    readonly barPx: number;
}

/** Returns the UTF-8 byte length that the firmware limits to 1–16. */
export const utf8Len = (text: string): number => new TextEncoder().encode(text).length;

/** Parses a decimal degree pair and quantizes it to the protocol's WGS-84 units. */
export function parseVertex(lat: string, lon: string): FencePoint | undefined {
    const decimal = /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)$/;
    if (!decimal.test(lat.trim()) || !decimal.test(lon.trim())) return undefined;
    const y = Number(lat);
    const x = Number(lon);
    if (Math.abs(y) > 90 || Math.abs(x) > 180) return undefined;
    const e7 = (degrees: number) => Math.round(Math.abs(degrees) * 1e7) * Math.sign(degrees);
    return [e7(y), e7(x)];
}

/** Picks the largest 1/2/5 × 10^k metre value not above the target. */
export function niceMetres(target: number): number {
    const base = 10 ** Math.floor(Math.log10(target));
    const lead = target / base;
    return base * (lead >= 5 ? 5 : lead >= 2 ? 2 : 1);
}

/** Projects lat/lon (1e-7°) points to equal-scale canvas pixels with padding and a scale bar. */
export function project(points: readonly (readonly [number, number])[], width: number, height: number,
    pad: number): Projection {
    const lat0 = points.reduce((sum, p) => sum + p[0], 0) / points.length / 1e7;
    const kx = M_LON * Math.cos(lat0 * Math.PI / 180);
    const metres = points.map((p) => [p[1] / 1e7 * kx, -p[0] / 1e7 * M_LAT] as const);
    const xs = metres.map((p) => p[0]);
    const ys = metres.map((p) => p[1]);
    const minX = Math.min(...xs);
    const minY = Math.min(...ys);
    const spanEw = Math.max(...xs) - minX;
    const spanNs = Math.max(...ys) - minY;
    // 单点或共线时跨度为 0：用 1 m 兜底避免除零，图形缩成居中的点或线。
    const scale = Math.min((width - 2 * pad) / Math.max(spanEw, 1), (height - 2 * pad) / Math.max(spanNs, 1));
    const ox = (width - spanEw * scale) / 2;
    const oy = (height - spanNs * scale) / 2;
    const barM = niceMetres(Math.max(spanEw, spanNs, 1) / 3);
    return {
        pts: metres.map((p) => [ox + (p[0] - minX) * scale, oy + (p[1] - minY) * scale] as const),
        spanEw, spanNs, barM, barPx: barM * scale,
    };
}

/** Formats a fence.log timestamp: uptime milliseconds or Unix seconds in UTC. */
export function formatLogTime(value: number, tsSrc: string): string {
    if (tsSrc === "uptime") return "+" + (value / 1000).toFixed(1) + " s";
    const date = new Date(value * 1000);
    return Number.isNaN(date.getTime()) ? "--" : date.toISOString().slice(0, 19).replace("T", " ");
}

/** Reports whether the slot differs from the version recorded when the editor opened. */
export const slotChanged = (item: FenceItem | undefined, baseVer: number): boolean =>
    item === undefined || item.ver !== baseVer;

/** Formats a metre span as m or km. */
export const formatSpan = (metres: number): string =>
    metres >= 1000 ? (metres / 1000).toFixed(2) + " km" : Math.round(metres) + " m";

/** Validates an alarm blink period: -1, 0 or 100–2000. */
export const validBlink = (ms: number): boolean => Number.isInteger(ms) && (ms === -1 || ms === 0 || ms >= 100 && ms <= 2000);
