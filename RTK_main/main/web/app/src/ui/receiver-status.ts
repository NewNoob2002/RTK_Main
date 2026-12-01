// 页头与概览共用定位徽标和 GGA 门控判定。
import type { StatusGroups, Values } from "../core/protocol";
import type { Language } from "../core/store";
import { t } from "../i18n";
import type { MessageKey } from "../i18n/en";
import type { BadgeState, Shape, Tone } from "./components/display";

const FIX = {
    none: ["fixNone", "danger", "dash"],
    single: ["fixSingle", "warn", "ring"],
    dgps: ["fixDgps", "info", "square"],
    float: ["fixFloat", "info", "diamond"],
    fixed: ["fixFixed", "primary", "check"],
} satisfies Record<string, [MessageKey, Tone, Shape]>;

/** Identifies the protocol's recognized positioning solutions. */
export function knownFix(value?: string): value is keyof typeof FIX {
    return value !== undefined && Object.prototype.hasOwnProperty.call(FIX, value);
}

/** Describes fix quality with a non-color shape and an untranslated status label. */
export function fixBadge(lang: Language, value?: string): BadgeState {
    if (!knownFix(value)) return { text: value || t(lang, "unavailable"), shape: "dash" };
    const [key, tone, shape] = FIX[value];
    return { text: t(lang, key), tone, shape };
}

/** Computes the effective gate indication from confirmed settings and received GNSS state. */
export function gateState(config: Values, gnss: StatusGroups["gnss"]): "gateOff" | "gateHolding" |
    "gatePassing" | "unavailable" {
    const enabled = config["gnss.gga_gate.enabled"];
    if (enabled === false || enabled === 0) return "gateOff";
    if (enabled !== true && enabled !== 1) return "unavailable";
    const min = config["gnss.gga_gate.min_sats"];
    if (!gnss?.fix || gnss.fix === "none" || gnss.sats === undefined || gnss.sats < 0) return "gateHolding";
    if (!knownFix(gnss.fix) || typeof min !== "number") return "unavailable";
    return gnss.sats < min ? "gateHolding" : "gatePassing";
}
