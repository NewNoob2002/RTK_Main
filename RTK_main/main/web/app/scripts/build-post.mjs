// Vite HTML 改写为 pack.py 的严格输入格式。
import { spawnSync } from "node:child_process";
import { copyFileSync, readFileSync, statSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { parse } from "acorn";
import { appRoot, repoRoot } from "./paths.mjs";

const ui = join(appRoot, "../ui");
const checking = process.argv[2] === "--check";
const dist = join(repoRoot, checking ? "builds/web-dist-check" : "builds/web-dist");
const names = ["index.html", "app.css", "app.js"];
const marker = "/*! GENERATED from main/web/app. 不要手改。 */";

/** Rewrites one Vite link or entry and fails if its shape unexpectedly changes. */
function rewriteOnce(html, pattern, replacement) {
    if ([...html.matchAll(pattern)].length !== 1) throw new Error("Unexpected Vite HTML: " + pattern);
    return html.replace(pattern, replacement);
}

/** Normalizes text outputs to LF with a single trailing newline. */
function normalized(text) {
    return text.replace(/\r\n?/g, "\n").trimEnd() + "\n";
}

if (process.argv[2] === "--copy-ui") {
    for (const name of names) copyFileSync(join(dist, name), join(ui, name));
} else {
    const htmlPath = join(dist, "index.html");
    const jsPath = join(dist, "app.js");
    const cssPath = join(dist, "app.css");
    let html = readFileSync(htmlPath, "utf8");
    html = rewriteOnce(html, /<link\b(?=[^>]*\brel="stylesheet")(?=[^>]*\bhref="(?:\.\/|\/)?app\.css")[^>]*>/g,
        '<link rel="stylesheet" href="app.css">');
    html = rewriteOnce(html, /<script\b(?=[^>]*\bsrc="(?:\.\/|\/)?app\.js")[^>]*><\/script>/g,
        '<script src="app.js"></script>');
    // Vite 把入口移到 head，classic script 需要在 body 创建后运行。
    html = html.replace(/^ *<script src="app\.js"><\/script>\s*\n/m, "");
    if (html.includes('<script src="app.js"></script>')) throw new Error("Cannot move the classic entry");
    html = html.replace("</body>", '    <script src="app.js"></script>\n</body>');
    writeFileSync(htmlPath, normalized(html));
    const licence = readFileSync(join(appRoot, "scripts/icon-licenses.txt"), "utf8").trim();
    const js = normalized(readFileSync(jsPath, "utf8"));
    const css = normalized(readFileSync(cssPath, "utf8"));
    if (/__rtkDebug|dev\/components|Component gallery|组件陈列|\.gallery-/.test(js + css + html)) {
        throw new Error("Production bundle contains a development entry");
    }
    parse(js, { ecmaVersion: 2017 });
    writeFileSync(jsPath, marker + "\n/*!\n" + licence + "\n*/\n" + js);
    writeFileSync(cssPath, marker + "\n" + css);
    copyFileSync(join(ui, "logo.png"), join(dist, "logo.png"));
    const relativeDist = checking ? "builds/web-dist-check" : "builds/web-dist";
    const gzip = relativeDist + "/index.html.gz";
    const result = spawnSync("python3", ["tools/web_mock/pack.py", "--ui-dir", relativeDist, "--out", gzip],
        { cwd: repoRoot, stdio: "inherit" });
    if (result.error) throw result.error;
    if (result.status !== 0) throw new Error("pack.py failed with status " + result.status);
    const bytes = statSync(join(repoRoot, gzip)).size;
    // P4 起阶段门禁改为 ADR-0017 §8 硬上限；49,152 B 目标由各阶段报告按增量验收
    if (bytes > 65536) throw new Error("Page exceeds the ADR-0017 hard cap of 65,536 B gzip");
}
