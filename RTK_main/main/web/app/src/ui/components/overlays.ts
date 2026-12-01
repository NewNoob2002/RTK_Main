// 浮层兼容 Safari 12，显式管理焦点与关闭行为。
import { Lifecycle } from "../../core/lifecycle";
import { h } from "../dom";
import { button } from "./controls";
import { controlId, listen, type Component } from "./shared";

interface Modal extends Component<HTMLDivElement> {
    id: string;
    open(trigger?: HTMLElement): void;
    close(): void;
}
const FOCUSABLE = 'a[href],button,input,select,textarea,[tabindex]';

/** Builds the shared modal surface with a focus trap and focus restoration. */
function modal(options: { title: string; body: Node; actions?: Node; kind: "dialog" | "drawer";
    initial: HTMLElement; onClose?: () => void }): Modal {
    const heading = h("h2", { text: options.title, attrs: { id: controlId() } });
    const panel = h("section", { attrs: {
        class: "modal-panel", role: "dialog", "aria-modal": "true", "aria-labelledby": heading.id, tabindex: -1,
        id: controlId(),
    } }, [heading, options.body, options.actions]);
    const el = h("div", { attrs: { class: "modal " + options.kind, hidden: true } }, [panel]);
    const scope = new Lifecycle();
    let showing: Lifecycle | undefined;
    let trigger: HTMLElement | undefined;

    /** Releases open-state listeners before returning focus to the opener. */
    function close(): void {
        if (!showing) return;
        showing.dispose();
        showing = undefined;
        el.hidden = true;
        if (trigger?.isConnected) trigger.focus();
        trigger = undefined;
        options.onClose?.();
    }

    /** Lists the enabled, rendered tab stops inside the active modal. */
    function stops(): HTMLElement[] {
        return Array.from(panel.querySelectorAll<HTMLElement>(FOCUSABLE)).filter((node) =>
            node.tabIndex >= 0 && !node.matches(":disabled") && !node.closest("[hidden]") &&
            getComputedStyle(node).visibility !== "hidden" && getComputedStyle(node).display !== "none");
    }

    /** Wraps keyboard focus or closes the active modal on Escape. */
    function handleKey(event: Event): void {
        if (!(event instanceof KeyboardEvent) || event.defaultPrevented) return;
        if (event.key === "Escape") {
            event.preventDefault();
            close();
        } else if (event.key === "Tab") {
            const items = stops();
            const index = items.indexOf(document.activeElement as HTMLElement);
            if (index < 0 || (event.shiftKey ? index === 0 : index === items.length - 1)) {
                event.preventDefault();
                (items[event.shiftKey ? items.length - 1 : 0] ?? panel).focus();
            }
        }
    }

    /** Opens the modal and moves focus to the safe initial action. */
    function open(opener?: HTMLElement): void {
        if (showing) return;
        trigger = opener ?? (document.activeElement instanceof HTMLElement ? document.activeElement : undefined);
        showing = new Lifecycle();
        el.hidden = false;
        const previousOverflow = document.body.style.overflow;
        document.body.style.overflow = "hidden";
        showing.add(() => { document.body.style.overflow = previousOverflow; });
        listen(showing, document, "keydown", handleKey);
        listen(showing, document, "focusin", (event) => {
            if (event.target instanceof Node && !panel.contains(event.target)) (stops()[0] ?? panel).focus();
        });
        options.initial.focus();
    }
    if (options.kind === "drawer") listen(scope, el, "click", (event) => {
        if (event.target === el) close();
    });
    scope.add(close);
    return { el, id: panel.id, open, close, destroy: () => scope.dispose() };
}

/** Builds a confirmation dialog with Cancel as the initial focus target. */
export function dialog(options: { title: string; description: string; cancel: string; confirm: string;
    danger?: boolean; onConfirm: () => void }): Modal {
    const cancel = button({ label: options.cancel, onClick: () => result.close() });
    const confirm = button({ label: options.confirm, variant: options.danger ? "danger" : "primary",
        onClick: () => { result.close(); options.onConfirm(); } });
    const description = h("p", { text: options.description, attrs: { id: controlId() } });
    const result = modal({ title: options.title, body: description, kind: "dialog", initial: cancel.el,
        actions: h("div", { attrs: { class: "modal-actions" } }, [cancel.el, confirm.el]) });
    result.el.querySelector('[role="dialog"]')?.setAttribute("aria-describedby", description.id);
    return { ...result, destroy: () => { result.destroy?.(); cancel.destroy(); confirm.destroy(); } };
}

/** Builds a modal drawer with an accessible close action. */
export function drawer(options: { title: string; close: string; body: Node; onClose?: () => void }): Modal {
    const closeAction = button({ label: options.close, icon: "x", iconOnly: true, variant: "ghost",
        onClick: () => result.close() });
    closeAction.el.classList.add("drawer-close");
    const body = h("div", {}, [closeAction.el, options.body]);
    const result = modal({ title: options.title, body, kind: "drawer", initial: closeAction.el, onClose: options.onClose });
    return { ...result, destroy: () => { result.destroy?.(); closeAction.destroy(); } };
}

/** Supplies supplemental help on hover, focus, or an explicit touch activation. */
export function tooltip(options: { label: string; description: string }): Component {
    const scope = new Lifecycle();
    const content = h("span", { text: options.description, attrs: {
        class: "tooltip-copy", role: "tooltip", id: controlId(), hidden: true,
    } });
    let expanded = false;
    const trigger = button({ label: options.label, icon: "circle-question-mark", iconOnly: true, variant: "ghost",
        onClick: () => { expanded = !expanded; show(expanded); } });
    const el = h("span", { attrs: { class: "tooltip" } }, [trigger.el, content]);
    /** Toggles the anchored overlay and keeps it within the viewport horizontally. */
    function show(visible: boolean): void {
        content.hidden = !visible;
        if (visible) {
            content.style.left = "0";
            const bounds = content.getBoundingClientRect();
            const overflow = bounds.right - document.documentElement.clientWidth;
            content.style.left = (bounds.left < 0 ? -bounds.left : -Math.max(0, overflow)) + "px";
        }
        trigger.el.setAttribute("aria-expanded", String(visible));
    }
    trigger.el.setAttribute("aria-describedby", content.id);
    trigger.el.setAttribute("aria-controls", content.id);
    show(false);
    listen(scope, el, "mouseenter", () => show(true));
    listen(scope, el, "mouseleave", () => { if (!expanded && document.activeElement !== trigger.el) show(false); });
    listen(scope, trigger.el, "focus", () => show(true));
    listen(scope, trigger.el, "blur", () => { expanded = false; show(false); });
    listen(scope, trigger.el, "keydown", (event) => {
        if (event instanceof KeyboardEvent && event.key === "Escape" && !content.hidden) {
            event.preventDefault();
            expanded = false;
            show(false);
        }
    });
    scope.add(trigger.destroy);
    return { el, destroy: () => scope.dispose() };
}
