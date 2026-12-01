import type { Language } from "../core/store";
import { en, type MessageKey } from "./en";
import { zh as authoredZh } from "./zh";

declare const RTK_INLINE_ZH: boolean;
declare const RTK_ZH_VALUES: string;

/** Reuses the English dictionary's key order in the production bundle. */
function compactZh(packed: string): typeof authoredZh {
    const dictionary: Record<string, string> = {};
    const values = packed.split("\0");
    Object.keys(en).forEach((key, index) => { dictionary[key] = values[index]!; });
    return dictionary as typeof authoredZh;
}

const zh = typeof RTK_INLINE_ZH !== "undefined" && RTK_INLINE_ZH ? compactZh(RTK_ZH_VALUES) : authoredZh;

/** Chooses the first-run locale from the browser's language preference. */
export function preferredLanguage(browserLanguage: string): Language {
    return browserLanguage.toLowerCase().startsWith("zh") ? "zh" : "en";
}

/** Returns the localized interface text for a declared key. */
export function t(lang: Language, key: MessageKey): string {
    return (lang === "zh" ? zh : en)[key];
}
