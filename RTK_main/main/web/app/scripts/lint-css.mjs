// 分析规则块，避免把媒体查询和 keyframes 误作 CSS 嵌套。
import { readFileSync } from "node:fs";
import { join, relative } from "node:path";
import { appRoot, filesUnder } from "./paths.mjs";

const src = join(appRoot, "src");
const tokens = join(src, "styles", "tokens.css");
const forbiddenSyntax = /\bcolor-mix\s*\(|:has\s*\(|@container\b|(?:^|[;{])\s*(?:aspect-ratio|inset(?:-\w+)*)\s*:/i;
const color = /#(?:[0-9a-f]{8}|[0-9a-f]{6}|[0-9a-f]{4}|[0-9a-f]{3})(?![\w-])|\b(?:rgba?|hsla?|hwb|lab|lch|oklch|oklab)\s*\(/i;
const cssTokens = /"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\((?:[^()]+|\([^()]*\))*\)|\\.|[{},;]/g;
const rules = new Map();
let failures = 0;

/** Records a CSS incompatibility with its source path. */
function fail(file, reason) {
    console.error(relative(appRoot, file) + ": " + reason);
    failures++;
}

/** Splits selector lists without splitting quoted, escaped or functional commas. */
function splitSelectors(header) {
    const selectors = [];
    let start = 0;
    for (const token of header.matchAll(cssTokens)) {
        if (token[0] !== ",") continue;
        selectors.push(header.slice(start, token.index).trim());
        start = token.index + 1;
    }
    selectors.push(header.slice(start).trim());
    return selectors;
}

/** Collects selectors and declarations while tracking nested rule context. */
function parseRules(file, css) {
    const stack = [];
    let start = 0;
    for (const token of css.matchAll(cssTokens)) {
        const index = token.index;
        const value = token[0];
        if (value === "{") {
            const header = css.slice(start, index).trim();
            const selector = !header.startsWith("@");
            if (stack.some((block) => block.selector)) fail(file, "CSS nesting: " + header);
            stack.push({ header, selector, body: index + 1 });
        } else if (value === "}") {
            const block = stack.pop();
            if (!block) {
                fail(file, "unmatched closing brace");
                return;
            }
            if (block.selector) {
                const declarations = css.slice(block.body, index);
                const scope = stack.map((item) => item.header).join(" ");
                const selectors = splitSelectors(block.header);
                // Safari 12 会丢弃含未知伪类的整条选择器列表。
                if (selectors.length > 1 && selectors.some((selector) => selector.includes(":focus-visible"))) {
                    fail(file, ":focus-visible requires a separate selector rule: " + block.header);
                    start = index + 1;
                    continue;
                }
                for (const selector of selectors) {
                    const key = scope + "\n" + selector;
                    const rule = rules.get(key) ?? { file, selector, scope, declarations: "" };
                    rule.declarations += ";" + declarations;
                    rules.set(key, rule);
                }
            }
        } else if (value !== ";") continue;
        start = index + 1;
    }
    if (stack.length) fail(file, "unclosed rule");
}

for (const file of filesUnder(src)) {
    if (!/\.(?:css|ts|html)$/.test(file)) continue;
    const isCss = file.endsWith(".css");
    const source = readFileSync(file, "utf8");
    const code = isCss ? source.replace(/\/\*[\s\S]*?\*\//g, "") : source;
    if (file !== tokens && color.test(code)) fail(file, "color literal outside styles/tokens.css");
    if (isCss) {
        if (forbiddenSyntax.test(code)) fail(file, "unsupported Safari 12 CSS");
        parseRules(file, code);
    }
}
for (const rule of rules.values()) {
    const base = rules.get("\n" + rule.selector)?.declarations ?? "";
    const combined = base + rule.declarations;
    if (/(?:^|;)\s*(?:gap|row-gap|column-gap)\s*:/.test(combined) &&
        /(?:^|;)\s*display\s*:\s*(?:inline-)?flex\b/.test(combined)) {
        fail(rule.file, "flex gap requires a later Safari: " + rule.selector);
    }
    if (rule.selector.includes(":focus-visible")) {
        const fallback = rule.selector.replaceAll(":focus-visible", ":focus");
        if (!rules.has(rule.scope + "\n" + fallback) && !rules.has("\n" + fallback) && !rules.has("\n:focus")) {
            fail(rule.file, "missing separate :focus fallback: " + rule.selector);
        }
    }
}
if (failures) process.exitCode = 1;
else console.log("PASS: Safari 12 CSS and semantic colors");
