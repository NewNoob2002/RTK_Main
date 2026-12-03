// Vite HTML 改写为 pack.py 的严格输入格式。
import { spawnSync } from "node:child_process";
import { copyFileSync, mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { gunzipSync } from "node:zlib";
import { gzipAsync } from "@gfx/zopfli";
import { parse } from "acorn";
import { appRoot, repoRoot } from "./paths.mjs";

const ui = join(appRoot, "../ui");
const checking = process.argv[2] === "--check";
const dist = join(repoRoot, checking ? "builds/web-dist-check" : "builds/web-dist");
const names = ["index.html", "app.css", "app.js", "index.html.gz"];
const maxGzipBytes = 65536;
// 固定迭代数使输出可复现；zopfli 为纯 WASM 实现，同输入同参数逐字节一致，gzip 头 mtime 恒为 0。
const zopfliOptions = { numiterations: 100, blocksplitting: true, blocksplittingmax: 15 };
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
    // 由 pack.py 生成规范内联 HTML（HTML 内联逻辑只在 Python 实现一份）；
    // --no-precompressed 避免读取上一次构建遗留的 index.html.gz；--no-size-check 只放过这份临时 stdlib gzip，
    // 真正交付的 zopfli gzip 仍在下面按 maxGzipBytes 硬上限检查。
    const scratch = mkdtempSync(join(tmpdir(), "rtk-web-pack-"));
    let raw;
    try {
        const rawPath = join(scratch, "index.raw.html");
        const result = spawnSync("python3", ["tools/web_mock/pack.py", "--ui-dir", relativeDist,
            "--out", join(scratch, "stdlib.html.gz"), "--out-html", rawPath, "--no-precompressed", "--no-size-check"],
        { cwd: repoRoot, stdio: "inherit" });
        if (result.error) throw result.error;
        if (result.status !== 0) throw new Error("pack.py failed with status " + result.status);
        raw = readFileSync(rawPath);
    } finally {
        rmSync(scratch, { recursive: true, force: true });
    }
    // zopfli 生成标准 RFC 1952 gzip，浏览器照常解压；固件构建时 pack.py 会重新打包 ui/ 并逐字节核对它。
    const gz = Buffer.from(await gzipAsync(raw, zopfliOptions));
    if (!gunzipSync(gz).equals(raw)) throw new Error("zopfli gzip does not round-trip to the packed HTML");
    // P4 起阶段门禁改为 ADR-0017 §8 硬上限；49,152 B 目标由各阶段报告按增量验收
    if (gz.length > maxGzipBytes) throw new Error("Page exceeds the ADR-0017 hard cap of 65,536 B gzip (" + gz.length + " B)");
    writeFileSync(join(dist, "index.html.gz"), gz);
    console.log("zopfli: raw=" + raw.length + " B, gzip=" + gz.length + " B / " + maxGzipBytes + " B");
}
