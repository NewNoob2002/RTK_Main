// 纯文本与属性构造，设备数据只能作为文本节点插入。
type Child = Node | string | number | false | null | undefined;
type Attribute = string | number | boolean | null | undefined;

export interface ElementOptions {
    readonly text?: string | number;
    readonly attrs?: Readonly<Record<string, Attribute>>;
    readonly on?: Readonly<Record<string, EventListener>>;
}

/** Builds an HTML element from trusted attributes and text-safe children. */
export function h<K extends keyof HTMLElementTagNameMap>(tag: K, options: ElementOptions = {},
    children: readonly Child[] = []): HTMLElementTagNameMap[K] {
    const element = document.createElement(tag);
    if (options.text !== undefined) element.textContent = String(options.text);
    for (const [key, value] of Object.entries(options.attrs ?? {})) {
        if (value === undefined || value === null || value === false) continue;
        // 事件仅允许用 addEventListener，srcdoc 会把字符串作为文档解析。
        if (/^on/i.test(key) || key.toLowerCase() === "srcdoc") continue;
        element.setAttribute(key, value === true ? "" : String(value));
    }
    for (const [type, listener] of Object.entries(options.on ?? {})) {
        element.addEventListener(type, listener);
    }
    for (const child of children) {
        if (child === null || child === undefined || child === false) continue;
        element.appendChild(typeof child === "object" ? child : document.createTextNode(String(child)));
    }
    return element;
}

/** Copies plain text via Clipboard API with a Safari 12 / non-HTTPS textarea fallback. */
export function copyText(value: string, onDone: () => void): void {
    if (!value) return;
    const fallback = (): void => {
        const area = h("textarea", { attrs: { class: "visually-hidden", readonly: "", tabindex: "-1" } });
        area.value = value;
        document.body.appendChild(area);
        area.select();
        const ok = typeof document.execCommand === "function" && document.execCommand("copy");
        area.remove();
        if (ok) onDone();
    };
    if (!navigator.clipboard) { fallback(); return; }
    void navigator.clipboard.writeText(value).then(onDone, fallback);
}

/** Triggers a local JSON file download using a temporary object URL (Safari 12 compatible). */
export function downloadJson(filename: string, data: unknown): void {
    const blob = new Blob([JSON.stringify(data, null, 2) + "\n"], { type: "application/json;charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const link = h("a", { attrs: { href: url, download: filename, class: "visually-hidden" } });
    document.body.appendChild(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
}
