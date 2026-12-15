// G6-4：系统设置断网告警卡片、快照缺失降级与 NTRIP TLS 双向保存（E-36/E-37）。
import { mkdirSync } from "node:fs";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, type Page, type WebSocketRoute } from "@playwright/test";
import { test } from "./scenario";

const repoRoot = fileURLToPath(new URL("../../../../../", import.meta.url));
const screensDir = resolve(repoRoot, "builds/web-artifacts/g6-screens");

/** Opens a route on the running mock and waits for the WebSocket hello. */
async function openRoute(page: Page, origin: string, route: string): Promise<void> {
    await page.goto(origin + "/#/" + route);
    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
}

/** Tracks outgoing set requests and forwards all frames unchanged. */
async function trackSets(page: Page, sent: { key: string; value: string }[]): Promise<void> {
    await page.routeWebSocket("**/ws", (ws) => {
        const server = ws.connectToServer();
        ws.onMessage((msg) => {
            if (typeof msg === "string") {
                try {
                    const frame = JSON.parse(msg) as { t?: string; key?: string; value?: string };
                    if (frame.t === "set" && frame.key && frame.value !== undefined) {
                        sent.push({ key: frame.key, value: frame.value });
                    }
                } catch { /* 忽略非 JSON 帧 */ }
            }
            server.send(msg);
        });
        server.onMessage((msg) => ws.send(msg));
    });
}

test.describe("E-36 net-lost alarm card", () => {
    test.use({ scenario: "normal" });

    test("edits the four keys, prevents an empty link mask, saves and reads back", async ({ page, scenarioOrigin }) => {
        const sent: { key: string; value: string }[] = [];
        await trackSets(page, sent);
        await openRoute(page, scenarioOrigin, "system");

        const card = page.locator('[data-card="system-netlost"]');
        await expect(card).toBeVisible();
        await expect(card.getByRole("heading", { name: "Net-lost alarm" })).toBeVisible();
        const enable = card.getByRole("switch", { name: "Enable net-lost alarm", exact: true });
        const beep = card.getByRole("switch", { name: "Beep", exact: true });
        const threshold = card.getByLabel("Threshold", { exact: true });
        const pdp = card.getByRole("checkbox", { name: "PDP", exact: true });
        const ntrip = card.getByRole("checkbox", { name: "NTRIP", exact: true });
        const mqtt = card.getByRole("checkbox", { name: "MQTT", exact: true });
        await expect(enable).toHaveAttribute("aria-checked", "true");
        await expect(beep).toHaveAttribute("aria-checked", "false");
        await expect(threshold).toHaveValue("300");
        for (const box of [pdp, ntrip, mqtt]) await expect(box).toBeChecked();

        await threshold.fill("450");
        await beep.click({ force: true });
        await expect(beep).toHaveAttribute("aria-checked", "true");

        // bit0 PDP、bit1 NTRIP、bit2 MQTT：清空 PDP/NTRIP 后拒绝取消最后一个 MQTT。
        await pdp.click({ force: true });
        await ntrip.click({ force: true });
        await expect(pdp).not.toBeChecked();
        await expect(ntrip).not.toBeChecked();
        await mqtt.click({ force: true });
        await expect(mqtt).toBeChecked();
        await expect(card.getByText("Select at least one link.", { exact: true })).toBeVisible();

        await ntrip.click({ force: true });
        await expect(ntrip).toBeChecked();
        await expect(card.getByText("Select at least one link.", { exact: true })).toHaveCount(0);

        const save = card.getByRole("button", { name: "Save", exact: true });
        await save.click();
        await expect.poll(() => sent
            .filter((item) => item.key.startsWith("ind.netlost."))
            .map((item) => item.key + "=" + item.value))
            .toEqual([
                "ind.netlost.threshold_s=450",
                "ind.netlost.beep=1",
                "ind.netlost.mask=6",
            ]);
        await expect(card.locator(".save-state")).toContainText("Saved");
        await expect(save).toBeDisabled();
        await expect(threshold).toHaveValue("450");
        await expect(beep).toHaveAttribute("aria-checked", "true");
        await expect(pdp).not.toBeChecked();
        await expect(ntrip).toBeChecked();
        await expect(mqtt).toBeChecked();
    });
});

test.describe("E-36 net-lost snapshot omission", () => {
    test.use({ scenario: "netlost-omit" });

    test("shows unavailable without defaults or errors, then recovers on a fresh config frame", async ({ page, scenarioOrigin }) => {
        const sent: { key: string; value: string }[] = [];
        const errors: Error[] = [];
        let client: WebSocketRoute | undefined;
        page.on("pageerror", (error) => errors.push(error));
        await page.routeWebSocket("**/ws", (ws) => {
            client = ws;
            const server = ws.connectToServer();
            ws.onMessage((msg) => {
                if (typeof msg === "string") {
                    try {
                        const frame = JSON.parse(msg) as { t?: string; key?: string; value?: string };
                        if (frame.t === "set" && frame.key && frame.value !== undefined) {
                            sent.push({ key: frame.key, value: frame.value });
                        }
                    } catch { /* 忽略非 JSON 帧 */ }
                }
                server.send(msg);
            });
            server.onMessage((msg) => ws.send(msg));
        });
        await openRoute(page, scenarioOrigin, "system");

        const card = page.locator('[data-card="system-netlost"]');
        await expect(card).toBeVisible();
        const missing = card.locator(".field-unavailable");
        await expect(missing).toHaveCount(4);
        for (let index = 0; index < 4; index++) await expect(missing.nth(index)).toBeVisible();
        await expect(card.getByText("Unavailable", { exact: true })).toHaveCount(4);
        await expect(card.getByRole("switch", { name: "Enable net-lost alarm", exact: true })).toBeHidden();
        await expect(card.getByLabel("Threshold", { exact: true })).toBeHidden();
        await expect(card.getByRole("checkbox", { name: "PDP", exact: true })).toBeHidden();
        await expect(card.getByRole("button", { name: "Save", exact: true })).toBeDisabled();
        expect(sent).toEqual([]);
        expect(errors).toEqual([]);

        client!.send(JSON.stringify({
            t: "config", "gnss.rate": 10, "factory.sn": "P2A0001",
            "ind.netlost.enable": true, "ind.netlost.threshold_s": 300,
            "ind.netlost.beep": false, "ind.netlost.mask": 7,
        }));
        for (let index = 0; index < 4; index++) await expect(missing.nth(index)).toBeHidden();
        await expect(card.getByLabel("Threshold", { exact: true })).toHaveValue("300");
        await expect(card.getByRole("switch", { name: "Enable net-lost alarm", exact: true }))
            .toHaveAttribute("aria-checked", "true");
        for (const name of ["PDP", "NTRIP", "MQTT"]) {
            await expect(card.getByRole("checkbox", { name, exact: true })).toBeChecked();
        }
        expect(sent).toEqual([]);
        expect(errors).toEqual([]);
    });

    test("renders Chinese net-lost copy when the snapshot is omitted", async ({ page, scenarioOrigin }) => {
        await page.addInitScript(() => localStorage.setItem("rtk.lang", "zh"));
        const errors: Error[] = [];
        page.on("pageerror", (error) => errors.push(error));
        await openRoute(page, scenarioOrigin, "system");
        const card = page.locator('[data-card="system-netlost"]');
        await expect(card).toBeVisible();
        await expect(card.getByRole("heading", { name: "断网告警" })).toBeVisible();
        await expect(card.getByText("不可用", { exact: true })).toHaveCount(4);
        await expect(card).toContainText("启用断网告警");
        expect(errors).toEqual([]);
    });
});

test.describe("E-37 NTRIP TLS bidirectional save", () => {
    test.use({ scenario: "table-ok" });

    test("toggles ntrip.tls on and off through the existing switch and confirms readback", async ({ page, scenarioOrigin }) => {
        const sent: { key: string; value: string }[] = [];
        await trackSets(page, sent);
        await openRoute(page, scenarioOrigin, "ntrip");
        const card = page.locator('[data-card="t-fg"]');
        const tls = card.getByRole("switch", { name: "Use TLS", exact: true });
        const save = card.getByRole("button", { name: "Save", exact: true });
        await expect(tls).toHaveAttribute("aria-checked", "false");

        await tls.click({ force: true });
        await expect(tls).toHaveAttribute("aria-checked", "true");
        await save.click();
        await expect.poll(() => sent.filter((item) => item.key === "ntrip.tls").map((item) => item.value))
            .toEqual(["1"]);
        await expect(card.locator(".save-state")).toContainText("Saved");
        await expect(save).toBeDisabled();
        await expect(tls).toHaveAttribute("aria-checked", "true");

        await tls.click({ force: true });
        await expect(tls).toHaveAttribute("aria-checked", "false");
        await save.click();
        await expect.poll(() => sent.filter((item) => item.key === "ntrip.tls").map((item) => item.value))
            .toEqual(["1", "0"]);
        await expect(save).toBeDisabled();
        await expect(tls).toHaveAttribute("aria-checked", "false");
    });
});

test.describe("G6-4 net-lost screenshots", () => {
    test.use({ scenario: "normal" });

    test("captures desktop/mobile light and dark screenshots without horizontal overflow", async ({ page, scenarioOrigin }) => {
        mkdirSync(screensDir, { recursive: true });
        for (const appearance of ["light", "dark"] as const) {
            for (const [width, height] of [[390, 844], [1440, 900]] as const) {
                await page.setViewportSize({ width, height });
                await page.goto(scenarioOrigin + "/#/system");
                await page.evaluate((value) => localStorage.setItem("rtk.theme", value), appearance);
                await page.reload();
                await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
                await expect(page.locator("html")).toHaveAttribute("data-theme", appearance);
                const card = page.locator('[data-card="system-netlost"]');
                await expect(card).toBeVisible();
                const scrollW = await page.evaluate(() => document.documentElement.scrollWidth);
                expect(scrollW).toBeLessThanOrEqual(width);
                await card.scrollIntoViewIfNeeded();
                await page.screenshot({
                    path: resolve(screensDir, `system-netlost-${width}x${height}-${appearance}.png`),
                    fullPage: true,
                    animations: "disabled",
                });
            }
        }
    });
});
