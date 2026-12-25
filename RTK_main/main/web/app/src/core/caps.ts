// 能力检查同时用于页面守卫与设置提交。
import { decimalInteger, settingFor, validSettingValue } from "../schema/settings";
import type { CapDomain, Caps, Catalog } from "./protocol";

/** Checks for an advertised capability without consulting object prototypes. */
export function hasCap(caps: Caps, key: string): boolean {
    return Object.prototype.hasOwnProperty.call(caps, key);
}

/** Lists the receiver-approved periods for a catalog row. */
export function catalogPeriods(catalog: Catalog, name: string): readonly number[] {
    const row = catalog.rows[name];
    return row ? catalog.periods.filter((_value, index) => (row[3] & (1 << index)) !== 0) : [];
}

/** Tests a wire value against a decoded capability domain. */
function domainAllows(domain: CapDomain | undefined, value: string): boolean {
    if (domain === true) return true;
    if (!domain) return false;
    if ("slots" in domain) return false;
    if ("maxLen" in domain) return value.length <= domain.maxLen;
    if ("min" in domain && domain.min !== undefined) {
        const number = decimalInteger(value);
        // MAC 与 SN 的范围表示字符长度。
        const length = number === undefined ? value.length : number;
        return length >= domain.min && length <= domain.max;
    }
    if ("max" in domain) return false;
    return domain.some((option) => String(option) === value);
}

/** Returns a local validation error, or no error for a supported setting. */
export function settingError(caps: Caps, catalog: Catalog | undefined, key: string, value: string): string | undefined {
    const setting = settingFor(key);
    if (!setting) return "unknown_key";
    if (!validSettingValue(setting, value)) return "bad_value";
    if (setting.cap === "catalog") {
        const name = key.slice("gnss.out.".length).toUpperCase();
        if (catalog && Object.prototype.hasOwnProperty.call(catalog.rows, name)) {
            const periodMs = Math.round(Number(value) * 1000);
            return value === "default" || catalogPeriods(catalog, name).includes(periodMs) ? undefined : "bad_value";
        }
        return "unsupported";
    }
    if (!hasCap(caps, setting.cap)) return "unsupported";
    const domain = caps[setting.cap];
    if (setting.domain.kind === "text" && typeof domain === "object" && "min" in domain && domain.min !== undefined) {
        return value.length >= domain.min && value.length <= domain.max ? undefined : "bad_value";
    }
    return domainAllows(domain, value) ? undefined : "bad_value";
}

/** Returns whether a setting belongs to the separate cellular capability bucket. */
export function isCellularSetting(key: string): boolean {
    return key.startsWith("net.") || key.startsWith("ntrip.") || key.startsWith("mqtt.") || key === "rtcm.source";
}
