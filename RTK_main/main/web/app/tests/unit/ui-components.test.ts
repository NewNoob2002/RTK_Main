// @vitest-environment happy-dom
import { afterEach, expect, it, vi } from "vitest";
import { Store } from "../../src/core/store";
import { en, enGallery } from "../../src/i18n/en";
import { zh, zhGallery } from "../../src/i18n/zh";
import { checkbox, segmentedControl, stepper, toggleSwitch } from "../../src/ui/components/controls";
import { card, saveState, table } from "../../src/ui/components/display";
import { alert, toast } from "../../src/ui/components/feedback";
import { dialog } from "../../src/ui/components/overlays";
import { h } from "../../src/ui/dom";
import { icon, type IconName } from "../../src/ui/icons";
import { gateState } from "../../src/ui/receiver-status";
import { ManualClock } from "../fixtures/manual-clock";

afterEach(() => { document.body.textContent = ""; });

/** Dispatches a bubbling key event so modal-level listeners see it. */
function key(target: Element, key: string, shiftKey = false): void {
    target.dispatchEvent(new KeyboardEvent("keydown", { key, shiftKey, bubbles: true, cancelable: true }));
}

it("focuses Cancel first, wraps both ways, and restores the opener on Esc or destroy", () => {
    const onConfirm = vi.fn();
    const modal = dialog({ title: "Confirm action", description: "Receiver restarts", cancel: "Cancel",
        confirm: "Confirm", onConfirm });
    const trigger = h("button", { text: "Open" });
    document.body.append(trigger, modal.el);
    const [cancel, confirm] = Array.from(modal.el.querySelectorAll("button"));
    trigger.focus();
    modal.open(trigger);
    expect(document.activeElement).toBe(cancel);
    key(cancel!, "Tab", true);
    expect(document.activeElement).toBe(confirm);
    key(confirm!, "Tab");
    expect(document.activeElement).toBe(cancel);
    key(cancel!, "Escape");
    expect(modal.el.hidden).toBe(true);
    expect(document.activeElement).toBe(trigger);
    expect(onConfirm).not.toHaveBeenCalled();
    modal.open(trigger);
    confirm!.click();
    expect(onConfirm).toHaveBeenCalledOnce();
    expect(document.activeElement).toBe(trigger);
    modal.open(trigger);
    modal.destroy?.();
    expect(document.body.style.overflow).toBe("");
    expect(document.activeElement).toBe(trigger);
});

it("evicts toasts FIFO with three entries, expires success at 3 s and error at 4.5 s, and clears timers", () => {
    const clock = new ManualClock();
    const queue = toast(clock);
    queue.update({ text: "First" });
    queue.update({ text: "Second", error: true });
    queue.update({ text: "Third" });
    queue.update({ text: "Fourth" });
    expect(Array.from(queue.el.children, (el) => el.textContent)).toEqual(["Second", "Third", "Fourth"]);
    expect(clock.count).toBe(3);
    clock.advance(2999);
    expect(queue.el.childElementCount).toBe(3);
    clock.advance(1);
    expect(queue.el.childElementCount).toBe(1);
    expect(queue.el.firstElementChild?.getAttribute("role")).toBe("alert");
    clock.advance(1499);
    expect(queue.el.textContent).toBe("Second");
    clock.advance(1);
    expect(queue.el.childElementCount).toBe(0);
    queue.update({ text: "Fifth" });
    expect(queue.el.firstElementChild?.getAttribute("role")).toBe("status");
    queue.destroy();
    expect(clock.count).toBe(0);
});

it("coalesces Stepper clicks for 700 ms, validates input and cancels disabled or destroyed edits", () => {
    const clock = new ManualClock();
    const onCommit = vi.fn();
    const control = stepper({ label: "Elevation", value: 5, min: 0, max: 8, decrease: "Decrease", increase: "Increase",
        rangeError: "Out of range", clock, onCommit });
    const plus = control.el.querySelector<HTMLButtonElement>('[aria-label="Increase"]')!;
    const editable = control.el.querySelector("input")!;
    plus.click();
    clock.advance(699);
    plus.click();
    plus.click();
    plus.click();
    clock.advance(699);
    expect(onCommit).not.toHaveBeenCalled();
    clock.advance(1);
    expect(onCommit).toHaveBeenCalledExactlyOnceWith(8);
    editable.value = "1.5";
    editable.dispatchEvent(new Event("input"));
    expect(editable.getAttribute("aria-invalid")).toBe("true");
    expect(control.el.querySelector(".field-error")?.textContent).toBe("Out of range");
    expect(clock.count).toBe(0);
    editable.value = "3";
    editable.dispatchEvent(new Event("input"));
    control.update({ value: 5, readonly: true });
    expect(editable.readOnly).toBe(true);
    expect(plus.disabled).toBe(true);
    expect(clock.count).toBe(0);
    control.update({ value: 5 });
    plus.click();
    control.destroy();
    expect(clock.count).toBe(0);
    plus.click();
    expect(clock.count).toBe(0);
});

it("remembers, restores and resets a collapsible card using the UI store", () => {
    const preferences = new Map<string, string>();
    const store = new Store({ get: (key) => preferences.get(key) ?? null,
        set: (key, value) => { preferences.set(key, value); }, remove: (key) => { preferences.delete(key); } });
    const options = { title: "Example", body: h("p"), memory: { store, id: "example" } };
    const first = card(options);
    const trigger = first.el.querySelector("button")!;
    expect(trigger.getAttribute("aria-expanded")).toBe("true");
    trigger.click();
    expect(preferences.get("rtk.card.example")).toBe("0");
    first.destroy?.();
    trigger.click();
    expect(store.cardOpen("example", true)).toBe(false);
    const second = card(options);
    const restored = second.el.querySelector("button")!;
    expect(restored.getAttribute("aria-expanded")).toBe("false");
    store.setCard("example");
    expect(restored.getAttribute("aria-expanded")).toBe("true");
    expect(preferences.size).toBe(0);
    second.destroy?.();
    expect(store.subscriptionCount).toBe(0);
});

it("retains a semantic table and inline narrow-screen labels for each cell", () => {
    const view = table({ label: "Satellites", columns: ["SVID", "Band"], rows: [["03", "L1"]], empty: "None" });
    expect(view.el.querySelector("table")?.getAttribute("aria-label")).toBe("Satellites");
    expect(view.el.querySelectorAll('th[scope="col"]')).toHaveLength(2);
    expect(Array.from(view.el.querySelectorAll(".cell-label"), (el) => el.textContent)).toEqual(["SVID", "Band"]);
    expect(view.el.querySelector("td")?.textContent).toBe("SVID03");
});

it("provides the 20 approved icons and Bluetooth as decorative currentColor SVGs", () => {
    const names: IconName[] = ["layout-dashboard", "satellite", "radio", "wifi", "settings", "wrench", "upload",
        "download", "bluetooth", "shield-check", "circle-question-mark", "menu", "x", "chevron-down", "refresh-cw", "check",
        "triangle-exclamation-point", "circle-exclamation-point", "sun", "moon", "monitor"];
    const shapes = names.map((name) => Array.from(icon(name).children, (shape) =>
        [shape.localName, Array.from(shape.attributes, ({ name, value }) => [name, value])]));
    expect(new Set(shapes.map((shape) => JSON.stringify(shape))).size).toBe(21);
    for (const name of names) {
        const svg = icon(name);
        expect(svg.namespaceURI).toBe("http://www.w3.org/2000/svg");
        expect(svg.getAttribute("aria-hidden")).toBe("true");
        expect(svg.getAttribute("stroke")).toBe("currentColor");
        expect(svg.childElementCount).toBeGreaterThan(0);
    }
});

it("covers every English key in Chinese, including development-only copy", () => {
    for (const [english, chinese] of [[en, zh], [enGallery, zhGallery]] as const) {
        expect(Object.keys(chinese).sort()).toEqual(Object.keys(english).sort());
        expect(Object.values(chinese).every((value) => value.trim().length > 0)).toBe(true);
    }
});

it("derives GGA gate state from confirmed configuration and the entire GNSS group", () => {
    const settings = { "gnss.gga_gate.enabled": true, "gnss.gga_gate.min_sats": 8 };
    expect(gateState({}, undefined)).toBe("unavailable");
    expect(gateState({ "gnss.gga_gate.enabled": false }, undefined)).toBe("gateOff");
    expect(gateState(settings, { fix: "fixed", sats: 8 })).toBe("gatePassing");
    expect(gateState(settings, { fix: "fixed", sats: 7 })).toBe("gateHolding");
    expect(gateState(settings, { fix: "none", sats: 12 })).toBe("gateHolding");
    expect(gateState(settings, { fix: "fixed" })).toBe("gateHolding");
    expect(gateState({ "gnss.gga_gate.enabled": true }, { fix: "fixed", sats: 8 })).toBe("unavailable");
});

it("keeps switch semantics in sync and confines pending to that control", () => {
    const onSwitch = vi.fn();
    const onCheckbox = vi.fn();
    const control = toggleSwitch({ label: "Gate", checked: false, onChange: onSwitch });
    const adjacent = checkbox({ label: "GPS", checked: false, onChange: onCheckbox });
    document.body.append(control.el, adjacent.el);
    const toggle = control.el.querySelector<HTMLInputElement>('input[role="switch"]')!;
    expect(toggle.getAttribute("aria-checked")).toBe("false");
    toggle.click();
    expect(toggle.getAttribute("aria-checked")).toBe("true");
    expect(onSwitch).toHaveBeenCalledExactlyOnceWith(true);
    control.update({ checked: true, pending: true });
    expect(control.el.dataset.control).toBe("pending");
    expect(control.el.getAttribute("aria-busy")).toBe("true");
    expect(toggle.disabled).toBe(true);
    toggle.click();
    expect(onSwitch).toHaveBeenCalledOnce();
    const neighbor = adjacent.el.querySelector("input")!;
    expect(neighbor.disabled).toBe(false);
    neighbor.click();
    expect(onCheckbox).toHaveBeenCalledExactlyOnceWith(true);
    control.update({ checked: false });
    expect(toggle.getAttribute("aria-checked")).toBe("false");
    expect(toggle.disabled).toBe(false);
    control.destroy();
    adjacent.destroy();
});

it("keeps disabled segment options unavailable through group updates", () => {
    const onChange = vi.fn();
    const group = segmentedControl({ label: "Rate", value: "1", onChange, choices: [
        { value: "1", label: "1 Hz" }, { value: "5", label: "5 Hz" }, { value: "10", label: "10 Hz", disabled: true },
    ] });
    document.body.appendChild(group.el);
    expect(group.el.getAttribute("role")).toBe("radiogroup");
    expect(group.el.getAttribute("aria-label")).toBe("Rate");
    const [one, five, ten] = Array.from(group.el.querySelectorAll("input"));
    expect(one!.checked).toBe(true);
    expect(ten!.disabled).toBe(true);
    ten!.click();
    expect(onChange).not.toHaveBeenCalled();
    five!.click();
    expect(onChange).toHaveBeenCalledExactlyOnceWith("5");
    expect(five!.checked).toBe(true);
    group.update({ value: "5", pending: true });
    expect([one!.disabled, five!.disabled, ten!.disabled]).toEqual([true, true, true]);
    group.update({ value: "1" });
    expect([one!.disabled, five!.disabled, ten!.disabled]).toEqual([false, false, true]);
    expect(one!.checked).toBe(true);
    group.destroy();
});

it("updates SaveState in place with five distinct shapes and fresh partial results", () => {
    const view = saveState({ lang: "en", kind: "unsaved" });
    const badge = view.el.querySelector<HTMLElement>(".badge")!;
    const details = view.el.querySelector<HTMLElement>(".save-details")!;
    const kinds = ["unsaved", "saving", "saved", "partial", "saveFailed"] as const;
    const shapes = new Set<string | undefined>();
    for (const kind of kinds) {
        view.update({ lang: "en", kind, applied: ["A"], failedUnknown: ["B"], notRun: ["C"] });
        expect(view.el.querySelector(".badge")).toBe(badge);
        expect(badge.textContent).toBe(en[kind]);
        shapes.add(badge.dataset.shape);
        if (kind === "partial") {
            expect(details.hidden).toBe(false);
            expect(Array.from(details.querySelectorAll("li"), (item) => item.textContent)).toEqual(["A", "B", "C"]);
            view.update({ lang: "en", kind, applied: ["D"] });
            expect(Array.from(details.querySelectorAll("li"), (item) => item.textContent)).toEqual(["D"]);
        } else {
            expect(details.hidden).toBe(true);
            expect(details.childElementCount).toBe(0);
        }
    }
    expect(shapes.size).toBe(kinds.length);
});

it("replaces the alert glyph when its semantic tone changes", () => {
    const view = alert({ title: "Status" });
    const icons = {
        neutral: "monitor", primary: "check", info: "circle-question-mark",
        warn: "triangle-exclamation-point", danger: "circle-exclamation-point",
    } as const;
    for (const tone of ["neutral", "primary", "info", "warn", "danger"] as const) {
        view.update({ title: "Status", tone });
        expect(view.el.querySelectorAll("svg")).toHaveLength(1);
        expect(view.el.querySelector("svg")?.isEqualNode(icon(icons[tone]))).toBe(true);
        expect(view.el.dataset.tone).toBe(tone);
    }
});
