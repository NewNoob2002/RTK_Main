// 遥测页面公共外壳：连接、固件支持与数据就绪三种状态切换，页面可见时才重绘。
import type { Pos, Sats } from "../core/protocol";
import { t } from "../i18n";
import type { TelemetryService } from "../services/telemetry-service";
import { emptyState, loadingState } from "../ui/components/display";
import { h } from "../ui/dom";
import type { ShellPage } from "../ui/shell";
import type { PageContext } from "./context";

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
