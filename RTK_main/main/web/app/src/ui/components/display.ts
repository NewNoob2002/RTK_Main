// 只读状态、状态点文本、可记忆卡片和响应式表格。
import { Lifecycle } from "../../core/lifecycle";
import type { Language, Store } from "../../core/store";
import { t } from "../../i18n";
import { h } from "../dom";
import { icon, type IconName } from "../icons";
import { button } from "./controls";
import { controlId, listen, type Component } from "./shared";

export type Tone = "neutral" | "primary" | "info" | "warn" | "danger";
export type Shape = "dot" | "ring" | "square" | "diamond" | "dash" | "check";
export interface BadgeState { text: string; tone?: Tone; shape?: Shape; }
export type BadgeControl = Required<Pick<Component<HTMLSpanElement, BadgeState>, "el" | "update">>;

/** Shows a status using text, semantic color and a distinct mark. */
export function badge(state: BadgeState): BadgeControl {
    const mark = h("span", { attrs: { class: "badge-mark", "aria-hidden": "true" } }, [icon("check")]);
    const label = h("span");
    const el = h("span", { attrs: { class: "badge" } }, [mark, label]);
    /** Updates the status without replacing the labeled element. */
    function update(next: BadgeState): void {
        el.dataset.tone = next.tone ?? "neutral";
        el.dataset.shape = next.shape ?? "dot";
        if (label.textContent !== next.text) label.textContent = next.text;
    }
    update(state);
    return { el, update };
}

export interface StatusDotState { text: string; tone?: Tone; }

/** Shows a compact inline status dot paired with localized or protocol text. */
export function statusDot(state: StatusDotState):
    Required<Pick<Component<HTMLSpanElement, StatusDotState>, "el" | "update">> {
    const dot = h("span", { attrs: { class: "status-dot", "aria-hidden": "true" } });
    const label = h("span");
    const el = h("span", { attrs: { class: "status-inline" } }, [dot, label]);
    /** Updates both semantic tone and label text in place. */
    function update(next: StatusDotState): void {
        el.dataset.tone = next.tone ?? "neutral";
        if (label.textContent !== next.text) label.textContent = next.text;
    }
    update(state);
    return { el, update };
}

export interface CardMemory { store: Store; id: string; defaultOpen?: boolean; }

/** Builds a static or collapsible card and optionally persists its open state. */
export function card(options: {
    title: string; body: Node; icon?: IconName; meta?: string | Node; actions?: Node; status?: Node;
    footer?: Node; flush?: boolean; memory?: CardMemory;
}): Component<HTMLElement> {
    const scope = new Lifecycle();
    const { memory } = options;
    const headingId = controlId();
    const body = h("div", { attrs: { class: options.flush ? "card-body card-body-flush" : "card-body", id: controlId() } }, [options.body]);
    const title = [options.icon && icon(options.icon), h("span", { text: options.title })];
    const el = h("section", { attrs: { class: "card", "aria-labelledby": headingId, "data-card": memory?.id } });
    const heading = h("h2", { attrs: { id: headingId } });
    const metaNode = typeof options.meta === "string"
        ? h("span", { text: options.meta, attrs: { class: "card-meta" } })
        : options.meta;
    const header = h("div", { attrs: { class: "card-header" } }, [heading, metaNode, options.status, options.actions]);
    const footerEl = options.footer instanceof HTMLElement ? options.footer : undefined;
    if (memory) {
        const toggle = h("button", { attrs: {
            type: "button", class: "card-toggle", "aria-controls": body.id,
        } }, [...title, icon("chevron-down")]);
        heading.appendChild(toggle);
        /** Reads the live card preference, including a layout reset. */
        function sync(): void {
            if (!memory) return;
            const open = memory.store.cardOpen(memory.id, memory.defaultOpen ?? true);
            body.hidden = !open;
            if (footerEl) footerEl.hidden = !open;
            toggle.setAttribute("aria-expanded", String(open));
        }
        listen(scope, toggle, "click", () => {
            memory.store.setCard(memory.id, body.hidden);
        });
        scope.add(memory.store.subscribe("ui", sync));
        sync();
    } else {
        for (const node of title) if (node) heading.appendChild(node);
    }
    el.appendChild(header);
    el.appendChild(body);
    if (options.footer) el.appendChild(options.footer);
    return { el, destroy: () => scope.dispose() };
}

/** Builds a semantic table whose labeled cells reflow into cards on narrow screens. */
export function table(options: { label: string; columns: readonly string[];
    rows: readonly (readonly (string | Node)[])[]; empty: string }): Component {
    const header = h("thead", { attrs: { role: "rowgroup" } }, [h("tr", { attrs: { role: "row" } },
        options.columns.map((name) => h("th", { text: name, attrs: { scope: "col", role: "columnheader" } })))]);
    const rows = options.rows.map((row) => h("tr", { attrs: { role: "row" } },
        options.columns.map((column, index) => h("td", { attrs: { role: "cell" } }, [
            h("span", { text: column, attrs: { class: "cell-label", "aria-hidden": "true" } }),
            h("span", {}, [row[index]]),
        ]))));
    const body = h("tbody", { attrs: { role: "rowgroup" } }, rows);
    const grid = h("table", { attrs: { role: "table", "aria-label": options.label } }, [header, body]);
    return { el: h("div", { attrs: { class: "table" } }, [options.rows.length ? grid : h("p", { text: options.empty, attrs: { class: "muted pb-form-pad" } })]) };
}

/** Renders progress as a native range or an indeterminate progress bar. */
export function progress(options: { text: string; value?: number; max?: number }):
    Required<Pick<Component<HTMLLabelElement, typeof options>, "el" | "update">> {
    const text = h("span");
    const bar = h("progress", { attrs: { class: "visually-hidden" } });
    const fill = h("span");
    const track = h("span", { attrs: { class: "progress-track", "aria-hidden": "true" } }, [fill]);
    const el = h("label", { attrs: { class: "progress" } }, [text, bar, track]);
    /** Updates the caption and the native progress range. */
    function update(state: typeof options): void {
        text.textContent = state.text;
        bar.max = state.max ?? 100;
        if (state.value === undefined) bar.removeAttribute("value");
        else bar.value = state.value;
        track.classList.toggle("progress-indeterminate", state.value === undefined);
        fill.style.width = state.value === undefined ? "" : 100 * bar.value / bar.max + "%";
    }
    update(options);
    return { el, update };
}

type SaveKind = "unsaved" | "saving" | "saved" | "partial" | "saveFailed";

interface SaveStatus {
    lang: Language;
    kind: SaveKind;
    applied?: readonly string[];
    failedUnknown?: readonly string[];
    notRun?: readonly string[];
}

/** Shows one of five save states and the per-item outcomes for partial saves. */
export function saveState(options: SaveStatus):
    Required<Pick<Component<HTMLDivElement, SaveStatus>, "el" | "update">> {
    const appearances = {
        unsaved: { tone: "neutral", shape: "dash" },
        saving: { tone: "info", shape: "ring" },
        saved: { tone: "primary", shape: "check" },
        partial: { tone: "warn", shape: "diamond" },
        saveFailed: { tone: "danger", shape: "square" },
    } satisfies Record<SaveKind, Omit<BadgeState, "text">>;
    const state = badge({ text: "" });
    const details = h("div", { attrs: { class: "save-details" } });
    const el = h("div", { attrs: { class: "save-state" } }, [state.el, details]);
    /** Updates the current badge and replaces any stale per-item outcomes. */
    function update(next: SaveStatus): void {
        state.update({ text: t(next.lang, next.kind), ...appearances[next.kind] });
        details.hidden = next.kind !== "partial";
        details.textContent = "";
        if (details.hidden) return;
        for (const key of ["applied", "failedUnknown", "notRun"] as const) {
            details.appendChild(h("section", {}, [
                h("h3", { text: t(next.lang, key) }),
                h("ul", {}, (next[key] ?? []).map((item) => h("li", { text: item }))),
            ]));
        }
    }
    update(options);
    return { el, update };
}

type StateKind = "empty" | "loading" | "error" | "offline";

/** Builds the common state panel with an optional native retry action. */
function statePanel(kind: StateKind, options: { lang: Language; title?: string; description: string;
    retry?: () => void }): Component {
    const styles = {
        empty: ["noData", "circle-question-mark"], loading: ["loading", "refresh-cw"],
        error: ["loadError", "circle-exclamation-point"], offline: ["offline", "wifi"],
    } as const;
    const [label, glyph] = styles[kind];
    const action = options.retry && button({ label: t(options.lang, "retry"), onClick: options.retry });
    const skel = kind === "loading" && h("div", { attrs: { class: "skel-group", "aria-hidden": "true" } }, [
        h("span", { attrs: { class: "skel skel-lg" } }),
        h("span", { attrs: { class: "skel skel-md" } }),
        h("span", { attrs: { class: "skel skel-sm" } }),
    ]);
    return { el: h("section", { attrs: { class: "state-panel", "aria-busy": kind === "loading" ? "true" : undefined } }, [
        icon(glyph), h("h2", { text: options.title ?? t(options.lang, label) }),
        h("p", { text: options.description }), skel, action && action.el,
    ]), destroy: action ? action.destroy : undefined };
}

type StateOptions = Parameters<typeof statePanel>[1];

/** Presents an empty or unsupported view. */
export const emptyState = (options: StateOptions): Component => statePanel("empty", options);
/** Presents a pending read. */
export const loadingState = (options: StateOptions): Component => statePanel("loading", options);
/** Presents a read failure. */
export const errorState = (options: StateOptions): Component => statePanel("error", options);
/** Presents a disconnected view. */
export const offlineState = (options: StateOptions): Component => statePanel("offline", options);
