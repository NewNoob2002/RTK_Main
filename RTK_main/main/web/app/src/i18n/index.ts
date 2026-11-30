import type { Language } from "../core/store";
import { en, type MessageKey } from "./en";
import { zh } from "./zh";

/** Chooses the first-run locale from the browser's language preference. */
export function preferredLanguage(browserLanguage: string): Language {
    return browserLanguage.toLowerCase().startsWith("zh") ? "zh" : "en";
}

/** Returns the localized interface text for a declared key. */
export function t(lang: Language, key: MessageKey): string {
    return (lang === "zh" ? zh : en)[key];
}
