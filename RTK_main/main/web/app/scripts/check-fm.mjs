import { readFileSync } from "node:fs";
import { join } from "node:path";
import { repoRoot } from "./paths.mjs";

const matrix = readFileSync(join(repoRoot, "docs/reports/WV2-P0b-feature-matrix.md"), "utf8");
const plan = readFileSync(join(repoRoot, "docs/web/v2-test-plan.md"), "utf8");
const section = plan.split(/^### 3\.1\s.*$/m)[1]?.split(/^#{1,3} /m)[0];
const source = new Set([...matrix.matchAll(/^\|\s*FM-(\d+)\s*\|/gm)].map((m) => Number(m[1])));
const mapped = new Set();
for (const row of section?.split("\n") ?? []) {
    if (!row.startsWith("|")) continue;
    const cells = row.split("|").slice(1, -1);
    for (let index = 0; index < cells.length; index += 2) {
        const range = /^(?:FM-)?(\d+)(?:[–-](?:FM-)?(\d+))?$/.exec(cells[index].trim());
        if (!range || !cells[index + 1]?.trim()) continue;
        for (let id = Number(range[1]); id <= Number(range[2] ?? range[1]); id++) mapped.add(id);
    }
}
if (!source.size || !mapped.size) throw new Error("No FM identifiers found in the matrix or test plan §3.1");
const missing = [...source].filter((id) => !mapped.has(id));
if (missing.length) throw new Error("Missing coverage for FM-" + missing.join(", FM-"));
const architecture = readFileSync(join(repoRoot, "docs/web/v2-architecture.md"), "utf8");
const active = architecture.split(/^## 5\s.*$/m)[1]?.split(/^### 5\.1\s/m)[0];
if (!active) throw new Error("Missing architecture §5");
const assigned = new Set();
for (const match of active.matchAll(/FM-(\d+)(?:[–-](\d+))?/g)) {
    for (let id = Number(match[1]); id <= Number(match[2] ?? match[1]); id++) assigned.add(id);
}
const unassigned = [...source].filter((id) => !assigned.has(id));
if (unassigned.length) throw new Error("Missing page assignment for FM-" + unassigned.join(", FM-"));
console.log("PASS: " + source.size + " FM entries have page assignments and test coverage");
