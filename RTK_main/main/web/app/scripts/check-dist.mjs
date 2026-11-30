import { spawnSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { appRoot, repoRoot } from "./paths.mjs";

const ui = join(appRoot, "../ui");
const assets = ["app.js", "app.css"];
const generated = assets.map((name) => readFileSync(join(ui, name), "utf8").startsWith("/*! GENERATED "));
if (generated.every((found) => !found)) {
    console.log("SKIP: main/web/ui contains V1 assets");
} else {
    if (generated.some((found) => !found)) throw new Error("V1 and generated assets are mixed in main/web/ui");
    for (const args of [
        ["node_modules/vite/bin/vite.js", "build", "--configLoader", "runner"],
        ["scripts/build-post.mjs", "--check"],
    ]) {
        const run = spawnSync(process.execPath, args, {
            cwd: appRoot, env: { ...process.env, RTK_WEB_DIST_CHECK: "1" }, stdio: "inherit",
        });
        if (run.error) throw run.error;
        if (run.status !== 0) throw new Error(args[0] + " failed with status " + run.status);
    }
    for (const name of ["index.html", ...assets]) {
        const built = readFileSync(join(repoRoot, "builds/web-dist-check", name));
        if (!built.equals(readFileSync(join(ui, name)))) throw new Error("Generated file differs: " + name);
    }
    console.log("PASS: generated assets match byte for byte");
}
