// V1 可写设置及其确认来源。输出周期以目录提供的毫秒值为准。
export type SettingValue = boolean | number | string | { readonly set: boolean };
export type ClearBy = "config" | "status:bt" | "catalog" | "ack";
type Page = "system" | "gnss" | "output" | "network" | "ntrip" | "bluetooth" | "factory";

type Domain =
    | { readonly kind: "boolean" }
    | { readonly kind: "enum"; readonly values: readonly (number | string)[] }
    | { readonly kind: "integer"; readonly min: number; readonly max: number }
    | { readonly kind: "text"; readonly min: number; readonly max: number; readonly pattern: RegExp }
    | { readonly kind: "period"; readonly min: number; readonly max: number; readonly reset: "default" };

export interface Setting extends Readonly<{
    page: Page;
    cap: string | "catalog";
    clearBy: ClearBy;
    unit?: "Hz" | "°" | "satellites" | "s" | "ms";
    factory?: true;
}> {
    readonly domain: Domain;
}

const MAC = /^([\da-f]{2}:){5}[\da-f]{2}$/i;
const ASCII = /^[!-~]*$/;
const MODEM_TEXT = /^(?!.*["\\])[!-~]*$/;
const NTRIP_HOST = /^[0-9A-Za-z.-]*$/;
const NTRIP_USER = /^(?!.*:)[!-~]*$/;
const MQTT_IDENTITY = /^(?!.*["\\;,])[!-~]*$/;
const BOOL = { kind: "boolean" } as const;
const OUTPUT: Setting = {
    page: "output", cap: "catalog", clearBy: "catalog", unit: "ms",
    domain: { kind: "period", min: 0, max: 128000, reset: "default" },
};

/** Declares a setting confirmed by the next configuration snapshot. */
function config(cap: string, page: Page, domain: Domain, unit?: Setting["unit"]): Setting {
    return { cap, page, domain, unit, clearBy: "config" };
}

/** Declares a setting whose confirmation comes from another frame. */
function confirmedBy(setting: Setting, clearBy: ClearBy): Setting {
    return { ...setting, clearBy };
}

/** Describes a bounded decimal integer. */
function integer(min: number, max: number): Domain {
    return { kind: "integer", min, max };
}

/** Describes a bounded text value. */
function text(max: number, pattern = ASCII, min = 0): Domain {
    return { kind: "text", min, max, pattern };
}

export const SETTINGS = {
    "gnss.rate": config("gnss.rate", "gnss", { kind: "enum", values: [1, 2, 5, 10, 20] }, "Hz"),
    "gnss.const.gps": config("gnss.const.gps", "gnss", BOOL),
    "gnss.const.bds": config("gnss.const.bds", "gnss", BOOL),
    "gnss.const.glo": config("gnss.const.glo", "gnss", BOOL),
    "gnss.const.gal": config("gnss.const.gal", "gnss", BOOL),
    "gnss.cutoff": config("gnss.cutoff", "gnss", integer(0, 90), "°"),
    "gnss.gga_gate.enabled": config("gnss.gga_gate.enabled", "output", BOOL),
    "gnss.gga_gate.min_sats": config("gnss.gga_gate.min_sats", "output", integer(0, 40), "satellites"),
    "gnss.out.gga": OUTPUT,
    "gnss.out.gsa": OUTPUT,
    "gnss.out.gsv": OUTPUT,
    "gnss.out.gst": OUTPUT,
    "gnss.out.rmc": OUTPUT,
    "bt.wl.add": confirmedBy(config("bt.wl.add", "bluetooth", text(17, MAC, 17)), "status:bt"),
    "bt.wl.del": confirmedBy(config("bt.wl.del", "bluetooth", text(17, MAC, 17)), "status:bt"),
    "bt.pair_next": config("bt.pair_next", "bluetooth", BOOL),
    "factory.sn": { ...config("factory.sn", "factory", text(16, /^[0-9A-Za-z-]+$/, 1)), factory: true },
    "factory.pn": { ...config("factory.pn", "factory", text(13, /^(\d{13})?$/)), factory: true },
    "factory.hw_rev": { ...config("factory.hw_rev", "factory", text(12, /^[!-~]*$/)), factory: true },
    "ind.netlost.enable": config("ind.netlost.enable", "system", BOOL),
    "ind.netlost.threshold_s": config("ind.netlost.threshold_s", "system", integer(10, 3600), "s"),
    "ind.netlost.beep": config("ind.netlost.beep", "system", BOOL),
    "ind.netlost.mask": config("ind.netlost.mask", "system", integer(1, 7)),
    "spk.volume": config("spk.volume", "system", integer(0, 100)),
    "spk.mute_s": config("spk.mute_s", "system", integer(0, 65535), "s"),
    "spk.delay_s": config("spk.delay_s", "system", integer(0, 60), "s"),
    "spk.lost_volume": config("spk.lost_volume", "system", { kind: "enum", values: [...Array.from({ length: 101 }, (_, i) => i), 255] }),
    "spk.lost_tone": config("spk.lost_tone", "system", integer(0, 255)),
    "spk.led": config("spk.led", "system", BOOL),
    "spk.vibrate": config("spk.vibrate", "system", BOOL),
    "net.enable": config("net.enable", "network", BOOL),
    "net.apn": config("net.apn", "network", text(31, MODEM_TEXT)),
    "net.user": config("net.user", "network", text(31, MODEM_TEXT)),
    "net.pass": confirmedBy(config("net.pass", "network", text(31, MODEM_TEXT)), "ack"),
    "net.auth": config("net.auth", "network", { kind: "enum", values: [0, 1, 2, 3] }),
    "mqtt.enable": config("mqtt.enable", "network", BOOL),
    "mqtt.host": config("mqtt.host", "network", text(63, NTRIP_HOST)),
    "mqtt.port": config("mqtt.port", "network", integer(1, 65535)),
    "mqtt.tls": config("mqtt.tls", "network", BOOL),
    "mqtt.client_id": config("mqtt.client_id", "network", text(63, MQTT_IDENTITY)),
    "mqtt.user": config("mqtt.user", "network", text(63, MQTT_IDENTITY)),
    "mqtt.pass": confirmedBy(config("mqtt.pass", "network", text(63, /^(?!.*["\\;])[!-~]*$/)), "ack"),
    "mqtt.interval": config("mqtt.interval", "network", integer(1, 3600), "s"),
    "ntrip.enable": config("ntrip.enable", "ntrip", BOOL),
    "ntrip.tls": config("ntrip.tls", "ntrip", BOOL),
    "ntrip.host": config("ntrip.host", "ntrip", text(63, NTRIP_HOST)),
    "ntrip.port": config("ntrip.port", "ntrip", integer(1, 65535)),
    "ntrip.mount": config("ntrip.mount", "ntrip", text(31)),
    "ntrip.user": config("ntrip.user", "ntrip", text(63, NTRIP_USER)),
    "ntrip.pass": confirmedBy(config("ntrip.pass", "ntrip", text(63)), "ack"),
    "ntrip.gga_interval": config("ntrip.gga_interval", "ntrip", integer(0, 60), "s"),
    "rtcm.source": config("rtcm.source", "ntrip", { kind: "enum", values: ["auto", "phone", "ntrip"] }),
} as const satisfies Record<string, Setting>;

/** Resolves a static key or a receiver-specific catalog output key. */
export function settingFor(key: string): Setting | undefined {
    if (Object.prototype.hasOwnProperty.call(SETTINGS, key)) {
        return SETTINGS[key as keyof typeof SETTINGS];
    }
    return /^gnss\.out\.[a-z0-9_-]+$/.test(key) && !/\s/.test(key) ? OUTPUT : undefined;
}

/** Parses ordinary decimal integers without accepting signs or leading zeroes. */
export function decimalInteger(value: string): number | undefined {
    const number = Number(value);
    return number >= 0 && Number.isSafeInteger(number) && String(number) === value ? number : undefined;
}

/** Checks a wire value against the static setting domain. */
export function validSettingValue(setting: Setting, value: string): boolean {
    const domain = setting.domain;
    switch (domain.kind) {
        case "boolean": return value === "0" || value === "1";
        case "enum": return domain.values.some((option) => String(option) === value);
        case "text":
            return value.length >= domain.min && value.length <= domain.max && !/[\s]/.test(value) && domain.pattern.test(value);
        case "integer": {
            const number = decimalInteger(value);
            return number !== undefined && number >= domain.min && number <= domain.max;
        }
        case "period":
            // 设备目录的周期单位为毫秒，set 使用秒和至多三位小数。
            return value === domain.reset || (
                /^(0|[1-9][0-9]*)(\.[0-9]{1,3})?$/.test(value) &&
                !/\s/.test(value) && Number(value) * 1000 >= domain.min && Number(value) * 1000 <= domain.max
            );
    }
}
