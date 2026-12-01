// 会话内的定位历史，坐标原点在清空缓冲前保持固定。
import { ecefToEnu, llhToEcef, type Enu, type Llh } from "./geo";
import { RingBuffer } from "./ring-buffer";

export type HistoryPoint = Readonly<{
    atMs: number;
    hacc?: number;
    hdop?: number;
    pdop?: number;
    vdop?: number;
    used?: number;
    enu?: Enu;
}>;

export class PositionHistory {
    private readonly points = new RingBuffer<HistoryPoint>(120);
    private origin?: Llh;

    /** Adds a sample, retaining gaps where the receiver omitted measurements. */
    push(point: Omit<HistoryPoint, "enu">, llh?: Llh): void {
        this.origin = this.origin ?? llh;
        const enu = llh && this.origin && ecefToEnu(llhToEcef(llh), this.origin);
        this.points.push({ ...point, enu });
    }

    snapshot(): readonly HistoryPoint[] {
        return this.points.snapshot();
    }

    clear(): void {
        this.points.clear();
        this.origin = undefined;
    }
}

/** Picks a readable half-grid interval in metres for the observed horizontal spread. */
export function enuStep(extent: number): number {
    const target = Math.max(0.01, extent / 2);
    const decade = 10 ** Math.floor(Math.log10(target));
    return target <= decade ? decade : target <= 5 * decade ? 5 * decade : 10 * decade;
}
