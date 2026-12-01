// SVG 图表使用文本节点和受控属性，颜色取主题 token。
const SVG_NS = "http://www.w3.org/2000/svg";

export function svg<K extends keyof SVGElementTagNameMap>(tag: K,
    attrs: Readonly<Record<string, string | number>> = {}, text?: string): SVGElementTagNameMap[K] {
    const el = document.createElementNS(SVG_NS, tag);
    for (const [name, value] of Object.entries(attrs)) el.setAttribute(name, String(value));
    if (text !== undefined) el.textContent = text;
    return el;
}

export function plot(viewBox: string, label: string): SVGSVGElement {
    return svg("svg", { viewBox, role: "img", "aria-label": label, class: "telemetry-plot" });
}

export function plotLabel(x: number, y: number, text: string, anchor = "middle"): SVGTextElement {
    return svg("text", { x, y, "text-anchor": anchor }, text);
}

export function plotGuide(d: string, axis = false): SVGPathElement {
    return svg("path", { d, class: axis ? "plot-axis" : "plot-grid" });
}
