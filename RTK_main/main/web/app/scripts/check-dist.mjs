// P3 保留 V1，独立构建两次；P4 切换后继续比较入库的生成物。
import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { appRoot, repoRoot } from "./paths.mjs";

const ui = join(appRoot, "../ui");
const entries = ["index.html", "app.js", "app.css"];
// 入库产物：三份文本、zopfli 预压缩的 index.html.gz 和 logo.png（源文件，构建时原样拷入 dist）。
const checkedIn = [...entries, "index.html.gz", "logo.png"];
const generated = entries.slice(1).map((name) => readFileSync(join(ui, name), "utf8").startsWith("/*! GENERATED "));
if (generated.some(Boolean) && !generated.every(Boolean)) throw new Error("V1 and generated assets are mixed in main/web/ui");
for (const checking of [false, true]) {
    for (const args of [
        ["node_modules/vite/bin/vite.js", "build", "--configLoader", "runner"],
        ["scripts/build-post.mjs", ...(checking ? ["--check"] : [])],
    ]) {
        const run = spawnSync(process.execPath, args, {
            cwd: appRoot, env: { ...process.env, RTK_WEB_DIST_CHECK: checking ? "1" : "0" }, stdio: "inherit",
        });
        if (run.error) throw run.error;
        if (run.status !== 0) throw new Error(args[0] + " failed with status " + run.status);
    }
}
for (const name of checkedIn) {
    const built = readFileSync(join(repoRoot, "builds/web-dist-check", name));
    if (!built.equals(readFileSync(join(repoRoot, "builds/web-dist", name)))) {
        throw new Error("Independent builds differ: " + name);
    }
    if (generated.every(Boolean) && !built.equals(readFileSync(join(ui, name)))) {
        throw new Error("Checked-in generated file differs: " + name);
    }
}
console.log("PASS: " + checkedIn.length + " assets from independent builds and main/web/ui match byte for byte");
