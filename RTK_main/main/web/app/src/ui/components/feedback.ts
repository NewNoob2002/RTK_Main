// 持久提示与有界 Toast 队列。
import type { Clock } from "../../core/lifecycle";
import { h } from "../dom";
import { icon, type IconName } from "../icons";
import type { Component } from "./shared";
import type { Tone } from "./display";

type Notice = { title: string; description?: string; tone?: Tone };
const NOTICE_ICONS: Record<Tone, IconName> = {
    neutral: "monitor", primary: "check", info: "circle-question-mark",
    warn: "triangle-exclamation-point", danger: "circle-exclamation-point",
};

/** Builds persistent inline feedback without an independent live announcement. */
export function alert(notice: Notice): Required<Pick<Component<HTMLElement, Notice>, "el" | "update">> {
    const title = h("strong");
    const detail = h("p");
    const copy = h("div", {}, [title, detail]);
    const el = h("aside", { attrs: { class: "alert" } }, [copy]);
    let glyph: SVGSVGElement | undefined;
    /** Updates the notice content and semantic tone. */
    function update(state: Notice): void {
        const tone = state.tone ?? "info";
        if (el.dataset.tone !== tone) {
            glyph?.remove();
            glyph = icon(NOTICE_ICONS[tone]);
            el.insertBefore(glyph, copy);
            el.dataset.tone = tone;
        }
        title.textContent = state.title;
        detail.textContent = state.description ?? "";
        detail.hidden = !state.description;
    }
    update(notice);
    return { el, update };
}

/** Creates a three-entry FIFO with cancellation on eviction or destruction. */
export function toast(clock: Clock): Required<Component<HTMLDivElement, { text: string; error?: boolean }>> {
    const el = h("div", { attrs: { class: "toasts" } });
    const items: { el: HTMLElement; timer: number }[] = [];
    /** Clears the timer and removes an entry from the active queue. */
    function remove(item: typeof items[number]): void {
        clock.clear(item.timer);
        item.el.remove();
        const index = items.indexOf(item);
        if (index >= 0) items.splice(index, 1);
    }
    /** Shows a result, evicting the oldest when the queue is full. */
    function update(result: { text: string; error?: boolean }): void {
        if (items.length === 3) remove(items[0]!);
        const node = h("div", { attrs: {
            class: "toast", role: result.error ? "alert" : "status", "data-tone": result.error ? "danger" : "primary",
        } }, [icon(result.error ? "circle-exclamation-point" : "check"), result.text]);
        const item = { el: node, timer: clock.set(result.error ? 4500 : 3000, () => remove(item)) };
        items.push(item);
        el.appendChild(node);
    }
    return { el, update, destroy: () => { for (const item of items.slice()) remove(item); } };
}
