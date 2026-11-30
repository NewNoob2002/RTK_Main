// 同时检查类型导入、静态导入与可解析的动态导入。
import { join, relative } from "node:path";
import ts from "typescript";
import { appRoot, filesUnder } from "./paths.mjs";

const src = join(appRoot, "src");
const files = filesUnder(src).filter((file) => file.endsWith(".ts"));
const options = { moduleResolution: ts.ModuleResolutionKind.Bundler };
const graph = new Map(files.map((file) => [file, []]));
const short = (file) => relative(src, file);
const section = (file) => short(file).split("/")[0];
const rules = {
    core: ["core", "schema"],
    schema: ["schema"],
    services: ["services", "core", "schema"],
    ui: ["ui", "core", "i18n"],
    pages: ["pages", "services", "schema", "core", "ui", "charts", "i18n"],
    charts: ["charts"],
    i18n: ["i18n", "core"],
};
let failed = false;

/** Finds the module specifier positions of explicit import type declarations. */
function typeImportPositions(file, source) {
    const parsed = ts.createSourceFile(file, source, ts.ScriptTarget.Latest, true);
    return new Set(parsed.statements.filter((statement) =>
        ts.isImportDeclaration(statement) && statement.importClause?.isTypeOnly)
        .map((statement) => statement.moduleSpecifier.getStart(parsed)));
}

for (const file of files) {
    const source = ts.sys.readFile(file);
    const code = ts.preProcessFile(source, true, true);
    const from = section(file);
    const typeImports = from === "charts" ? typeImportPositions(file, source) : undefined;
    for (const spec of code.importedFiles) {
        const target = ts.resolveModuleName(spec.fileName, file, options, ts.sys).resolvedModule?.resolvedFileName;
        if (!graph.has(target)) continue;
        graph.get(file).push(target);
        const to = section(target);
        if (from === "charts" && short(target) === "core/store.ts" && !typeImports?.has(spec.pos)) {
            console.error("Use import type for " + short(file) + " → " + short(target));
            failed = true;
            continue;
        }
        const allowed = from === "charts"
            ? to === "charts" || ["core/store.ts", "ui/dom.ts"].includes(short(target))
            : !rules[from] || rules[from].includes(to);
        if (!allowed) {
            console.error("Forbidden dependency: " + short(file) + " → " + short(target));
            failed = true;
        }
    }
}

const complete = new Set();
const active = new Set();
/** Detects back edges while visiting every source module once. */
function visit(file) {
    if (active.has(file)) {
        console.error("Dependency cycle: " + [...active, file].map(short).join(" → "));
        failed = true;
        return;
    }
    if (complete.has(file)) return;
    active.add(file);
    for (const imported of graph.get(file)) visit(imported);
    active.delete(file);
    complete.add(file);
}
for (const file of files) visit(file);
if (failed) process.exitCode = 1;
else console.log("PASS: source dependency directions and cycles");
