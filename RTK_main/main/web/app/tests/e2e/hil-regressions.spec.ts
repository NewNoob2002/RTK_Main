// HIL-1（2026-12-01）发现的问题回归：目录查询次数、源表提示、掉线检测。
import { expect, type Page } from "@playwright/test";
import { test } from "./scenario";

/** Records every outgoing WS frame of the page. */
function sentFrames(page: Page): string[] {
    const sent: string[] = [];
    page.on("websocket", (ws) => {
        ws.on("framesent", (f) => sent.push(String(f.payload)));
    });
    return sent;
}

test.describe("HIL-1 regressions", () => {
    test.use({ scenario: "normal" });

    test("Data Output queries the catalog once on load and not after a GGA gate edit", async ({ page, scenarioOrigin }) => {
        const sent = sentFrames(page);
        await page.goto(scenarioOrigin + "/#/output");
        await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
        await expect(page.getByRole("heading", { level: 1, name: "Data Output" })).toBeVisible();
        await expect(page.getByLabel("GGA", { exact: true })).toBeVisible();
        await page.waitForTimeout(1500);
        const catalogs = () => sent.filter((f) => f.includes('"gnss.catalog"')).length;
        expect(catalogs()).toBe(1);
        await page.getByRole("tab", { name: "GGA gate" }).click();
        await page.getByRole("button", { name: "Increase" }).first().click();
        await expect.poll(() => sent.some((f) => f.includes("gga_gate.min_sats"))).toBe(true);
        await page.waitForTimeout(1500);
        expect(catalogs()).toBe(1);
    });

    test("a silent socket is reported offline without a manual reload", async ({ page, scenarioOrigin }) => {
        // 模拟 Wi-Fi 掉线：代理 WS，之后丢弃所有下行帧，TCP 不关闭
        let mute = false;
        await page.routeWebSocket(/\/ws$/, (ws) => {
            const server = ws.connectToServer();
            server.onMessage((m) => { if (!mute) ws.send(m); });
            ws.onMessage((m) => server.send(m));
        });
        await page.goto(scenarioOrigin + "/#/overview");
        await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
        mute = true;
        await expect(page.locator("#connection")).not.toHaveAttribute("data-state", "online", { timeout: 8000 });
    });
});

for (const [scenario, fetchable] of [["table-ok", true], ["cell-pending", false]] as const) {
    test.describe("NTRIP source-table hint in " + scenario, () => {
        test.use({ scenario });
        test("hint is shown only while fetching is impossible", async ({ page, scenarioOrigin }) => {
            await page.goto(scenarioOrigin + "/#/ntrip");
            await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
            const fetch = page.getByRole("button", { name: "Fetch mountpoints" });
            const hint = page.getByText("Save host/port & wait for 4G ready.");
            if (fetchable) {
                await expect(fetch).toBeEnabled();
                await expect(hint).toBeHidden();
            } else {
                await expect(fetch).toBeDisabled();
                await expect(hint).toBeVisible();
            }
        });
    });
}
