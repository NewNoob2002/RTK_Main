import { readdirSync } from "node:fs";
import { join } from "node:path";
import { fileURLToPath } from "node:url";

export const appRoot = fileURLToPath(new URL("../", import.meta.url));
export const repoRoot = fileURLToPath(new URL("../../../../", import.meta.url));

/** Lists files in stable order without following symlinks. */
export function filesUnder(dir) {
    return readdirSync(dir, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name))
        .flatMap((entry) => {
            const path = join(dir, entry.name);
            return entry.isDirectory() ? filesUnder(path) : entry.isFile() ? [path] : [];
        });
}
