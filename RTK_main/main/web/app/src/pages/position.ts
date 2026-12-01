// 定位读数按接收机字段显示，历史图表按单位分别绘制。
import { enuStep, type HistoryPoint, type PositionHistory } from "../charts/position-history";
import { plot, plotGuide, plotLabel, svg } from "../charts/svg";
import type { Pos } from "../core/protocol";
import type { Language } from "../core/store";
import { t } from "../i18n";
import type { TelemetryService } from "../services/telemetry-service";
import { button } from "../ui/components/controls";
import { badge, card } from "../ui/components/display";
import { h } from "../ui/dom";
import { fixBadge } from "../ui/receiver-status";
import type { PageContext } from "./context";
import { readoutList, setTexts } from "./p4b-shared";
import { telemetryPage } from "./telemetry-page";

type TrendField = "hacc" | "hdop" | "pdop" | "vdop";
function trendPlot(lang: Language, points: readonly HistoryPoint[], label: string,
    fields: readonly TrendField[], factor: number): SVGSVGElement {
    const graph = plot("0 0 460 98", label);
    const top = Math.ceil(Math.max(1, ...fields.map((field) => Math.max(...points.map((point) => (point[field] ?? 0) / factor)))));
    const end = points[points.length - 1]?.atMs ?? 0;
    const start = Math.min(points[0]?.atMs ?? end, end - 1000);
    for (const fraction of [0, 0.5, 1]) {
        const y = 77 - 65 * fraction;
        graph.appendChild(plotGuide(`M37 ${y}H450`));
        graph.appendChild(plotLabel(32, y + 4, String(fraction * top), "end"));
    }
    graph.appendChild(plotLabel(450, 94, t(lang, "latestSample"), "end"));
    for (const field of fields) {
        let previous: number | undefined;
        let path = "";
        for (const point of points) {
            const value = point[field];
            if (value === undefined) {
                previous = undefined;
                continue;
            }
            const x = 37 + (point.atMs - start) / (end - start) * 413;
            const y = 77 - value / factor / top * 65;
            const connected = previous !== undefined && point.atMs - previous <= 2500;
            path += (connected ? "L" : "M") + x.toFixed(2) + " " + y.toFixed(2) + (connected ? "" : "h.01");
            previous = point.atMs;
        }
        graph.appendChild(svg("path", { d: path, class: "trend-line trend-" + field }));
    }
    return graph;
}

function enuPlot(lang: Language, points: readonly HistoryPoint[]): SVGSVGElement {
    const graph = plot("-180 -144 360 288", t(lang, "enuPlot") + ". " + t(lang, "enuOrigin"));
    const samples = points.map((point) => point.enu).filter((enu) => enu !== undefined);
    const extent = Math.max(0, ...samples.map(({ east, north }) => Math.max(Math.abs(east), Math.abs(north))));
    const step = enuStep(extent);
    const unit = step < 1 ? "cm" : "m";
    const tick = step < 1 ? step * 100 : step;
    const radius = 108;
    const [north, east] = t(lang, "compass");
    graph.appendChild(plotLabel(0, -124, north + " (" + unit + ")"));
    graph.appendChild(plotLabel(124, 4, east + " (" + unit + ")", "start"));
    for (const n of [-2, -1, 0, 1, 2]) {
        const loc = n * radius / 2;
        graph.appendChild(plotGuide(`M${loc} ${-radius}V${radius}M${-radius} ${loc}H${radius}`, n === 0));
        graph.appendChild(plotLabel(loc, 126, String(n * tick)));
        if (n) graph.appendChild(plotLabel(-116, loc + 4, String(-n * tick), "end"));
    }
    const factor = radius / (step * 2);
    for (const [index, { east, north }] of samples.entries()) {
        const latest = index === samples.length - 1;
        graph.appendChild(svg("circle", { cx: east * factor, cy: -north * factor, r: latest ? 4.5 : 3,
            class: latest ? "enu-latest" : "enu-sample" }));
    }
    return graph;
}

/** Mounts the position fields and session-local, resettable GNSS history. */
export function positionPage(ctx: PageContext, service: TelemetryService, history: PositionHistory) {
    const { lang, scope } = ctx;
    const unavailable = t(lang, "unavailable");
    const fix = badge(fixBadge(lang));
    const coordinates = readoutList([t(lang, "latitude"), t(lang, "longitude"), t(lang, "mslHeight"),
        t(lang, "ellipsoidHeight"), t(lang, "geoidSeparation")]);
    const quality = readoutList(["HACC", "VACC", "HDOP", "PDOP", "VDOP", t(lang, "satsUsed")]);
    const solution = readoutList(["UTC", t(lang, "corrAge"), t(lang, "stationId"), t(lang, "groundSpeed"), t(lang, "course")]);
    const grid = h("div", { attrs: { class: "telemetry-grid position-readouts" } }, [
        card({ title: t(lang, "coordinates"), status: fix.el, body: h("div", {}, [coordinates.el,
            h("p", { text: t(lang, "receiverDatum"), attrs: { class: "telemetry-note" } })]) }).el,
        card({ title: t(lang, "positionQuality"), body: h("div", {}, [quality.el,
            h("p", { text: t(lang, "accuracyNote"), attrs: { class: "telemetry-note" } })]) }).el,
        card({ title: t(lang, "solutionDetails"), body: solution.el }).el,
    ]);
    const trends = h("div", { attrs: { class: "position-trends" } });
    const enu = h("div", { attrs: { class: "position-enu" } });
    const up = h("span", { attrs: { class: "card-meta" } });
    const clear = button({ label: t(lang, "clearHistory"), icon: "refresh-cw", onClick: () => {
        history.clear();
        drawHistory();
    } });
    scope.add(clear.destroy);
    const historyGrid = h("div", { attrs: { class: "telemetry-grid position-history" } }, [
        card({ title: t(lang, "precisionTrend"), body: trends }).el,
        card({ title: t(lang, "enuPlot"), meta: up, body: h("div", {}, [enu,
            h("p", { text: t(lang, "enuOrigin"), attrs: { class: "telemetry-note" } })]) }).el,
    ]);
    const body = h("div", { attrs: { class: "page-stack" } }, [grid, historyGrid]);

    function drawHistory(): void {
        const points = history.snapshot();
        const hasTrends = points.some(({ hacc, hdop, pdop, vdop }) =>
            [hacc, hdop, pdop, vdop].some((value) => value !== undefined));
        const hasEnu = points.some(({ enu }) => !!enu);
        clear.update({ disabled: !hasTrends && !hasEnu });
        trends.textContent = enu.textContent = "";
        const latestEnu = points[points.length - 1]?.enu;
        up.textContent = latestEnu ? t(lang, "upAxis") + " " + latestEnu.up.toFixed(3) + " m" : "";
        const noHistory = () => h("p", { text: t(lang, "noPositionHistory"), attrs: { class: "muted" } });
        if (hasEnu) enu.appendChild(enuPlot(lang, points));
        else enu.appendChild(noHistory());
        if (!hasTrends) {
            trends.appendChild(noHistory());
            return;
        }
        const charts = [
            ["HACC · mm", ["hacc"], 1],
            ["HDOP / PDOP / VDOP", ["hdop", "pdop", "vdop"], 100],
        ] as const;
        for (const [label, fields, factor] of charts) {
            const heading = h("h3");
            if (fields.length === 1) heading.textContent = label;
            else for (const field of fields) heading.appendChild(h("span", { text: field.toUpperCase(),
                attrs: { class: "trend-legend trend-" + field } }));
            const hasData = points.some((point) => fields.some((field) => point[field] !== undefined));
            trends.appendChild(h("div", { attrs: { class: "trend-panel" } }, [
                heading, hasData ? trendPlot(lang, points, label, fields, factor)
                    : h("p", { text: unavailable, attrs: { class: "muted" } }),
            ]));
        }
    }

    function draw(pos: Pos): void {
        const { lat, lon, alt_mm, geoid_mm, diff_age_ds, speed_mmps, course_cdeg, hacc_mm } = pos;
        const decimal = (value?: number, divisor = 1000, places = 3, suffix = " m"): string | undefined =>
            value === undefined ? undefined : (value / divisor).toFixed(places) + suffix;
        const deg = (value?: string): string | undefined => value === undefined ? undefined : value + "°";
        const dop = (value?: number): string | undefined => decimal(value, 100, 2, "");
        const ellipsoid = alt_mm !== undefined && geoid_mm !== undefined ? alt_mm + geoid_mm : undefined;
        fix.update(fixBadge(lang, pos.fix));
        setTexts(coordinates.values, [deg(lat), deg(lon), decimal(alt_mm), decimal(ellipsoid), decimal(geoid_mm)], unavailable);
        setTexts(quality.values, [hacc_mm === undefined ? undefined : hacc_mm >= 1000 ? decimal(hacc_mm) : hacc_mm + " mm",
            undefined, dop(pos.hdop), dop(pos.pdop), dop(pos.vdop), pos.sats], unavailable);
        setTexts(solution.values, [pos.utc, decimal(diff_age_ds, 10, 1, " s"), pos.station,
            decimal(speed_mmps, 1000, 3, " m/s"), decimal(course_cdeg, 100, 2, "°")], unavailable);
        drawHistory();
    }

    return telemetryPage(ctx, service, "pos", body, draw, clear.el);
}
