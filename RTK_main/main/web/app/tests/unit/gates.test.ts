import { copyFileSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, symlinkSync, writeFileSync } from "node:fs";
import { dirname, join, relative } from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import ts from "typescript";
import { expect, it, vi } from "vitest";

const APP = fileURLToPath(new URL("../../", import.meta.url));
const FIXTURES = fileURLToPath(new URL("../../../../../builds/WV2-P2a", import.meta.url));

/** Runs the real CLI against an isolated source tree without modifying app sources. */
async function runGate(gate: string, sources: Readonly<Record<string, string>>) {
    mkdirSync(FIXTURES, { recursive: true });
    const root = mkdtempSync(join(FIXTURES, "gate-"));
    const errors = vi.spyOn(console, "error").mockImplementation(() => {});
    const exitCode = process.exitCode;
    try {
        mkdirSync(join(root, "scripts"));
        for (const script of [gate, "paths.mjs"]) copyFileSync(join(APP, "scripts", script), join(root, "scripts", script));
        copyFileSync(join(APP, "tsconfig.json"), join(root, "tsconfig.json"));
        writeFileSync(join(root, "index.html"), "<html></html>");
        symlinkSync(join(APP, "node_modules"), join(root, "node_modules"), "dir");
        for (const [name, contents] of Object.entries(sources)) {
            const path = join(root, "src", name);
            mkdirSync(dirname(path), { recursive: true });
            writeFileSync(path, contents);
        }
        process.exitCode = undefined;
        const entry = pathToFileURL(join(root, "scripts", gate)).href;
        await import(/* @vite-ignore */ entry);
        return { status: process.exitCode, errors: errors.mock.calls.map(([message]) => message) };
    } finally {
        process.exitCode = exitCode;
        errors.mockRestore();
        rmSync(root, { recursive: true, force: true });
    }
}

it("rejects a focus-visible selector list even when standalone fallbacks already exist", async () => {
    const declaration = " { outline: 2px solid var(--c-focus); }\n";
    const result = await runGate("lint-css.mjs", {
        "styles/focus.css": [
            ":focus", "button:focus", 'button[data-label="a,b"]:focus-visible',
            "button:focus, button:focus-visible", "a:focus-visible, input:focus-visible",
        ].join(declaration) + declaration,
    });
    expect(result.status).toBe(1);
    expect(result.errors).toEqual([
        "src/styles/focus.css: :focus-visible requires a separate selector rule: button:focus, button:focus-visible",
        "src/styles/focus.css: :focus-visible requires a separate selector rule: a:focus-visible, input:focus-visible",
    ]);
});

it("accepts CSS color literals only in tokens.css", async () => {
    const result = await runGate("lint-css.mjs", {
        "styles/tokens.css": ":root { --c-bg: #abc; --c-overlay: rgba(0,0,0,.5); }",
        "styles/base.css": "/* #abc 是文档示例 */ body { color: var(--c-bg); }",
        "styles/components.css": ".badge { background: #abcdef; }",
        "styles/layout.css": ".banner { background: rgba(0,0,0,.5); }",
    });
    expect(result.status).toBe(1);
    expect(result.errors).toEqual([
        "src/styles/components.css: color literal outside styles/tokens.css",
        "src/styles/layout.css: color literal outside styles/tokens.css",
    ]);
});

it("detects template member keys and each interpolated template segment in the TypeScript lint gate", async () => {
    const result = await runGate("lint.mjs", {
        "template.ts": [
            "declare const el: Element;",
            "declare const part: string;",
            'el[`innerHTML`] = part;',
            'const object = { [`outerHTML`]: part };',
            'const head = `#a1b2c3 ${part}`;',
            'const middle = `${part} #a1b2c3 ${part}`;',
            'const tail = `${part} #a1b2c3`;',
        ].join("\n"),
    });
    expect(result.status).toBe(1);
    expect(result.errors).toEqual([
        "src/template.ts:3: unsupported or unsafe member innerHTML",
        "src/template.ts:4: unsupported or unsafe property outerHTML",
        "src/template.ts:5: color literal outside styles/",
        "src/template.ts:6: color literal outside styles/",
        "src/template.ts:7: color literal outside styles/",
    ]);
});

it("requires explicit type imports from charts to the store, even with a type and value import in one file", async () => {
    const result = await runGate("check-cycles.mjs", {
        "core/store.ts": "export class Store {}",
        "charts/valid.ts": 'import type { Store } from "../core/store";\nexport type ChartStore = Store;',
        "charts/runtime.ts": 'import type { Store } from "../core/store";\nimport { Store as Runtime } from "../core/store";',
        "charts/dynamic.ts": 'void import("../core/store");',
        "charts/re-export.ts": 'export { Store } from "../core/store";',
    });
    expect(result.status).toBe(1);
    expect(result.errors.sort()).toEqual([
        "Use import type for charts/dynamic.ts → core/store.ts",
        "Use import type for charts/re-export.ts → core/store.ts",
        "Use import type for charts/runtime.ts → core/store.ts",
    ]);
});

it("keeps frontend source and script comments in Chinese or English", () => {
    const unexpected: string[] = [];
    for (const dir of ["src", "scripts"]) {
        const files = readdirSync(join(APP, dir), { recursive: true, withFileTypes: true });
        for (const file of files) {
            if (!file.isFile() || !/\.(ts|mjs)$/.test(file.name)) continue;
            const path = join(file.parentPath, file.name);
            const scanner = ts.createScanner(ts.ScriptTarget.Latest, false, ts.LanguageVariant.Standard, readFileSync(path, "utf8"));
            for (let token = scanner.scan(); token !== ts.SyntaxKind.EndOfFileToken; token = scanner.scan()) {
                if (token !== ts.SyntaxKind.SingleLineCommentTrivia && token !== ts.SyntaxKind.MultiLineCommentTrivia) continue;
                const text = scanner.getTokenText();
                if (text.match(/\p{Letter}/gu)?.some((letter) => !/[\p{Script=Latin}\p{Script=Han}]/u.test(letter))) {
                    unexpected.push(relative(APP, path) + " " + text);
                }
            }
        }
    }
    expect(unexpected).toEqual([]);
});
