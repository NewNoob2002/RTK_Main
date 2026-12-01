// 卫星表、天空图和信号强度图使用同一快照和星座筛选。
import { projectSky } from "../charts/skyplot";
import { plot, plotGuide, plotLabel, svg } from "../charts/svg";
import type { Satellite, Sats } from "../core/protocol";
import type { Language } from "../core/store";
import { t } from "../i18n";
import type { TelemetryService } from "../services/telemetry-service";
import { card, table } from "../ui/components/display";
import { listen } from "../ui/components/shared";
import { h } from "../ui/dom";
import type { PageContext } from "./context";
import { telemetryPage } from "./telemetry-page";

const SYSTEMS = [
    ["GPS", "gps", "M0 -5a5 5 0 1 1 0 10a5 5 0 1 1 0 -10Z"],
    ["GLONASS", "glo", "M-4 -4H4V4H-4Z"],
    ["Galileo", "gal", "M0 -6 5 0 0 6 -5 0Z"],
    ["BeiDou", "bds", "M0 -6 5 4H-5Z"],
    ["QZSS", "qzss", "M-3 -5H3L6 0 3 5H-3L-6 0Z"],
    ["NavIC", "other", "M-2 -5H2V-2H5V2H2V5H-2V2H-5V-2H-2Z"],
    ["SBAS", "other", "M0 -6 5 -2 3 5H-3L-5 -2Z"],
    ["Other", "other", "M-5 -4H5L0 6Z"],
] as const;
const SHORT = ["GPS", "GLO", "GAL", "BDS", "QZSS", "NavIC", "SBAS"];
const SKY_RADIUS = 113;

const satelliteId = ({ system, prn }: Satellite): string => system + "-" + prn;
const knownAngles = (sat: Satellite): boolean => sat.elevation !== 0 || sat.azimuth !== 0;
const satClass = ({ system, used }: Satellite): string => "sat-" + SYSTEMS[system]![1] + (used ? " sat-used" : "");
const systemName = (lang: Language, system: number): string => system === 7 ? t(lang, "otherConstellation") : SYSTEMS[system]![0];

function skyPlot(rows: readonly Satellite[], lang: Language, summary: string): SVGSVGElement {
    const graph = plot("-148 -141 296 282", t(lang, "skyView") + ". " + summary);
    for (const angle of [0, 15, 30, 60]) {
        graph.appendChild(svg("circle", { r: SKY_RADIUS * (90 - angle) / 90, class: "plot-grid" }));
    }
    graph.appendChild(plotGuide("M0 -113V113M-113 0H113"));
    for (const [index, direction] of Array.from(t(lang, "compass")).entries()) {
        const point = projectSky(0, index * 90, 128)!;
        graph.appendChild(plotLabel(point.x, point.y + 4, direction));
    }
    for (const angle of [0, 15, 30, 60]) {
        const point = projectSky(angle, 90, SKY_RADIUS)!;
        graph.appendChild(plotLabel(point.x - 2, -4, angle + "°", "end")).classList.add("plot-ring-label");
    }
    for (const sat of rows) {
        const point = knownAngles(sat) && projectSky(sat.elevation, sat.azimuth, SKY_RADIUS);
        if (!point) continue;
        const marker = svg("g", { transform: `translate(${point.x} ${point.y})`, class: satClass(sat),
            "data-satellite": satelliteId(sat) });
        marker.appendChild(svg("path", { d: SYSTEMS[sat.system]![2], class: "sat-mark" }));
        graph.appendChild(marker);
    }
    return graph;
}

function signalPlot(rows: readonly Satellite[], lang: Language, summary: string): SVGSVGElement {
    const graph = plot("0 0 460 242", "C/N₀ · dB-Hz. " + summary);
    const max = Math.max(60, Math.ceil(Math.max(...rows.map((sat) => sat.cn0)) / 15) * 15);
    for (let index = 0; index <= 4; index++) {
        const y = 210 - 45 * index;
        graph.appendChild(plotGuide(`M35 ${y}H452`));
        graph.appendChild(plotLabel(29, y + 4, String(max * index / 4), "end"));
    }
    const groups = SYSTEMS.map((_, system) => rows.filter((sat) => sat.system === system)).filter((group) => group.length);
    const gap = 8;
    const count = groups.reduce((sum, group) => sum + Math.max(3, group.length), 0);
    const slot = Math.min(30, (414 - groups.length * gap) / Math.max(1, count));
    let left = 36 + (414 - count * slot - Math.max(0, groups.length - 1) * gap) / 2;
    for (const group of groups) {
        const system = group[0]!.system;
        const width = Math.max(3, group.length) * slot;
        let x = left + (width - group.length * slot) / 2;
        graph.appendChild(plotLabel(left + width / 2, 231, SHORT[system] ?? t(lang, "otherConstellation")));
        for (const sat of group) {
            const height = Math.max(1, 180 * sat.cn0 / max);
            graph.appendChild(svg("rect", { x: x + 1, y: 210 - height, width: slot - 2, height,
                class: "sat-mark " + satClass(sat) }));
            x += slot;
        }
        left += width + gap;
    }
    return graph;
}

/** Mounts filterable satellite charts and an equivalent interactive table. */
export function satellitesPage(ctx: PageContext, service: TelemetryService) {
    const { lang, scope } = ctx;
    const metricKeys = ["satInView", "satTracked", "satUsed"] as const;
    const metrics = metricKeys.map(() => h("strong", { attrs: { class: "solution-value" } }));
    const strip = h("section", { attrs: { class: "solution-strip telemetry-stats", "aria-label": t(lang, "satellites") } },
        metricKeys.map((key, index) => h("div", { attrs: { class: "solution-cell" } }, [
            h("span", { text: t(lang, key), attrs: { class: "solution-label" } }), metrics[index],
        ])));
    const filter = h("select", { attrs: { class: "control page-head-end sat-filter", "aria-label": t(lang, "constellation") } }, [
        h("option", { text: t(lang, "allConstellations"), attrs: { value: "" } }),
        ...SYSTEMS.map((_, index) => h("option", { text: systemName(lang, index), attrs: { value: index } })),
    ]);
    const sky = h("div", { attrs: { class: "telemetry-sky" } });
    const signal = h("div", { attrs: { class: "telemetry-signal" } });
    const legend = h("ul", { attrs: { class: "telemetry-legend" } }, SYSTEMS.map((system, index) => {
        const symbol = svg("svg", { viewBox: "-8 -8 16 16", "aria-hidden": "true" });
        symbol.appendChild(svg("path", { d: system[2], class: "sat-used sat-" + system[1] + " sat-mark" }));
        return h("li", {}, [symbol, systemName(lang, index)]);
    }));
    const grid = h("div", { attrs: { class: "telemetry-grid" } }, [
        card({ title: t(lang, "skyView"), icon: "crosshair", body: h("div", {}, [sky, legend]) }).el,
        card({ title: t(lang, "signalStrength"), meta: "dB-Hz", body: h("div", {}, [
            signal, h("p", { text: t(lang, "satLegend"), attrs: { class: "telemetry-note" } }),
        ]) }).el,
    ]);
    const columns = [t(lang, "constellation"), "PRN", t(lang, "elevation"), t(lang, "azimuth"), "C/N₀", t(lang, "satUsed")];
    const detail = h("p");
    const detailName = h("span", { attrs: { class: "card-meta" } });
    const detailCard = card({ title: t(lang, "satDetails"), meta: detailName, body: detail }).el;
    detailCard.hidden = true;
    detailCard.id = "satellite-details";
    detailCard.tabIndex = -1;
    const rowsEl = h("div");
    const list = card({ title: t(lang, "satelliteList"), body: rowsEl, flush: true }).el;
    const empty = h("p", { text: t(lang, "noSatellites"), attrs: { class: "telemetry-note" } });
    const body = h("div", { attrs: { class: "page-stack" } }, [strip, empty, grid, detailCard, list]);
    let snapshot: Sats | undefined;
    let renderedRows = "";
    let selection: string | null = null;

    /** Formats absent angles and untracked signals without a numeric placeholder. */
    function cells(sat: Satellite): string[] {
        const unknown = t(lang, "unavailable");
        return [systemName(lang, sat.system), String(sat.prn),
            knownAngles(sat) ? sat.elevation + "°" : unknown,
            knownAngles(sat) ? sat.azimuth + "°" : unknown,
            sat.cn0 ? sat.cn0 + " dB-Hz" : t(lang, "notTracked"),
            t(lang, sat.used ? "satYes" : "satNo")];
    }

    function showSelection(): void {
        const selected = snapshot?.rows.find((sat) => satelliteId(sat) === selection &&
            (filter.value === "" || String(sat.system) === filter.value));
        detailCard.hidden = !selected;
        if (selected) {
            const values = cells(selected);
            detailName.textContent = values[0] + " " + values[1];
            detail.textContent = values.slice(2).map((value, index) => columns[index + 2] + " " + value).join(" · ");
        }
        for (const button of Array.from(rowsEl.querySelectorAll("button[data-satellite]"))) {
            button.setAttribute("aria-pressed", String(button.getAttribute("data-satellite") === selection));
        }
    }

    function draw(): void {
        if (!snapshot) return;
        const filtered = snapshot.rows.filter((sat) => filter.value === "" || String(sat.system) === filter.value);
        const tracked = filtered.filter((sat) => sat.cn0 > 0).length;
        const used = filtered.filter((sat) => sat.used).length;
        const values = [filtered.length, tracked, used];
        const signature = JSON.stringify(filtered);
        empty.hidden = snapshot.rows.length > 0;
        grid.hidden = list.hidden = !empty.hidden;
        if (signature === renderedRows) return;
        renderedRows = signature;
        for (const [index, metric] of metrics.entries()) metric.textContent = String(values[index]);

        const summary = values.map((value, index) => t(lang, metricKeys[index]!) + " " + value).join(", ");
        sky.textContent = signal.textContent = "";
        sky.appendChild(skyPlot(filtered, lang, summary));
        signal.appendChild(signalPlot(filtered, lang, summary));
        const focused = rowsEl.contains(document.activeElement) ? document.activeElement?.getAttribute("data-satellite") : null;
        rowsEl.textContent = "";
        rowsEl.appendChild(table({ label: t(lang, "satelliteList"), columns, empty: t(lang, "noData"),
            rows: filtered.map((sat) => {
                const values = cells(sat);
                const pick = h("button", { text: values[1], attrs: {
                    type: "button", class: "button button-ghost sat-prn", "data-satellite": satelliteId(sat),
                    "aria-label": values[0] + " " + values[1], "aria-controls": detailCard.id,
                } });
                return [values[0]!, pick, ...values.slice(2)];
            }),
        }).el);
        if (focused) (rowsEl.querySelector(`button[data-satellite="${focused}"]`) as HTMLElement | null)?.focus();
        if (!filtered.some((sat) => satelliteId(sat) === selection)) selection = null;
        showSelection();
    }

    listen(scope, filter, "change", draw);
    listen(scope, body, "click", (event) => {
        if (!(event.target instanceof Element)) return;
        const key = event.target.closest("[data-satellite]")?.getAttribute("data-satellite");
        if (!key) return;
        selection = selection === key ? null : key;
        showSelection();
        if (selection) detailCard.focus();
    });
    return telemetryPage(ctx, service, "sats", body, (frame) => {
        snapshot = frame;
        draw();
    }, filter);
}
