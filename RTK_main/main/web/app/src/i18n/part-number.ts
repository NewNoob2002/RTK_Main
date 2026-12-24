// 产品编码（PN）逐位说明，依据《PN-SN编码规则》与 ADR-0032 §2；新增代码须同步固件 main/board/PartNumber.hpp。
import type { Language } from "../core/store";

type Text = readonly [en: string, zh: string];
export interface PnField {
    readonly id: "category" | "series" | "gnss" | "model" | "tilt" | "radio" | "cellular" | "comm" | "display";
    readonly start: number;
    readonly length: 1 | 2;
    readonly label: Text;
    readonly hint: Text;
    /** 固件比对后会置位的 `status.hw.flags` 位；0 表示固件不比对。 */
    readonly flag: number;
    readonly codes: Readonly<Record<string, Text>>;
}

export const PN_DIGITS = 13;

export const PN_FIELDS: readonly PnField[] = [
    {
        id: "category", start: 0, length: 2, flag: 0, label: ["Product category", "产品类别"],
        hint: ["Not checked against hardware.", "不与硬件比对。"],
        codes: {
            10: ["Dual-antenna split receiver", "双天线分体机"], 11: ["Single-antenna split receiver", "单天线分体机"],
            12: ["Geodetic receiver", "测地型接收机"], 13: ["Handheld", "手持机"],
        },
    },
    {
        id: "series", start: 2, length: 2, flag: 0, label: ["Product series", "产品系列"],
        hint: ["Not checked against hardware.", "不与硬件比对。"],
        codes: {
            20: ["CORS receiver", "CORS 机"], 21: ["Integrated RTK receiver", "RTK 一体机"],
            22: ["Handheld / wearable", "手持/穿戴式定位"],
        },
    },
    {
        id: "gnss", start: 4, length: 2, flag: 8, label: ["GNSS board", "GNSS 板卡"],
        hint: ["Must match the detected GNSS module.", "须与实际探测到的 GNSS 模块一致。"],
        codes: {
            13: ["K803", "K803"], 14: ["K823", "K823"], 15: ["F9P", "F9P"], 16: ["UM980", "UM980"],
            17: ["UM982", "UM982"], 18: ["UM981S", "UM981S"], 19: ["CM680", "CM680"], 20: ["UM960", "UM960"],
        },
    },
    {
        id: "model", start: 6, length: 2, flag: 4, label: ["Main model", "接收机主型号"],
        hint: ["Must match the board. Use 03 for P2.", "须与板型一致，P2 应为 03。"],
        codes: {
            "01": ["SV100", "SV100"], "02": ["X1", "X1"], "03": ["P2", "P2"], "04": ["A1", "A1"], "05": ["N1", "N1"],
            "06": ["Z1", "Z1"], "07": ["E1", "E1"], "08": ["E1-ESP32 (temporary)", "E1-ESP32（临时）"],
            "09": ["S20", "S20"], 10: ["S30", "S30"],
        },
    },
    {
        id: "tilt", start: 8, length: 1, flag: 0, label: ["Tilt / assisted survey", "倾斜/辅助测量"],
        hint: ["This firmware has no tilt driver. Any value but 0 is reported as unsupported.",
            "当前固件没有倾斜驱动，非 0 会提示“含不支持的选配”。"],
        codes: {
            0: ["None", "不支持"], 1: ["Tilt (Feyman)", "倾斜测量（菲曼）"], 2: ["Tilt (Yuanji)", "倾斜测量（原极）"],
            3: ["Tilt (UM981)", "倾斜测量（UM981）"], 4: ["AR stakeout", "AR 放样"],
            5: ["Laser + AR stakeout", "激光+AR 放样"], 6: ["K803D", "K803D"],
        },
    },
    {
        id: "radio", start: 9, length: 1, flag: 0, label: ["Radio", "电台"],
        hint: ["This firmware has no radio driver. Any value but 0 is reported as unsupported.",
            "当前固件没有电台驱动，非 0 会提示“含不支持的选配”。"],
        codes: {
            0: ["None", "无电台"], 1: ["Generic transceiver", "通用收发一体电台"], 2: ["LoRa", "LoRa 电台"],
            3: ["2029D", "2029D 电台"], 4: ["1022D", "1022D 电台"], 5: ["M5", "M5 电台"],
        },
    },
    {
        id: "cellular", start: 10, length: 1, flag: 16, label: ["4G module", "4G 网络模块"],
        hint: ["Must match the fitted module. Air600 has no driver yet.", "须与实际安装的模块一致，Air600 暂无驱动。"],
        codes: { 0: ["None", "无 4G 模块"], 1: ["EC600", "EC600"], 2: ["Air600", "Air600"] },
    },
    {
        id: "comm", start: 11, length: 1, flag: 0, label: ["Communication", "通讯"],
        hint: ["Informational. Bluetooth and Wi-Fi are never disabled by this digit.",
            "仅作标识，不会因此关闭蓝牙或 Wi-Fi。"],
        codes: {
            0: ["None", "无"], 1: ["Wi-Fi", "Wi-Fi"], 2: ["Bluetooth", "蓝牙"], 3: ["Wi-Fi + Bluetooth", "Wi-Fi+蓝牙"],
            4: ["UWB", "UWB"], 5: ["Wi-Fi + Bluetooth + NMEA 2000", "Wi-Fi+蓝牙+NMEA 2000"],
        },
    },
    {
        id: "display", start: 12, length: 1, flag: 32, label: ["Display", "显示"],
        hint: ["Must match the fitted display.", "须与实际安装的显示器件一致。"],
        codes: { 0: ["None", "无"], 1: ["LED", "LED"], 2: ["OLED", "OLED"] },
    },
];

/** Picks the localized half of a table entry. */
export function pnText(lang: Language, text: Text): string {
    return text[lang === "zh" ? 1 : 0];
}

/** Names the one-based digit positions of a field. */
export function pnPosition(lang: Language, field: PnField): string {
    const end = field.start + field.length;
    const range = field.length === 1 ? String(end) : field.start + 1 + "–" + end;
    return lang === "zh" ? "第 " + range + " 位" : "digit " + range;
}

/** Returns the complete code of one field, or an empty string while it is missing. */
export function pnCode(pn: string, field: PnField): string {
    const code = pn.slice(field.start, field.start + field.length);
    return code.length === field.length && /^\d+$/.test(code) ? code : "";
}

/** Replaces one field and marks the digits which are still missing with underscores. */
export function withPnCode(pn: string, field: PnField, code: string): string {
    const padded = (pn + "_".repeat(PN_DIGITS)).slice(0, PN_DIGITS);
    return padded.slice(0, field.start) + code + padded.slice(field.start + field.length);
}
