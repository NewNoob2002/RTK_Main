// P4 页面占位，系统页只提供浏览器本地偏好。
import type { Lifecycle } from "../core/lifecycle";
import type { Route } from "../core/router";
import type { Language, Store } from "../core/store";
import { t } from "../i18n";
import { button } from "../ui/components/controls";
import { card, emptyState } from "../ui/components/display";
import { h } from "../ui/dom";
import { languagePicker, themePicker } from "../ui/preferences";
import { OVERVIEW_CARDS } from "./overview";

const HELP = {
    gnss: "gnssHelp", satellites: "satellitesHelp", position: "positionHelp", output: "outputHelp", network: "networkHelp",
    ntrip: "ntripHelp", bluetooth: "bluetoothHelp", diagnostics: "diagnosticsHelp", firmware: "firmwareHelp",
    system: "systemHelp", "system/factory": "factoryHelp",
} as const;

/** Mounts a placeholder or the shared unsupported view with no device requests. */
export function placeholder(route: Exclude<Route, "overview">, supported: boolean, store: Store, lang: Language,
    scope: Lifecycle, announce: (result: string) => void): HTMLElement {
    const empty = emptyState({ lang, title: t(lang, supported ? "comingSoon" : "unsupported"),
        description: t(lang, supported ? HELP[route] : "unsupportedHelp") });
    const el = h("div", { attrs: { class: "page-stack" } }, [empty.el]);
    if (!supported || route !== "system") return el;

    const theme = themePicker(store, lang);
    const language = languagePicker(store, lang);
    const result = h("p", { attrs: { class: "muted", hidden: true } });
    const reset = button({ label: t(lang, "resetCards"), icon: "refresh-cw", onClick: () => {
        for (const id of OVERVIEW_CARDS) store.setCard(id);
        const message = t(lang, "cardsReset");
        result.textContent = message;
        result.hidden = false;
        announce(message);
    } });
    for (const component of [theme, language, reset]) scope.add(component.destroy);
    scope.add(store.subscribe("ui", (ui) => theme.update({ value: ui.theme })));
    const display = card({ title: t(lang, "preferences"), icon: "monitor",
        body: h("div", { attrs: { class: "preferences" } }, [theme.el, language.el, reset.el, result]) });
    el.insertBefore(display.el, empty.el);
    el.appendChild(h("a", { text: t(lang, "factory"), attrs: { class: "button maintenance-link", href: "#/system/factory" } }));
    return el;
}
