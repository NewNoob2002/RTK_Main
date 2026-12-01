// 控件共用状态与事件清理。
import type { Lifecycle } from "../../core/lifecycle";

export interface Component<E extends HTMLElement = HTMLElement, State = never> {
    el: E;
    update?(state: State): void;
    destroy?(): void;
}

export interface ControlState {
    disabled?: boolean;
    readonly?: boolean;
    pending?: boolean;
}

let nextId = 0;

/** Allocates an ID for the lifetime of the current document. */
export function controlId(): string {
    return "rtk-ui-" + ++nextId;
}

/** Applies consistent visual and native interaction states. */
export function controlState(el: HTMLElement, state: ControlState, controls: readonly
    (HTMLInputElement | HTMLSelectElement | HTMLButtonElement)[]): void {
    el.dataset.control = state.pending ? "pending" : state.readonly ? "readonly" :
        state.disabled ? "disabled" : "ready";
    el.setAttribute("aria-busy", String(Boolean(state.pending)));
    for (const control of controls) {
        const nativeReadOnly = control instanceof HTMLInputElement && !["checkbox", "radio"].includes(control.type);
        control.disabled = Boolean(state.disabled || state.pending || (state.readonly && !nativeReadOnly));
        if (control instanceof HTMLInputElement && nativeReadOnly) control.readOnly = Boolean(state.readonly);
    }
}

/** Registers a listener and its removal in the same lifecycle. */
export function listen(scope: Lifecycle, target: EventTarget, event: string, callback: EventListener): void {
    target.addEventListener(event, callback);
    scope.add(() => target.removeEventListener(event, callback));
}
