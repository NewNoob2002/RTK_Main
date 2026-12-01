import { mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { expect, test, type Page } from "@playwright/test";

const SCREENS = fileURLToPath(new URL("../../../../../../builds/web-artifacts/p3-screens/", import.meta.url));
const GALLERY = "http://127.0.0.1:" + (process.env.WV2_GALLERY_PORT ?? "8788") + "/#/dev/components";
const VIEWPORTS = [[360, 640], [390, 844], [412, 915], [768, 1024], [1024, 768], [1280, 800], [1440, 900], [1920, 1080]] as const;

/** Holds the initial real receiver snapshot and normalizes only simulated uptime and correction age for stable screenshots. */
async function holdInitialSnapshot(page: Page, lang: "en" | "zh" = "en"): Promise<void> {
    await page.addInitScript((language) => localStorage.setItem("rtk.lang", language), lang);
    await page.routeWebSocket("**/ws", (client) => {
        const server = client.connectToServer();
        let hasStatus = false;
        server.onMessage((raw) => {
            if (typeof raw !== "string") { client.send(raw); return; }
            const frame = JSON.parse(raw) as { t: string; dev?: { uptime_s: number }; corr?: { age_ms?: number } };
            if (frame.t !== "status") { client.send(raw); return; }
            if (hasStatus) return;
            hasStatus = true;
            if (frame.dev) frame.dev.uptime_s = 0;
            if (frame.corr?.age_ms !== undefined) frame.corr.age_ms = 0;
            client.send(JSON.stringify(frame));
        });
    });
}

/** Waits for rendered theme and initial positioning data before capturing. */
async function ready(page: Page, url: string, theme: "light" | "dark"): Promise<void> {
    await page.addInitScript((value) => localStorage.setItem("rtk.theme", value), theme);
    await page.goto(url);
    await expect(page.locator("html")).toHaveAttribute("data-theme", theme);
    await expect(page.locator("#header-fix")).toHaveText("FIXED");
}

/** Captures all Overview rows with the mobile bar positioned after main for fullPage capture. */
async function overviewBaseline(page: Page, name: string): Promise<void> {
    if (page.viewportSize()!.width < 768) {
        await page.addStyleTag({ content: `
            .mobile-navigation { position: static; }
            .content { padding-bottom: var(--s-5); }
        ` });
        expect(await page.locator(".mobile-navigation").evaluate((nav) =>
            nav.getBoundingClientRect().top >= document.querySelector("main")!.getBoundingClientRect().bottom - 1)).toBe(true);
    }
    await expect(page).toHaveScreenshot(name, { fullPage: true, animations: "disabled" });
}

for (const theme of ["light", "dark"] as const) {
    for (const [width, height] of [[390, 844], [1440, 900]] as const) {
        test("visual Overview " + theme + " " + width, async ({ page }) => {
            await page.setViewportSize({ width, height });
            await holdInitialSnapshot(page);
            await ready(page, "/", theme);
            await overviewBaseline(page, "p3-overview-" + theme + "-" + width + "x" + height + ".png");
        });
    }
    test("visual gallery " + theme, async ({ page }) => {
        await page.setViewportSize({ width: 1440, height: 900 });
        await holdInitialSnapshot(page);
        await ready(page, GALLERY, theme);
        await expect(page.getByRole("heading", { level: 1 })).toHaveText("Component gallery");
        await expect(page).toHaveScreenshot("p3-gallery-" + theme + "-1440x900.png",
            { fullPage: true, animations: "disabled", threshold: 0 });
    });
    test("Overview review screenshots " + theme, async ({ page }) => {
        mkdirSync(SCREENS, { recursive: true });
        await holdInitialSnapshot(page);
        await ready(page, "/", theme);
        for (const [width, height] of VIEWPORTS) {
            await page.setViewportSize({ width, height });
            await page.screenshot({ path: SCREENS + "overview-" + theme + "-" + width + "x" + height + ".png",
                animations: "disabled" });
        }
    });
}
test("visual Overview zh at the minimum viewport", async ({ page }) => {
    await page.setViewportSize({ width: 360, height: 640 });
    await holdInitialSnapshot(page, "zh");
    await ready(page, "/", "light");
    await expect(page.getByRole("heading", { level: 1 })).toHaveText("概览");
    await overviewBaseline(page, "p3-overview-zh-light-360x640.png");
});
