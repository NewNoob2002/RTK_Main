// 预设仅产生设备目录允许的周期变更，并保留跳过项供确认。
import { catalogPeriods } from "../core/caps";
import type { Catalog, Request } from "../core/protocol";

/** Selects the greatest eligible positive period or an explicitly requested Off. */
export function filterPreset(catalog: Catalog, desiredMs: Readonly<Record<string, number>>):
    { requests: Request[]; skipped: string[] } {
    const requests: Request[] = [];
    const skipped: string[] = [];
    for (const [name, desired] of Object.entries(desiredMs)) {
        const upperName = name.toUpperCase();
        let selected = -1;
        for (const option of catalogPeriods(catalog, upperName)) {
            if (desired === 0 ? option === 0 : option > 0 && option <= desired && option > selected) {
                selected = option;
            }
        }
        if (selected === -1) skipped.push(name);
        else requests.push({ t: "set", key: "gnss.out." + upperName.toLowerCase(), value: String(selected / 1000) });
    }
    return { requests, skipped };
}

/** Produces reset commands only for rows that differ from their defaults. */
export function restoreOutputDefaults(catalog: Catalog): Request[] {
    return Object.entries(catalog.rows).filter(([, row]) => row[0] !== -1 && row[0] !== row[1])
        .map(([name]) => ({ t: "set", key: "gnss.out." + name.toLowerCase(), value: "default" }));
}
