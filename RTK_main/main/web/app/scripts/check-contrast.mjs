import { readFileSync } from "node:fs";
import { join } from "node:path";
import { appRoot } from "./paths.mjs";

const css = readFileSync(join(appRoot, "src/styles/tokens.css"), "utf8");
const light = palette(/(?:^|\n):root\s*\{([^}]+)\}/);
const dark = palette(/\[data-theme=dark\]\s*\{([^}]+)\}/);
const system = palette(/:root:not\(\[data-theme=light\]\)\s*\{([^}]+)\}/);
if (JSON.stringify(dark) !== JSON.stringify(system)) throw new Error("Dark and System dark tokens differ");
const pairs = [];
for (const bg of ["bg", "surface", "header"]) {
    for (const ink of ["text", "text-muted", "primary", "info", "warn", "danger",
        "fix-none", "fix-single", "fix-dgps", "fix-float", "fix-fixed"]) pairs.push([ink, bg, 4.5]);
    for (const ink of ["border-control", "focus"]) pairs.push([ink, bg, 3]);
}
for (const ink of ["text", "text-muted"]) pairs.push([ink, "surface-2", 4.5]);
for (const ink of ["text", "text-muted", "warn"]) pairs.push([ink, "surface-footer", 4.5]);
for (const ink of ["text", "text-muted"]) pairs.push([ink, "track", 4.5]);
for (const ink of ["primary", "info", "warn", "danger"]) pairs.push([ink, ink + "-soft", 4.5]);
pairs.push(["primary-ink", "primary-soft", 4.5], ["secondary-ink", "secondary-soft", 4.5]);
pairs.push(["success", "on-success", 4.5], ["success-ink", "success-soft", 4.5]);
pairs.push(["on-danger", "danger", 4.5], ["danger-ink", "danger-soft", 4.5]);
pairs.push(["inverse-on-surface", "inverse-surface", 4.5]);
pairs.push(["info", "on-primary", 4.5], ["warn", "on-primary", 4.5]);
for (const ink of ["side-text", "side-text-strong", "side-muted"]) pairs.push([ink, "side-bg", 4.5]);
pairs.push(["side-active-fg", "side-active-bg", 4.5]);
for (const constellation of ["gps", "bds", "glo", "gal", "qzss", "sat-other"]) {
    pairs.push([constellation, "surface", 3]);
}
pairs.push(["on-primary", "primary", 4.5]);

/** Reads all color declarations from a required theme block. */
function palette(pattern) {
    const declarations = pattern.exec(css)?.[1];
    if (!declarations) throw new Error("Missing color theme block " + pattern);
    return Object.fromEntries([...declarations.matchAll(/--c-([\w-]+)\s*:\s*([^;]+);/g)]
        .map((match) => [match[1], match[2].trim()]));
}

/** Resolves a literal or checks a semantic alias for missing values and cycles. */
function color(palette, name, seen = new Set()) {
    const value = palette[name];
    if (!value || seen.has(name)) throw new Error("Missing or cyclic color token --c-" + name);
    if (/^#[\da-f]{6}$/i.test(value)) return value;
    const alias = /^var\(--c-([\w-]+)\)$/.exec(value)?.[1];
    if (!alias) throw new Error("Unsupported color token " + value);
    seen.add(name);
    return color(palette, alias, seen);
}

/** Computes WCAG relative luminance from sRGB. */
function luminance(hex) {
    const [r, g, b] = hex.slice(1).match(/../g).map((part) => {
        const value = Number.parseInt(part, 16) / 255;
        return value <= 0.04045 ? value / 12.92 : ((value + 0.055) / 1.055) ** 2.4;
    });
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

let minimum = Infinity;
for (const [theme, palette] of [["Light", light], ["Dark", { ...light, ...dark }]]) {
    for (const [ink, bg, threshold] of pairs) {
        const a = luminance(color(palette, ink));
        const b = luminance(color(palette, bg));
        const ratio = (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
        minimum = Math.min(minimum, ratio);
        if (ratio < threshold) {
            console.error(theme + ": " + ink + "/" + bg + " " + ratio.toFixed(3) + " < " + threshold);
            process.exitCode = 1;
        }
    }
}
if (!process.exitCode) console.log("PASS: " + (pairs.length * 2) + " contrast pairs; minimum " + minimum.toFixed(2));
