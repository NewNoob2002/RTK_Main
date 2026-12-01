import { mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { expect, type Page, type WebSocketRoute } from "@playwright/test";
import { test } from "./scenario";

const TOKEN = "p4a-test-token";
const SCREENS = fileURLToPath(new URL("../../../../../builds/web-artifacts/p4a-screens/", import.meta.url));

/** Navigates to a device page using the packaged UI served by the scenario fixture. */
async function open(page: Page, origin: string, path: string): Promise<void> {
    await page.goto(origin + "/#/" + path);
    await expect(page.locator("#connection")).toHaveText("Connected");
}

/** Submits the fixture credential and leaves the result for the calling scenario to assert. */
async function unlock(page: Page, token = TOKEN): Promise<void> {
    await page.getByLabel("Factory unlock token").fill(token);
    await page.getByRole("button", { name: "Unlock", exact: true }).click();
}

test.describe("E-24/E-33 Factory authentication", () => {
    test.use({ scenario: "factory-locked", scenarioArgs: ["--unlock-token", TOKEN] });

    test("bad_value keeps protected actions locked and clears the input", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin, "system/factory");
        await expect(page.getByText("LOCKED", { exact: true })).toBeVisible();
        await unlock(page);
        await expect(page.getByText(/\(bad_value\)/)).toBeVisible();
        await expect(page.getByRole("button", { name: "Factory reset" })).toBeHidden();
        await expect(page.getByLabel("Factory unlock token")).toHaveValue("");
    });
});

test.describe("E-15/E-24/E-33 Factory serial and reset", () => {
    test.use({ scenarioArgs: ["--unlock-token", TOKEN] });

    test("keeps a dirty SN across config refresh, writes it and requires reset confirmation", async ({ page, scenarioOrigin }) => {
        let client: WebSocketRoute | undefined;
        await page.routeWebSocket("**/ws", (socket) => { client = socket; socket.connectToServer(); });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        await expect(page.getByText("UNLOCKED", { exact: true })).toBeVisible();
        const serial = page.getByLabel("Serial number", { exact: true });
        const write = page.getByRole("button", { name: "Write serial number" });
        await expect(serial).toHaveValue("P2A0001");
        await serial.fill("invalid!");
        await expect(write).toBeDisabled();
        await serial.fill("P4A-TEST");
        client!.send(JSON.stringify({ t: "config", "factory.sn": "OTHER-MOCK-SN" }));
        await expect(serial).toHaveValue("P4A-TEST");
        await expect(page.getByText("Device value or supported range changed during editing.")).toBeVisible();
        await write.click();
        await expect(page.getByText("Device serial number · P4A-TEST")).toBeVisible();
        await expect(page.getByText("Saved", { exact: true })).toBeVisible();
        const reset = page.getByRole("button", { name: "Factory reset", exact: true });
        await reset.click();
        const dialog = page.getByRole("dialog");
        await expect(dialog).toContainText("Clears user settings, restarts the receiver and disconnects Wi-Fi.");
        await expect(dialog.getByRole("button", { name: "Cancel" })).toBeFocused();
        await page.keyboard.press("Escape");
        await expect(reset).toBeFocused();
        await expect(page.locator("#connection")).toHaveText("Connected");
        await reset.click();
        await dialog.getByRole("button", { name: "Confirm" }).click();
        await expect(page.locator("#connection")).toHaveText("Rebooting");
    });

    test("disconnect clears authorization and reconnecting requires unlock again", async ({ page, scenarioOrigin }) => {
        let client: WebSocketRoute | undefined;
        await page.routeWebSocket("**/ws", (socket) => { client = socket; socket.connectToServer(); });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        await expect(page.getByText("UNLOCKED", { exact: true })).toBeVisible();
        await client!.close();
        await expect(page.getByText("LOCKED", { exact: true })).toBeVisible();
        await expect(page.getByRole("button", { name: "Factory reset" })).toBeHidden();
        await expect(page.locator("#connection")).toHaveText("Connected");
        await expect(page.getByLabel("Factory unlock token")).toHaveValue("");
        await expect(page.getByLabel("Factory unlock token")).toBeEnabled();
    });
});

test("E-25/E-35 read-only console and confirmed Bluetooth exit", async ({ page, scenarioOrigin }) => {
    await open(page, scenarioOrigin, "system");
    const consoleRow = page.getByText("Console", { exact: true }).locator("..");
    await expect(consoleRow.locator("dd")).toHaveText(/^(dev|production|none)$/);
    await expect(consoleRow.locator("input,button,select")).toHaveCount(0);
    const exit = page.getByRole("button", { name: "Exit and return to Bluetooth" });
    await exit.click();
    const dialog = page.getByRole("dialog");
    await expect(dialog).toContainText("Restarts in Bluetooth mode and disconnects Wi-Fi.");
    await dialog.getByRole("button", { name: "Confirm" }).click();
    await expect(page.getByText(/The receiver is restarting/)).toBeVisible();
    await expect(exit).toBeDisabled();
});

test("E-25 a missing exit ACK remains unknown, with no replay", async ({ page, scenarioOrigin }) => {
    let commands = 0;
    await page.clock.install();
    await page.routeWebSocket("**/ws", (socket) => {
        const device = socket.connectToServer();
        socket.onMessage((raw) => {
            if (typeof raw === "string" && JSON.parse(raw).name === "exit") commands++;
            else device.send(raw);
        });
    });
    await open(page, scenarioOrigin, "system");
    await page.getByRole("button", { name: "Exit and return to Bluetooth" }).click();
    await page.getByRole("dialog").getByRole("button", { name: "Confirm" }).click();
    await page.clock.runFor(10000);
    await expect(page.getByText("Outcome unknown. Reconnect to synchronize.", { exact: true }).first()).toBeVisible();
    await expect(page.locator("#connection")).toHaveText("Connected");
    expect(commands).toBe(1);
});

test("E-25 idle bye stays terminal across the next reconnect deadline", async ({ page, scenarioOrigin }) => {
    let client: WebSocketRoute | undefined;
    let sockets = 0;
    await page.clock.install();
    await page.routeWebSocket("**/ws", (socket) => {
        sockets++;
        client = socket;
        socket.connectToServer();
    });
    await open(page, scenarioOrigin, "system");
    client!.send(JSON.stringify({ t: "bye", reason: "idle" }));
    await expect(page.getByText(/Session ended due to inactivity/)).toBeVisible();
    await page.clock.runFor(10000);
    expect(sockets).toBe(1);
    await expect(page.getByRole("button", { name: "Exit and return to Bluetooth" })).toBeDisabled();
});

test("E-34 layout reset opens cards on remount; 50 route cycles retain no extra subscriptions", async ({ page }) => {
    const gallery = "http://127.0.0.1:" + (process.env.WV2_GALLERY_PORT ?? "8792");
    await open(page, gallery, "firmware");
    const info = page.getByRole("button", { name: "Installed firmware" });
    await info.click();
    await expect(info).toHaveAttribute("aria-expanded", "false");
    await page.locator(".sidebar").getByRole("link", { name: "System" }).click();
    await page.getByRole("button", { name: "Reset card layout" }).click();
    await page.locator(".sidebar").getByRole("link", { name: "Firmware" }).click();
    await expect(info).toHaveAttribute("aria-expanded", "true");
    const counts = () => page.evaluate(() => {
        const { __rtkDebug: debug } = window as Window & { __rtkDebug?: { subs: number; timers: number; sockets: number } };
        return debug && [debug.subs, debug.timers, debug.sockets];
    });
    const baseline = await counts();
    expect(baseline?.[2]).toBe(1);
    await page.evaluate(async () => {
        for (let i = 0; i < 50; i++) {
            for (const route of ["system", "system/factory", "firmware"]) {
                const changed = new Promise<void>((resolve) => window.addEventListener("hashchange", () => resolve(), { once: true }));
                location.hash = "#/" + route;
                await changed;
            }
        }
    });
    await expect.poll(counts).toEqual(baseline);
});

for (const theme of ["light", "dark"] as const) {
    test("P4a review screenshots " + theme, async ({ page, scenarioOrigin }) => {
        mkdirSync(SCREENS, { recursive: true });
        await page.addInitScript((value) => localStorage.setItem("rtk.theme", value), theme);
        for (const [path, name, anchor] of [
            ["firmware", "firmware", "0.1.0-mock"],
            ["system", "system", "Console"],
            ["system/factory", "factory", "LOCKED"],
        ] as const) {
            await open(page, scenarioOrigin, path);
            await expect(page.locator("main").getByText(anchor, { exact: true })).toBeVisible();
            for (const [width, height] of [[390, 844], [1440, 900]] as const) {
                await page.setViewportSize({ width, height });
                expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(width);
                await page.screenshot({ path: SCREENS + name + "-" + theme + "-" + width + "x" + height + ".png",
                    animations: "disabled" });
            }
        }
    });
}
