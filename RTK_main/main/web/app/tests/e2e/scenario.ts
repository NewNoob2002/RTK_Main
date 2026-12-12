// 场景使用原版 Python mock，端口由操作系统分配。
import { spawn } from "node:child_process";
import { once } from "node:events";
import { fileURLToPath } from "node:url";
import { test as base } from "@playwright/test";

const repo = fileURLToPath(new URL("../../../../../", import.meta.url));
type Options = { scenario: string; scenarioArgs: string[]; scenarioOrigin: string };

export const test = base.extend<Options>({
    scenario: ["normal", { option: true }],
    scenarioArgs: [[], { option: true }],
    async scenarioOrigin({ scenario, scenarioArgs }, use) {
        const server = spawn("python3", ["-B", "tools/web_mock/web_mock.py", "--host", "127.0.0.1", "--port", "0",
            "--no-auth", "--index", "builds/web-dist/index.html.gz", "--scenario", scenario, ...scenarioArgs], { cwd: repo });
        const stopped = once(server, "close");
        let log = "";
        try {
            const origin = await new Promise<string>((resolve, reject) => {
                server.once("error", reject);
                server.once("exit", (code) => reject(new Error(scenario + " exited " + code + ": " + log)));
                server.stderr.on("data", (chunk: Buffer) => { log += chunk.toString(); });
                server.stdout.on("data", (chunk: Buffer) => {
                    log += chunk.toString();
                    const match = /Serving .* at (http:\/\/127\.0\.0\.1:\d+)\//.exec(log);
                    if (match?.[1]) resolve(match[1]);
                });
            });
            await use(origin);
        } finally {
            server.kill();
            await stopped.catch(() => {});
        }
    },
});
