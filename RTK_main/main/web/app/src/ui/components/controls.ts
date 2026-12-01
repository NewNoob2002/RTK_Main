// 原生表单控件，pending 仅锁定当前控件。
import { Lifecycle, type Clock } from "../../core/lifecycle";
import { h } from "../dom";
import { icon, type IconName } from "../icons";
import { controlId, controlState, listen, type Component, type ControlState } from "./shared";

type ButtonState = ControlState & { loading?: boolean };
interface ButtonOptions extends ButtonState {
    label: string;
    variant?: "primary" | "secondary" | "ghost" | "danger";
    icon?: IconName;
    iconOnly?: boolean;
    onClick?: () => void;
}

/** Creates a labeled action with optional loading feedback. */
export function button(options: ButtonOptions): Required<Component<HTMLButtonElement, ButtonState>> {
    const scope = new Lifecycle();
    const glyph = options.icon && icon(options.icon);
    const spinner = h("span", { attrs: { class: "spinner", "aria-hidden": "true", hidden: true } });
    const el = h("button", { attrs: {
        type: "button", class: "button button-" + (options.variant ?? "secondary") +
            (options.iconOnly ? " button-icon" : ""), "aria-label": options.iconOnly ? options.label : undefined,
    } }, [spinner, glyph, !options.iconOnly && options.label]);
    if (options.onClick) listen(scope, el, "click", options.onClick);
    /** Updates the spinner and disables unavailable actions. */
    function update(state: ButtonState): void {
        const waiting = Boolean(state.loading || state.pending);
        spinner.hidden = !waiting;
        if (glyph) glyph.style.display = waiting ? "none" : "";
        controlState(el, { ...state, pending: waiting }, [el]);
    }
    update(options);
    return { el, update, destroy: () => scope.dispose() };
}

interface FieldContent {
    label: string;
    unit?: string;
    hint?: string;
    error?: string;
}
interface FieldState extends ControlState { value: string; error?: string; }
export interface Choice { value: string; label: string; disabled?: boolean; }

/** Associates a native control with its label, suffix and descriptive text. */
function field(control: HTMLInputElement | HTMLSelectElement, options: FieldContent,
    body: HTMLElement = control) {
    control.id = controlId();
    const hint = h("small", { text: options.hint, attrs: { id: controlId(), class: "muted", hidden: !options.hint } });
    const error = h("small", { attrs: { id: controlId(), class: "field-error" } });
    const el = h("div", { attrs: { class: "field" } }, [
        h("label", { text: options.label, attrs: { for: control.id } }),
        h("div", { attrs: { class: "field-body" } }, [body,
            options.unit && h("span", { text: options.unit, attrs: { class: "muted" } })]),
        hint, error,
    ]);
    /** Keeps the validation message and accessible description in sync. */
    function showError(message?: string): void {
        error.textContent = message ?? "";
        error.hidden = !message;
        control.setAttribute("aria-invalid", String(Boolean(message)));
        const descriptions = [options.hint && hint.id, message && error.id].filter(Boolean);
        if (descriptions.length) control.setAttribute("aria-describedby", descriptions.join(" "));
        else control.removeAttribute("aria-describedby");
    }
    showError(options.error);
    return { el, showError };
}

/** Builds a text control that emits native change events as string values. */
export function input(options: FieldContent & FieldState & {
    type?: "text" | "password" | "number"; onChange?: (value: string) => void;
}): Required<Component<HTMLDivElement, FieldState>> {
    const scope = new Lifecycle();
    const control = h("input", { attrs: { type: options.type ?? "text", class: "control" } });
    const { el, showError } = field(control, options);
    listen(scope, control, "change", () => options.onChange?.(control.value));
    /** Synchronizes the value and interaction state. */
    function update(state: FieldState): void {
        if (control.value !== state.value) control.value = state.value;
        showError(state.error);
        controlState(el, state, [control]);
    }
    update(options);
    return { el, update, destroy: () => scope.dispose() };
}

/** Builds a native select with an optional compact icon trigger. */
export function select(options: FieldContent & FieldState & {
    choices: readonly Choice[]; onChange: (value: string) => void; compact?: Readonly<Record<string, IconName>>;
}): Required<Component<HTMLDivElement, FieldState>> {
    const scope = new Lifecycle();
    const control = h("select", { attrs: { class: "control" } }, options.choices.map((choice) =>
        h("option", { text: choice.label, attrs: { value: choice.value, disabled: choice.disabled } })));
    const { el, showError } = field(control, options);
    const icons = Object.entries(options.compact ?? {}).map(([value, name]) => ({ value, glyph: icon(name) }));
    if (icons.length) el.classList.add("field-compact");
    for (const { glyph } of icons) el.appendChild(glyph);
    listen(scope, control, "change", () => options.onChange(control.value));
    /** Synchronizes the selection and interaction state. */
    function update(state: FieldState): void {
        control.value = state.value;
        for (const { value, glyph } of icons) glyph.style.display = value === state.value ? "" : "none";
        showError(state.error);
        controlState(el, state, [control]);
    }
    update(options);
    return { el, update, destroy: () => scope.dispose() };
}

type StepperState = ControlState & { value: number | undefined; error?: string };

/** Coalesces valid changes into a single commit after 700 ms of inactivity. */
export function stepper(options: FieldContent & StepperState & {
    min: number; max: number; decrease: string; increase: string; rangeError: string;
    clock: Clock; onCommit: (value: number) => void;
}): Required<Component<HTMLDivElement, StepperState>> {
    const scope = new Lifecycle();
    const { min, max, clock } = options;
    const control = h("input", { attrs: { type: "number", inputmode: "numeric", class: "control", min, max, step: 1 } });
    const minus = h("button", { text: "−", attrs: { type: "button", class: "button button-icon", "aria-label": options.decrease } });
    const plus = h("button", { text: "+", attrs: { type: "button", class: "button button-icon", "aria-label": options.increase } });
    const { el, showError } = field(control, options, h("div", { attrs: { class: "stepper" } }, [minus, control, plus]));
    let timer: number | undefined;
    let confirmed: number | undefined;
    /** Clears the trailing commit when editing is interrupted. */
    function cancelCommit(): void {
        if (timer !== undefined) clock.clear(timer);
        timer = undefined;
    }
    /** Validates integer input before scheduling the trailing commit. */
    function scheduleCommit(): void {
        cancelCommit();
        if (control.matches(":disabled") || control.readOnly) return;
        const value = Number(control.value);
        if (!control.value || !Number.isInteger(value) || value < min || value > max) {
            showError(options.rangeError);
            return;
        }
        showError();
        timer = clock.set(700, () => {
            timer = undefined;
            if (!control.matches(":disabled") && !control.readOnly && value !== confirmed) options.onCommit(value);
        });
    }
    /** Applies a bounded single increment or decrement. */
    function bump(delta: number): void {
        const current = control.value === "" ? confirmed ?? min : Number(control.value);
        control.value = String(Math.min(max, Math.max(min, Math.round(current) + delta)));
        scheduleCommit();
    }
    listen(scope, minus, "click", () => bump(-1));
    listen(scope, plus, "click", () => bump(1));
    listen(scope, control, "input", scheduleCommit);
    listen(scope, control, "keydown", (event) => {
        if (!(event instanceof KeyboardEvent) || event.key !== "Enter") return;
        event.preventDefault();
        scheduleCommit();
    });
    scope.add(cancelCommit);
    /** Retains an in-progress edit unless the control becomes unavailable. */
    function update(state: StepperState): void {
        confirmed = state.value;
        controlState(el, state, [control, minus, plus]);
        if (state.disabled || state.readonly || state.pending) cancelCommit();
        if (timer === undefined) control.value = state.value === undefined ? "" : String(state.value);
        showError(state.error);
    }
    update(options);
    return { el, update, destroy: () => scope.dispose() };
}

type ToggleState = ControlState & { checked: boolean };
type ToggleOptions = ToggleState & { label: string; onChange: (checked: boolean) => void };

/** Shares native checkbox behavior across checkbox and switch presentations. */
function toggle(options: ToggleOptions, asSwitch: boolean): Required<Component<HTMLLabelElement, ToggleState>> {
    const scope = new Lifecycle();
    const control = h("input", { attrs: { type: "checkbox", role: asSwitch ? "switch" : undefined } });
    const el = h("label", { attrs: { class: asSwitch ? "toggle toggle-switch" : "toggle" } }, [
        control, h("span", { attrs: { class: "toggle-mark", "aria-hidden": "true" } }, [icon("check")]), options.label,
    ]);
    /** Synchronizes the native check state and its switch semantics. */
    function showChecked(checked: boolean): void {
        control.checked = checked;
        if (asSwitch) control.setAttribute("aria-checked", String(checked));
    }
    listen(scope, control, "change", () => {
        showChecked(control.checked);
        options.onChange(control.checked);
    });
    /** Updates the check state and interaction availability. */
    function update(state: ToggleState): void {
        showChecked(state.checked);
        controlState(el, state, [control]);
    }
    update(options);
    return { el, update, destroy: () => scope.dispose() };
}

/** Creates an accessible on/off switch. */
export function toggleSwitch(options: ToggleOptions): Required<Component<HTMLLabelElement, ToggleState>> {
    return toggle(options, true);
}

/** Creates a native checkbox with the shared control states. */
export function checkbox(options: ToggleOptions): Required<Component<HTMLLabelElement, ToggleState>> {
    return toggle(options, false);
}

type SegmentState = ControlState & { value: string };

/** Creates a native radio group styled as a segmented control. */
export function segmentedControl(options: SegmentState & {
    label: string; choices: readonly Choice[]; onChange: (value: string) => void;
}): Required<Component<HTMLDivElement, SegmentState>> {
    const scope = new Lifecycle();
    const name = controlId();
    const controls = options.choices.map(({ value }) => h("input", { attrs: { type: "radio", name, value } }));
    const el = h("div", { attrs: { role: "radiogroup", class: "segmented", "aria-label": options.label } },
        controls.map((control, i) => h("label", {}, [control, h("span", { text: options.choices[i]!.label })])));
    for (const control of controls) listen(scope, control, "change", () => {
        if (control.checked) options.onChange(control.value);
    });
    /** Updates value and whole-group or individual option availability. */
    function update(state: SegmentState): void {
        controlState(el, state, controls);
        controls.forEach((control, i) => {
            control.checked = control.value === state.value;
            if (options.choices[i]!.disabled) control.disabled = true;
        });
    }
    update(options);
    return { el, update, destroy: () => scope.dispose() };
}
