// 导航链接保留原生 Hash 行为，页签另提供方向键操作与计数角标。
import { Lifecycle } from "../../core/lifecycle";
import { h } from "../dom";
import { icon, type IconName } from "../icons";
import { button, type Choice } from "./controls";
import { controlId, listen, type Component } from "./shared";

export interface NavItem { path: string; label: string; icon: IconName; }
export interface NavGroup { label: string; items: readonly NavItem[]; }

/** Builds a hash link with a visible label at wide sizes and an accessible name at all sizes. */
function navLink(item: NavItem, active: string, tooltips: boolean): HTMLAnchorElement {
    return h("a", { attrs: {
        href: "#/" + item.path, class: "nav-link", "aria-current": item.path === active ? "page" : undefined,
        "aria-label": item.label, title: tooltips ? item.label : undefined,
    } }, [icon(item.icon), h("span", { text: item.label })]);
}

/** Builds grouped device navigation for the desktop sidebar or mobile drawer. */
export function sidebar(label: string, groups: readonly NavGroup[], active: string): Component<HTMLElement> {
    return { el: h("nav", { attrs: { class: "sidebar-nav", "aria-label": label } },
        groups.filter((group) => group.items.length > 0).map((group) => {
            const id = controlId();
            return h("div", { attrs: { class: "nav-group", role: "group", "aria-labelledby": id } }, [
                h("h2", { text: group.label, attrs: { id } }),
                ...group.items.map((item) => navLink(item, active, true)),
            ]);
        })) };
}

/** Builds compact bottom navigation with a More button for the mobile drawer. */
export function bottomTabs(options: { label: string; items: readonly NavItem[]; active: string;
    more: string; onMore: () => void; drawerId: string }): Component<HTMLElement> {
    const more = button({ label: options.more, icon: "ellipsis", variant: "ghost", onClick: options.onMore });
    more.el.classList.add("nav-link");
    more.el.setAttribute("aria-haspopup", "dialog");
    more.el.setAttribute("aria-controls", options.drawerId);
    more.el.setAttribute("aria-expanded", "false");
    return { el: h("nav", { attrs: { class: "bottom-tabs", "aria-label": options.label } }, [
        ...options.items.map((item) => navLink(item, options.active, false)), more.el,
    ]), destroy: more.destroy };
}

export type TabChoice = Choice & { panel: HTMLElement; count?: number };

export interface TabsComponent extends Required<Component<HTMLDivElement, string>> {
    setCount(value: string, count: number | undefined): void;
}

/** Builds an underline tab list with optional counts and automatically activated roving focus. */
export function tabs(options: { label: string; choices: readonly TabChoice[]; value: string;
    onChange?: (value: string) => void }): TabsComponent {
    const scope = new Lifecycle();
    const enabled = options.choices.filter((choice) => !choice.disabled);
    const list = h("div", { attrs: { class: "tab-list", role: "tablist", "aria-label": options.label } });
    const el = h("div", { attrs: { class: "tabs" } }, [list]);
    const counts = new Map<string, HTMLSpanElement>();
    const controls = options.choices.map((choice) => {
        const badge = h("span", {
            text: choice.count === undefined ? "" : String(choice.count),
            attrs: { class: "tab-count", hidden: choice.count === undefined },
        });
        counts.set(choice.value, badge);
        const tab = h("button", { attrs: {
            class: "button button-ghost tab-btn", type: "button", role: "tab", id: controlId(),
            "aria-controls": choice.panel.id || (choice.panel.id = controlId()), disabled: choice.disabled,
        } }, [choice.label, badge]);
        choice.panel.setAttribute("role", "tabpanel");
        choice.panel.setAttribute("aria-labelledby", tab.id);
        choice.panel.tabIndex = 0;
        list.appendChild(tab);
        el.appendChild(choice.panel);
        listen(scope, tab, "click", () => activate(choice));
        listen(scope, tab, "keydown", (event) => {
            if (!(event instanceof KeyboardEvent)) return;
            const index = enabled.indexOf(choice);
            let next: TabChoice | undefined;
            switch (event.key) {
                case "ArrowRight": next = enabled[(index + 1) % enabled.length]; break;
                case "ArrowLeft": next = enabled[(index + enabled.length - 1) % enabled.length]; break;
                case "Home": next = enabled[0]; break;
                case "End": next = enabled[enabled.length - 1]; break;
                default: return;
            }
            if (!next) return;
            event.preventDefault();
            activate(next);
            controls[options.choices.indexOf(next)]?.focus();
        });
        return tab;
    });
    /** Reflects the selected tab in keyboard focus and panel visibility. */
    function update(value: string): void {
        const selected = enabled.find((choice) => choice.value === value) ?? enabled[0];
        options.choices.forEach((choice, i) => {
            const active = choice === selected;
            const tab = controls[i]!;
            tab.tabIndex = active ? 0 : -1;
            tab.setAttribute("aria-selected", String(active));
            choice.panel.hidden = !active;
        });
    }
    /** Updates an optional tab count pill in place. */
    function setCount(value: string, count: number | undefined): void {
        const node = counts.get(value);
        if (!node) return;
        node.hidden = count === undefined;
        const text = count === undefined ? "" : String(count);
        if (node.textContent !== text) node.textContent = text;
    }
    /** Selects and reports the newly activated tab. */
    function activate(choice: TabChoice): void {
        if (choice.disabled) return;
        update(choice.value);
        options.onChange?.(choice.value);
    }
    update(options.value);
    return { el, update, setCount, destroy: () => scope.dispose() };
}
