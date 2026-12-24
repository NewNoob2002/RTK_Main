// Lucide 几何来自本地研究检出。构建脚本保留 ISC 与 Feather MIT 许可。
const SVG_NS = "http://www.w3.org/2000/svg";
type Geometry = readonly [string, Readonly<Record<string, string>>];
const geometry = {
    "bluetooth": [["path", {"d": "m7 7 10 10-5 5V2l5 5L7 17"}]],
    "layout-dashboard": [["rect", {"width": "7", "height": "9", "x": "3", "y": "3", "rx": "1"}], ["rect", {"width": "7", "height": "5", "x": "14", "y": "3", "rx": "1"}], ["rect", {"width": "7", "height": "9", "x": "14", "y": "12", "rx": "1"}], ["rect", {"width": "7", "height": "5", "x": "3", "y": "16", "rx": "1"}]],
    "radio": [["path", {"d": "M16.247 7.761a6 6 0 0 1 0 8.478"}], ["path", {"d": "M19.075 4.933a10 10 0 0 1 0 14.134"}], ["path", {"d": "M4.925 19.067a10 10 0 0 1 0-14.134"}], ["path", {"d": "M7.753 16.239a6 6 0 0 1 0-8.478"}], ["circle", {"cx": "12", "cy": "12", "r": "2"}]],
    "wifi": [["path", {"d": "M12 20h.01"}], ["path", {"d": "M2 8.82a15 15 0 0 1 20 0"}], ["path", {"d": "M5 12.859a10 10 0 0 1 14 0"}], ["path", {"d": "M8.5 16.429a5 5 0 0 1 7 0"}]],
    "wrench": [["path", {"d": "M14.7 6.3a1 1 0 0 0 0 1.4l1.6 1.6a1 1 0 0 0 1.4 0l3.106-3.105c.32-.322.863-.22.983.218a6 6 0 0 1-8.259 7.057l-7.91 7.91a1 1 0 0 1-2.999-3l7.91-7.91a6 6 0 0 1 7.057-8.259c.438.12.54.662.219.984z"}]],
    "upload": [["path", {"d": "M12 3v12"}], ["path", {"d": "m17 8-5-5-5 5"}], ["path", {"d": "M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"}]],
    "download": [["path", {"d": "M12 15V3"}], ["path", {"d": "M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"}], ["path", {"d": "m7 10 5 5 5-5"}]],
    "shield-check": [["path", {"d": "M20 13c0 5-3.5 7.5-7.66 8.95a1 1 0 0 1-.67-.01C7.5 20.5 4 18 4 13V6a1 1 0 0 1 1-1c2 0 4.5-1.2 6.24-2.72a1.17 1.17 0 0 1 1.52 0C14.51 3.81 17 5 19 5a1 1 0 0 1 1 1z"}], ["path", {"d": "m9 12 2 2 4-4"}]],
    "fence": [["path", {"d": "M4 3 2 5v15c0 .6.4 1 1 1h2c.6 0 1-.4 1-1V5Z"}], ["path", {"d": "M6 8h4"}], ["path", {"d": "M6 18h4"}], ["path", {"d": "m12 3-2 2v15c0 .6.4 1 1 1h2c.6 0 1-.4 1-1V5Z"}], ["path", {"d": "M14 8h4"}], ["path", {"d": "M14 18h4"}], ["path", {"d": "m20 3-2 2v15c0 .6.4 1 1 1h2c.6 0 1-.4 1-1V5Z"}]],
    "circle-question-mark": [["circle", {"cx": "12", "cy": "12", "r": "10"}], ["path", {"d": "M9 9.5a3 2.5 0 016 0c0 2-2 2-3 3.5"}], ["path", {"d": "M12 17h.01"}]],
    "x": [["path", {"d": "M18 6 6 18"}], ["path", {"d": "m6 6 12 12"}]],
    "chevron-down": [["path", {"d": "m6 9 6 6 6-6"}]],
    "refresh-cw": [["path", {"d": "M3 12a9 9 0 0 1 9-9 9.75 9.75 0 0 1 6.74 2.74L21 8"}], ["path", {"d": "M21 3v5h-5"}], ["path", {"d": "M21 12a9 9 0 0 1-9 9 9.75 9.75 0 0 1-6.74-2.74L3 16"}], ["path", {"d": "M8 16H3v5"}]],
    "check": [["path", {"d": "M20 6 9 17l-5-5"}]],
    "triangle-exclamation-point": [["path", {"d": "m21.73 18-8-14a2 2 0 0 0-3.48 0l-8 14A2 2 0 0 0 4 21h16a2 2 0 0 0 1.73-3"}], ["path", {"d": "M12 9v4"}], ["path", {"d": "M12 17h.01"}]],
    "circle-exclamation-point": [["circle", {"cx": "12", "cy": "12", "r": "10"}], ["line", {"x1": "12", "x2": "12", "y1": "8", "y2": "12"}], ["line", {"x1": "12", "x2": "12.01", "y1": "16", "y2": "16"}]],
    "sun": [["circle", {"cx": "12", "cy": "12", "r": "4"}], ["path", {"d": "M12 2v2"}], ["path", {"d": "M12 20v2"}], ["path", {"d": "m4.93 4.93 1.41 1.41"}], ["path", {"d": "m17.66 17.66 1.41 1.41"}], ["path", {"d": "M2 12h2"}], ["path", {"d": "M20 12h2"}], ["path", {"d": "m6.34 17.66-1.41 1.41"}], ["path", {"d": "m19.07 4.93-1.41 1.41"}]],
    "moon": [["path", {"d": "M20.985 12.486a9 9 0 1 1-9.473-9.472c.405-.022.617.46.402.803a6 6 0 0 0 8.268 8.268c.344-.215.825-.004.803.401"}]],
    "monitor": [["rect", {"width": "20", "height": "14", "x": "2", "y": "3", "rx": "2"}], ["line", {"x1": "8", "x2": "16", "y1": "21", "y2": "21"}], ["line", {"x1": "12", "x2": "12", "y1": "17", "y2": "21"}]],
    "cpu": [["rect", {"width": "16", "height": "16", "x": "4", "y": "4", "rx": "2"}], ["rect", {"width": "6", "height": "6", "x": "9", "y": "9", "rx": "1"}], ["path", {"d": "M15 2v2"}], ["path", {"d": "M15 20v2"}], ["path", {"d": "M2 15h2"}], ["path", {"d": "M2 9h2"}], ["path", {"d": "M20 15h2"}], ["path", {"d": "M20 9h2"}], ["path", {"d": "M9 2v2"}], ["path", {"d": "M9 20v2"}]],
    "list": [["path", {"d": "M3 12h.01"}], ["path", {"d": "M3 18h.01"}], ["path", {"d": "M3 6h.01"}], ["path", {"d": "M8 12h13"}], ["path", {"d": "M8 18h13"}], ["path", {"d": "M8 6h13"}]],
    "radio-tower": [["path", {"d": "M4.9 16.1C1 12.2 1 5.8 4.9 1.9"}], ["path", {"d": "M7.8 4.7a6.14 6.14 0 0 0-.8 7.5"}], ["circle", {"cx": "12", "cy": "9", "r": "2"}], ["path", {"d": "M16.2 4.8c2 2 2.26 5.11.8 7.47"}], ["path", {"d": "M19.1 1.9a9.96 9.96 0 0 1 0 14.1"}], ["path", {"d": "M9.5 18h5"}], ["path", {"d": "m8 22 4-11 4 11"}]],
    "activity": [["path", {"d": "M22 12h-4l-3 9L9 3l-3 9H2"}]],
    "sliders-horizontal": [["line", {"x1": "21", "x2": "14", "y1": "4", "y2": "4"}], ["line", {"x1": "10", "x2": "3", "y1": "4", "y2": "4"}], ["line", {"x1": "21", "x2": "12", "y1": "12", "y2": "12"}], ["line", {"x1": "8", "x2": "3", "y1": "12", "y2": "12"}], ["line", {"x1": "21", "x2": "16", "y1": "20", "y2": "20"}], ["line", {"x1": "12", "x2": "3", "y1": "20", "y2": "20"}], ["line", {"x1": "14", "x2": "14", "y1": "2", "y2": "6"}], ["line", {"x1": "8", "x2": "8", "y1": "10", "y2": "14"}], ["line", {"x1": "16", "x2": "16", "y1": "18", "y2": "22"}]],
    "signal": [["path", {"d": "M2 20h.01"}], ["path", {"d": "M7 20v-4"}], ["path", {"d": "M12 20v-8"}], ["path", {"d": "M17 20V8"}], ["path", {"d": "M22 4v16"}]],
    "crosshair": [["circle", {"cx": "12", "cy": "12", "r": "10"}], ["line", {"x1": "22", "x2": "18", "y1": "12", "y2": "12"}], ["line", {"x1": "6", "x2": "2", "y1": "12", "y2": "12"}], ["line", {"x1": "12", "x2": "12", "y1": "6", "y2": "2"}], ["line", {"x1": "12", "x2": "12", "y1": "22", "y2": "18"}]],
    "map-pin": [["path", {"d": "M20 10c0 4.993-5.539 10.193-7.399 11.799a1 1 0 0 1-1.202 0C9.539 20.193 4 14.993 4 10a8 8 0 0 1 16 0"}], ["circle", {"cx": "12", "cy": "10", "r": "3"}]],
    "rotate-ccw": [["path", {"d": "M3 12a9 9 0 1 0 9-9 9.75 9.75 0 0 0-6.74 2.74L3 8"}], ["path", {"d": "M3 3v5h5"}]],
    "ellipsis": [["circle", {"cx": "12", "cy": "12", "r": "1"}], ["circle", {"cx": "19", "cy": "12", "r": "1"}], ["circle", {"cx": "5", "cy": "12", "r": "1"}]],
} satisfies Record<string, readonly Geometry[]>;
const galleryGeometry = {
    "satellite": [["path", {"d": "m13.5 6.5-3.148-3.148a1.205 1.205 0 0 0-1.704 0L6.352 5.648a1.205 1.205 0 0 0 0 1.704L9.5 10.5"}], ["path", {"d": "M16.5 7.5 19 5"}], ["path", {"d": "m17.5 10.5 3.148 3.148a1.205 1.205 0 0 1 0 1.704l-2.296 2.296a1.205 1.205 0 0 1-1.704 0L13.5 14.5"}], ["path", {"d": "M9 21a6 6 0 0 0-6-6"}], ["path", {"d": "M9.352 10.648a1.205 1.205 0 0 0 0 1.704l2.296 2.296a1.205 1.205 0 0 0 1.704 0l4.296-4.296a1.205 1.205 0 0 0 0-1.704l-2.296-2.296a1.205 1.205 0 0 0-1.704 0z"}]],
    "settings": [["path", {"d": "M9.671 4.136a2.34 2.34 0 0 1 4.659 0 2.34 2.34 0 0 0 3.319 1.915 2.34 2.34 0 0 1 2.33 4.033 2.34 2.34 0 0 0 0 3.831 2.34 2.34 0 0 1-2.33 4.033 2.34 2.34 0 0 0-3.319 1.915 2.34 2.34 0 0 1-4.659 0 2.34 2.34 0 0 0-3.32-1.915 2.34 2.34 0 0 1-2.33-4.033 2.34 2.34 0 0 0 0-3.831A2.34 2.34 0 0 1 6.35 6.051a2.34 2.34 0 0 0 3.319-1.915"}], ["circle", {"cx": "12", "cy": "12", "r": "3"}]],
    "menu": [["path", {"d": "M4 5h16"}], ["path", {"d": "M4 12h16"}], ["path", {"d": "M4 19h16"}]],
} satisfies Record<string, readonly Geometry[]>;
export type IconName = keyof typeof geometry | keyof typeof galleryGeometry;

/** Creates a decorative Lucide icon from the checked-in geometry. */
export function icon(name: IconName): SVGSVGElement {
    const svg = document.createElementNS(SVG_NS, "svg");
    for (const [key, value] of Object.entries({
        class: "icon", viewBox: "0 0 24 24", fill: "none", stroke: "currentColor", "stroke-width": "1.8",
        "stroke-linecap": "round", "stroke-linejoin": "round", "aria-hidden": "true", focusable: "false",
    })) svg.setAttribute(key, value);
    const shapes: readonly Geometry[] = geometry[name as keyof typeof geometry] ??
        (import.meta.env.DEV ? galleryGeometry[name as keyof typeof galleryGeometry] : []);
    for (const [tag, attrs] of shapes) {
        const child = document.createElementNS(SVG_NS, tag);
        for (const [key, value] of Object.entries(attrs)) child.setAttribute(key, value);
        svg.appendChild(child);
    }
    return svg;
}
