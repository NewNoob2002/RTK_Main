import { readFileSync } from "node:fs";
import { gunzipSync } from "node:zlib";
import { parse } from "acorn";
import { expect, it } from "vitest";

const dist = new URL("../../../../../builds/web-dist/", import.meta.url);

/** Reads a built text asset. */
function read(name: string): string {
    return readFileSync(new URL(name, dist), "utf8");
}

it("builds a classic ES2017 bundle without the development API", () => {
    const js = read("app.js");
    expect(() => parse(js, { ecmaVersion: 2017 })).not.toThrow();
    expect(js).not.toMatch(/__rtkDebug|dev\/components|Component gallery|组件陈列/);
    expect(js).not.toContain("sourceMappingURL");
    expect(js).toMatch(/^\/\*! GENERATED /);
    expect(js).toContain("ISC License");
    expect(js).toContain("The MIT License (MIT)");
    expect(read("app.css")).toMatch(/^\/\*! GENERATED /);
});

it("inlines the exact fixed entry assets and keeps the complete page within the gzip budget", () => {
    const html = read("index.html");
    expect(html).toContain('<link rel="stylesheet" href="app.css">');
    expect(html).toContain('<script src="app.js"></script>');
    expect(html).not.toMatch(/type="module"|crossorigin/);
    const gzip = readFileSync(new URL("index.html.gz", dist));
    expect(gzip.length).toBeLessThanOrEqual(32768);
    const packed = gunzipSync(gzip).toString("utf8");
    expect(packed).toContain("<script>\n" + read("app.js").trim() + "\n</script>");
    expect(packed).toContain("<style>\n" + read("app.css").trim() + "\n</style>");
    expect(packed).not.toContain("__rtkDebug");
    expect(packed).not.toMatch(/(?:src|href)="(?:app\.(?:js|css)|https?:\/\/)/);
    for (const script of packed.matchAll(/<script>([\s\S]*?)<\/script>/g)) {
        expect(() => parse(script[1]!, { ecmaVersion: 2017 })).not.toThrow();
    }
});
