// 收包时记录定位历史，图表仅在相应页面和浏览器标签可见时更新。
import { PositionHistory } from "../charts/position-history";
import type { Pos, Sats } from "../core/protocol";
import type { Store } from "../core/store";
import { t } from "../i18n";
import type { TelemetryService } from "../services/telemetry-service";
import { emptyState, loadingState } from "../ui/components/display";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";

/** Records every position frame once, even while a chart is hidden. */
export function telemetryHistory(store: Store): PositionHistory {
    const history = new PositionHistory();
    let previous: Pos | undefined;
    store.subscribe("telemetry", ({ pos }) => {
        if (pos === previous) return;
        previous = pos;
        if (!pos) {
            history.clear();
            return;
        }
        const { lat, lon, alt_mm, geoid_mm } = pos;
        history.push({
            atMs: performance.now(), hacc: pos.hacc_mm, hdop: pos.hdop, pdop: pos.pdop,
            vdop: pos.vdop, used: pos.sats,
        }, lat !== undefined && lon !== undefined && alt_mm !== undefined && geoid_mm !== undefined
            ? { latDeg: Number(lat), lonDeg: Number(lon), heightM: (alt_mm + geoid_mm) / 1000 } : undefined);
    });
    return history;
}

/** Switches between connection feedback, the firmware guard and the live view. */
export function telemetryPage<K extends "sats" | "pos">(
    { store, lang, scope }: PageContext, service: TelemetryService, stream: K, body: HTMLElement,
    update: (value: NonNullable<{ sats?: Sats; pos?: Pos }[K]>) => void,
    headerExtra?: HTMLElement,
): ShellPage {
    const loading = loadingState({ lang, description: t(lang, "waitingTelemetry") });
    const unsupported = emptyState({ lang, title: t(lang, "requiresTelemetry"), description: "" });
    const el = h("div", {}, [loading.el, unsupported.el, body]);
    let visible = false;
    let last: Sats | Pos | undefined;
    function draw(): void {
        if (!visible) return;
        const online = store.get("conn").state === "online";
        const supported = service.supports(stream);
        const frame = online && supported ? store.get("telemetry")[stream] : undefined;
        loading.el.hidden = !online || !supported || !!frame;
        unsupported.el.hidden = !online || supported;
        body.hidden = !frame;
        if (headerExtra) headerExtra.hidden = !frame;
        if (frame && frame !== last) update(frame);
        last = frame;
    }
    scope.add(service.acquire());
    scope.add(service.subscribe(draw));
    for (const slice of ["conn", "telemetry"] as const) scope.add(store.subscribe(slice, draw));
    return { el, local: true, headerExtra, setVisible: (value) => {
        visible = value;
        draw();
    } };
}
