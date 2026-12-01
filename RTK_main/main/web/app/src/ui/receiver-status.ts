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

/** 差分链路的显示摘要；corr 组缺失（旧固件）时返回 undefined，由调用方回退。 */
export interface CorrectionView {
    readonly source?: "ntrip" | "phone";
    readonly label: string;
    readonly age?: string;
    readonly tone: Tone;
}

/** Formats a correction age in seconds with one decimal; undefined when absent. */
export function formatCorrAge(ms?: number): string | undefined {
    return ms === undefined || ms < 0 ? undefined : (ms / 1000).toFixed(1) + " s";
}

/** Summarizes status.corr into the source actually feeding the receiver. */
export function correctionView(lang: Language, corr: StatusGroups["corr"]): CorrectionView | undefined {
    if (!corr) return undefined;
    const active = corr.active;
    if (active === "ntrip" || active === "phone") {
        return {
            source: active,
            label: active === "ntrip" ? "4G NTRIP" : t(lang, "ntripPhone"),
            age: formatCorrAge(corr.age_ms),
            tone: "primary",
        };
    }
    // 协议：组内缺字段表示不可用，只有设备明确报告 none 才是“无差分”（审查 R1C #2）。
    if (active === "none") return { label: t(lang, "corrNone"), tone: "neutral" };
    return { label: t(lang, "unavailable"), tone: "neutral" };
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
