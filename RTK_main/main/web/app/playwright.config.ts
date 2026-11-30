import { defineConfig } from "@playwright/test";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";

const repoRoot = fileURLToPath(new URL("../../../", import.meta.url));
const port = Number(process.env.WV2_MOCK_PORT ?? "8787");
const origin = "http://127.0.0.1:" + port;
const executablePath = resolve(repoRoot,
    process.env.PW_CHROMIUM ?? "builds/web-artifacts/tools/chromium-extracted/chrome-linux/chrome");

export default defineConfig({
    testDir: "./tests/e2e",
    outputDir: fileURLToPath(new URL("../../../builds/web-artifacts/p2a-e2e", import.meta.url)),
    reporter: "list",
    use: { browserName: "chromium", baseURL: origin, launchOptions: { executablePath } },
    webServer: {
        command: "python3 tools/web_mock/web_mock.py --host 127.0.0.1 --port " + port +
            " --scenario normal --index builds/web-dist/index.html.gz",
        cwd: repoRoot,
        url: origin + "/favicon.ico",
        reuseExistingServer: false,
        timeout: 10000,
        env: { PYTHONDONTWRITEBYTECODE: "1" },
    },
});
