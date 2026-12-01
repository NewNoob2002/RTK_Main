import { mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { expect, type Page } from "@playwright/test";
import { test } from "../scenario";

const screenshots = fileURLToPath(new URL("../../../../../../builds/web-artifacts/p5b/", import.meta.url));
test.describe.configure({ mode: "parallel" });

/** Keeps the first four real telemetry samples and normalizes volatile shell metadata. */
async function holdTelemetry(page: Page, theme: "light" | "dark", lang: "en" | "zh"): Promise<void> {
    await page.addInitScript(({ theme, lang }) => {
        localStorage.setItem("rtk.theme", theme);
        localStorage.setItem("rtk.lang", lang);
    }, { theme, lang });
    await page.routeWebSocket("**/ws", (ws) => {
        const server = ws.connectToServer();
        let statuses = 0;
        let sats = 0;
        const positions: string[] = [];
        server.onMessage((raw) => {
            const frame = JSON.parse(String(raw));
            if (frame.t === "status") {
                if (statuses++) return;
                if (frame.dev) frame.dev.uptime_s = 0;
                ws.send(JSON.stringify(frame));
            } else if (frame.t === "sats") {
                if (!sats++) ws.send(raw);
            } else if (frame.t === "pos") {
                const count = frame.fix === "none" ? 1 : 4;
                if (positions.length === count) return;
                positions.push(String(raw));
                // Replay the four consecutive mock samples at known spacing for a stable trend axis.
                if (positions.length === count) for (const sample of positions) ws.send(sample);
            } else ws.send(raw);
        });
    });
    await page.addInitScript(() => {
        // Give the replayed position samples evenly spaced timestamps.
        let sample = 0;
        performance.now = () => 1000 * sample++;
    });
}

for (const scenario of ["fixed", "none"] as const) {
    test.describe("P5b visuals " + scenario, () => {
        test.use({ scenario });
        for (const route of ["satellites", "position"] as const) {
            for (const [width, height] of [[1440, 900], [390, 844]] as const) {
                for (const theme of ["light", "dark"] as const) {
                    const file = `p5b-${route}-${scenario}-${theme}-${width}x${height}.png`;
                    test(file, async ({ page, scenarioOrigin }) => {
                        await page.setViewportSize({ width, height });
                        await holdTelemetry(page, theme, "en");
                        await page.goto(scenarioOrigin + "/#/" + route);
                        await expect(page.locator("html")).toHaveAttribute("data-theme", theme);
                        if (route === "position") {
                            await expect(page.getByRole("region", { name: "Coordinates" }))
                                .toContainText(scenario === "fixed" ? "FIXED" : "NO FIX");
                            if (scenario === "fixed") await expect(page.locator(".enu-sample")).toHaveCount(3);
                        } else await expect(page.locator(".telemetry-stats .solution-value").first())
                            .toHaveText(scenario === "fixed" ? "30" : "0");
                        expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(width);
                        mkdirSync(screenshots, { recursive: true });
                        await page.screenshot({ path: screenshots + file, animations: "disabled" });
                        await expect(page).toHaveScreenshot(file, { animations: "disabled" });
                    });
                }
            }
        }
    });
}

test.describe("P5b Chinese visuals", () => {
    test.use({ scenario: "fixed" });
    for (const [route, title] of [["satellites", "卫星"], ["position", "位置"]] as const) {
        test(route + " at 360 px", async ({ page, scenarioOrigin }) => {
            await page.setViewportSize({ width: 360, height: 640 });
            await holdTelemetry(page, "light", "zh");
            await page.goto(scenarioOrigin + "/#/" + route);
            await expect(page.getByRole("heading", { level: 1 })).toHaveText(title);
            if (route === "satellites") await expect(page.getByRole("heading", { name: "天空图" })).toBeVisible();
            else await expect(page.locator(".enu-sample")).toHaveCount(3);
            expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(360);
            await expect(page).toHaveScreenshot(`p5b-${route}-fixed-zh-light-360x640.png`, { animations: "disabled" });
        });
    }
});
