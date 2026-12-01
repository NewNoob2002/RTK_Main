// TS AST 门禁覆盖 HTML 注入、旧浏览器运行时 API 和核心层边界。
import { readFileSync } from "node:fs";
import { join, relative, sep } from "node:path";
import ts from "typescript";
import { appRoot, filesUnder } from "./paths.mjs";

const src = join(appRoot, "src");
const config = ts.readConfigFile(join(appRoot, "tsconfig.json"), ts.sys.readFile);
const options = ts.parseJsonConfigFileContent(config.config, ts.sys, appRoot).options;
const files = filesUnder(src).filter((file) => file.endsWith(".ts"));
const program = ts.createProgram(files, options);
const checker = program.getTypeChecker();
const banned = new Set([
    "innerHTML", "outerHTML", "insertAdjacentHTML", "srcdoc", "createContextualFragment",
    "replaceChildren", "replaceWith", "replaceAll", "structuredClone", "at", "fromEntries",
    "flat", "flatMap", "allSettled", "groupBy", "hasOwn", "queueMicrotask", "globalThis",
    "matchAll", "trimStart", "trimEnd", "toSorted", "toReversed", "toSpliced", "withResolvers",
    "findLast", "findLastIndex", "getOrInsert", "toWellFormed", "isWellFormed",
]);
const forbiddenColor = /#(?:[\da-f]{8}|[\da-f]{6}|[\da-f]{4}|[\da-f]{3})(?![\w-])|\b(?:rgba?|hsla?|hwb|lab|lch|oklch|oklab)\s*\(/i;
let failures = 0;

/** Reports the source line of one unsupported construct. */
function fail(file, position, message) {
    const line = file.getLineAndCharacterOfPosition(position).line + 1;
    console.error(relative(appRoot, file.fileName) + ":" + line + ": " + message);
    failures++;
}

/** Reads a member name, including a bracketed string literal access. */
function member(node) {
    if (ts.isPropertyAccessExpression(node)) return node.name.text;
    if (ts.isElementAccessExpression(node) && ts.isStringLiteralLike(node.argumentExpression)) {
        return node.argumentExpression.text;
    }
    return undefined;
}

for (const path of files) {
    const file = program.getSourceFile(path);
    const core = path.startsWith(join(src, "core") + sep);

    /** Walks a source tree while consulting compiler symbols for DOM globals. */
    function inspect(node) {
        const name = member(node);
        const position = node.getStart(file);
        if (node.kind === ts.SyntaxKind.AnyKeyword) fail(file, position, "use unknown and a decoder");
        if (name && banned.has(name)) fail(file, position, "unsupported or unsafe member " + name);
        if (name && ["write", "writeln"].includes(name) &&
            (node.expression.getText(file) === "document" ||
                (ts.isPropertyAccessExpression(node.expression) && node.expression.name.text === "document") ||
                checker.getTypeAtLocation(node.expression).getProperties()
                    .some((symbol) => symbol.name === name && symbol.declarations?.some((declaration) =>
                        /[/\\]lib\.dom\.d\.ts$/.test(declaration.getSourceFile().fileName))))) fail(file, position, "unsafe document." + name);
        if (ts.isIdentifier(node)) {
            const declarations = checker.getSymbolAtLocation(node)?.declarations ?? [];
            if (core && declarations.some((declaration) => /[/\\]lib\.dom(?:\.iterable)?\.d\.ts$/
                .test(declaration.getSourceFile().fileName))) fail(file, position, "DOM global in core: " + node.text);
            if (banned.has(node.text) && declarations.some((declaration) => /[/\\]lib\..*\.d\.ts$/
                .test(declaration.getSourceFile().fileName))) fail(file, position, "unsupported global " + node.text);
        }
        if (ts.isSetAccessorDeclaration(node) || ts.isPropertyAssignment(node) || ts.isBindingElement(node)) {
            const key = node.propertyName ?? node.name;
            const literal = ts.isComputedPropertyName(key) ? key.expression : key;
            if ((ts.isIdentifier(literal) || ts.isStringLiteralLike(literal)) && banned.has(literal.text)) {
                fail(file, position, "unsupported or unsafe property " + literal.text);
            }
        }
        if ((ts.isStringLiteralLike(node) || ts.isTemplateLiteralToken(node)) && forbiddenColor.test(node.text)) {
            fail(file, position, "color literal outside styles/");
        }
        ts.forEachChild(node, inspect);
    }
    inspect(file);
}

if (forbiddenColor.test(readFileSync(join(appRoot, "index.html"), "utf8"))) {
    console.error("index.html: color literal outside styles/");
    failures++;
}
if (failures) process.exitCode = 1;
else console.log("PASS: TypeScript source restrictions");
