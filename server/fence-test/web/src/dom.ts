// DOM 辅助：所有动态文本一律走 textContent / createTextNode，禁止 innerHTML，从源头杜绝 XSS。
type Child = Node | string | number | null | undefined | false;
export interface Props {
  class?: string;
  text?: string;
  title?: string;
  type?: string;
  value?: string;
  placeholder?: string;
  disabled?: boolean;
  checked?: boolean;
  href?: string;
  download?: string;
  maxLength?: number;
  min?: number;
  max?: number;
  rows?: number;
  test?: string;
  onclick?: (e: MouseEvent) => void;
  oninput?: (e: Event) => void;
  onchange?: (e: Event) => void;
  onsubmit?: (e: SubmitEvent) => void;
  [k: string]: unknown;
}

export function h<K extends keyof HTMLElementTagNameMap>(tag: K, props: Props = {}, ...children: Child[]): HTMLElementTagNameMap[K] {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props)) {
    if (v === undefined || v === null || v === false) continue;
    if (k === "class") e.className = String(v);
    else if (k === "text") e.textContent = String(v);
    else if (k === "test") e.setAttribute("data-test", String(v));
    else if (k.startsWith("on") && typeof v === "function") (e as any)[k] = v;
    else if (k === "value" || k === "checked" || k === "disabled" || k === "maxLength" || k === "rows") (e as any)[k] = v;
    else if (k === "href") {
      const s = String(v);
      if (/^(\/|#)[^\s]*$/.test(s)) e.setAttribute("href", s); // 仅允许站内链接
    } else e.setAttribute(k, String(v));
  }
  append(e, children);
  return e;
}

export function append(e: Node, children: Child[]): void {
  for (const c of children) {
    if (c === null || c === undefined || c === false) continue;
    e.appendChild(typeof c === "object" ? c : document.createTextNode(String(c)));
  }
}

export function clear(e: Node): void {
  while (e.firstChild) e.removeChild(e.firstChild);
}

export function fmtTime(ms: number | null | undefined): string {
  if (!ms) return "—";
  const d = new Date(ms);
  const p = (n: number, w = 2) => String(n).padStart(w, "0");
  return `${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}.${p(d.getMilliseconds(), 3)}`;
}
export function fmtDateTime(ms: number | null | undefined): string {
  if (!ms) return "—";
  const d = new Date(ms);
  const p = (n: number) => String(n).padStart(2, "0");
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

export function toast(msg: string, kind: "ok" | "err" | "warn" = "ok"): void {
  let box = document.getElementById("toasts");
  if (!box) {
    box = h("div", { id: "toasts" });
    document.body.appendChild(box);
  }
  const t = h("div", { class: `toast ${kind}`, role: kind === "err" ? "alert" : "status", text: msg, test: "toast" });
  box.appendChild(t);
  setTimeout(() => t.remove(), kind === "err" ? 8000 : 3500);
}

export function badge(text: string, kind: string): HTMLElement {
  return h("span", { class: `badge ${kind}`, text });
}

/** 合并短时间内的推送，避免重复绘制。 */
export function debounce(run: () => void, ms = 120): (() => void) & { cancel: () => void } {
  let timer: ReturnType<typeof setTimeout> | undefined;
  const schedule = () => {
    if (timer !== undefined) return;
    timer = setTimeout(() => {
      timer = undefined;
      run();
    }, ms);
  };
  return Object.assign(schedule, { cancel: () => { clearTimeout(timer); timer = undefined; } });
}
