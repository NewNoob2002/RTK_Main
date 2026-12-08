// 定位读数按接收机字段显示，缺失字段显示 Unavailable。
import type { Pos } from "../core/protocol";
import { t } from "../i18n";
import type { TelemetryService } from "../services/telemetry-service";
import { badge, card } from "../ui/components/display";
import { h } from "../ui/dom";
import { fixBadge } from "../ui/receiver-status";
import type { PageContext } from "./context";
import { copyButton, readoutList, setTexts } from "./p4b-shared";
import { telemetryPage } from "./telemetry-page";

/** Mounts the receiver position, quality and solution fields. */
export function positionPage(ctx: PageContext, service: TelemetryService) {
    const { lang } = ctx;
    const unavailable = t(lang, "unavailable");
    const fix = badge(fixBadge(lang));
    let lastCoords = "";
    const copyBtn = copyButton(ctx, () => lastCoords);
    const coordinates = readoutList([t(lang, "latitude"), t(lang, "longitude"), t(lang, "mslHeight"),
        t(lang, "ellipsoidHeight"), t(lang, "geoidSeparation")]);
    const quality = readoutList(["HACC", "VACC", "HDOP", "PDOP", "VDOP", t(lang, "satsUsed")]);
    const solution = readoutList(["UTC", t(lang, "corrAge"), t(lang, "stationId"), t(lang, "groundSpeed"), t(lang, "course")]);
    const grid = h("div", { attrs: { class: "telemetry-grid position-readouts" } }, [
        card({ title: t(lang, "coordinates"), status: fix.el, actions: copyBtn.el, body: h("div", {}, [coordinates.el,
            h("p", { text: t(lang, "receiverDatum"), attrs: { class: "telemetry-note" } })]) }).el,
        card({ title: t(lang, "positionQuality"), body: h("div", {}, [quality.el,
            h("p", { text: t(lang, "accuracyNote"), attrs: { class: "telemetry-note" } })]) }).el,
        card({ title: t(lang, "solutionDetails"), body: solution.el }).el,
    ]);
    const body = h("div", { attrs: { class: "page-stack" } }, [grid]);

    function draw(pos: Pos): void {
        const { lat, lon, alt_mm, geoid_mm, diff_age_ds, speed_mmps, course_cdeg, hacc_mm } = pos;
        const decimal = (value?: number, divisor = 1000, places = 3, suffix = " m"): string | undefined =>
            value === undefined ? undefined : (value / divisor).toFixed(places) + suffix;
        const deg = (value?: string): string | undefined => value === undefined ? undefined : value + "°";
        const dop = (value?: number): string | undefined => decimal(value, 100, 2, "");
        const ellipsoid = alt_mm !== undefined && geoid_mm !== undefined ? alt_mm + geoid_mm : undefined;
        fix.update(fixBadge(lang, pos.fix));
        lastCoords = lat && lon ? lat + ", " + lon : "";
        copyBtn.update({ disabled: !lastCoords });
        setTexts(coordinates.values, [deg(lat), deg(lon), decimal(alt_mm), decimal(ellipsoid), decimal(geoid_mm)], unavailable);
        setTexts(quality.values, [hacc_mm === undefined ? undefined : hacc_mm >= 1000 ? decimal(hacc_mm) : hacc_mm + " mm",
            undefined, dop(pos.hdop), dop(pos.pdop), dop(pos.vdop), pos.sats], unavailable);
        setTexts(solution.values, [pos.utc, decimal(diff_age_ds, 10, 1, " s"), pos.station,
            decimal(speed_mmps, 1000, 3, " m/s"), decimal(course_cdeg, 100, 2, "°")], unavailable);
    }

    return telemetryPage(ctx, service, "pos", body, draw);
}
