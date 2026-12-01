// 页头与 System 共用显示偏好控件。
import { isTheme, type Language, type Store } from "../core/store";
import { t } from "../i18n";
import { select } from "./components/controls";

/** Builds the Light, Dark and System theme picker. */
export function themePicker(store: Store, lang: Language, compact = false) {
    return select({ label: t(lang, "theme"), compact: compact ? { light: "sun", dark: "moon", system: "monitor" } : undefined,
        choices: [
            { value: "light", label: t(lang, "light") },
            { value: "dark", label: t(lang, "dark") },
            { value: "system", label: t(lang, "systemTheme") },
        ], value: store.get("ui").theme,
        onChange: (value) => { if (isTheme(value)) store.setTheme(value); },
    });
}

/** Builds the shared interface language picker. */
export function languagePicker(store: Store, lang: Language) {
    return select({ label: t(lang, "language"), choices: [
        { value: "en", label: t(lang, "english") }, { value: "zh", label: t(lang, "chinese") },
    ], value: lang, onChange: (value) => { if (value === "en" || value === "zh") store.setLanguage(value); } });
}
