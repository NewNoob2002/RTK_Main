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

    test("edits the PN per digit, writes it and restores the previous value", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin, "system/factory");
        await expect(page.getByLabel("Full PN", { exact: true })).toBeHidden();
        await unlock(page);
        const whole = page.getByLabel("Full PN", { exact: true });
        const write = page.getByRole("button", { name: "Write PN" });
        await expect(whole).toHaveValue("1221160311112");
        await expect(write).toBeDisabled();
        await page.getByLabel("GNSS board · digit 5–6").selectOption({ label: "17 · UM982" });
        await expect(whole).toHaveValue("1221170311112");
        await whole.fill("12211703");
        await expect(page.getByText("Enter all 13 digits.")).toBeVisible();
        await expect(write).toBeDisabled();
        await whole.fill("1221990311112");
        await expect(page.getByText("Undefined code (99)")).toBeVisible();
        await whole.fill("1221170311112");
        await write.click();
        await expect(page.getByText("Saved PN · 1221170311112")).toBeVisible();
        await page.getByRole("button", { name: "Restore previous PN" }).click();
        await expect(whole).toHaveValue("1221160311112");
        await write.click();
        await expect(page.getByText("Saved PN · 1221160311112")).toBeVisible();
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
    const gallery = "http://127.0.0.1:" + (process.env.WV2_GALLERY_PORT ?? "8788");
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
            ["firmware", "firmware", "0.1.0-mock (0000000 · a1b2c3d4)"],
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

test.describe("Factory operation boundaries", () => {
    test.use({ scenarioArgs: ["--unlock-token", TOKEN] });

    test("missing SN capability leaves factory reset available and card toggles usable offline", async ({ page, scenarioOrigin }) => {
        let client: WebSocketRoute | undefined;
        await page.routeWebSocket("**/ws", (socket) => {
            client = socket;
            const device = socket.connectToServer();
            device.onMessage((raw) => {
                if (typeof raw !== "string") { socket.send(raw); return; }
                const frame = JSON.parse(raw);
                if (frame.t === "hello") delete frame.caps["factory.sn"];
                socket.send(JSON.stringify(frame));
            });
        });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        await expect(page.getByText("UNLOCKED", { exact: true })).toBeVisible();
        await expect(page.getByText("Factory access ends when this session disconnects.")).toBeVisible();
        await expect(page.getByText("Not supported", { exact: true })).toBeVisible();
        await expect(page.getByLabel("Serial number", { exact: true })).toBeHidden();
        await expect(page.getByRole("button", { name: "Factory reset" })).toBeEnabled();
        await client!.close();
        await expect(page.getByLabel("Factory unlock token")).toBeDisabled();
        const toggle = page.getByRole("button", { name: "Factory access" });
        await toggle.click();
        await expect(toggle).toHaveAttribute("aria-expanded", "false");
    });

    test("caps changes discard an invalid draft with visible feedback", async ({ page, scenarioOrigin }) => {
        let client: WebSocketRoute | undefined;
        await page.routeWebSocket("**/ws", (socket) => { client = socket; socket.connectToServer(); });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        const serial = page.getByLabel("Serial number", { exact: true });
        await expect(serial).toHaveValue("P2A0001");
        await serial.fill("VALID-BEFORE");
        await expect(page.getByRole("button", { name: "Write serial number" })).toBeEnabled();
        client!.send(JSON.stringify({ t: "caps", caps: { "factory.sn": { min: 1, max: 7 } } }));
        await expect(serial).toHaveValue("P2A0001");
        await expect(page.getByText("Device value or supported range changed during editing.")).toBeVisible();
        await expect(page.getByRole("button", { name: "Write serial number" })).toBeDisabled();
    });

    test("SN rejection, unknown and mismatched readback stay in the SN area without locking it", async ({ page, scenarioOrigin }) => {
        await page.clock.install();
        let mode: "busy" | "unknown" | "readback" = "busy";
        let writes = 0;
        await page.routeWebSocket("**/ws", (socket) => {
            const device = socket.connectToServer();
            socket.onMessage((raw) => {
                if (typeof raw !== "string") { device.send(raw); return; }
                const frame = JSON.parse(raw);
                if (frame.t !== "set" || frame.key !== "factory.sn") { device.send(raw); return; }
                writes++;
                if (mode === "busy") socket.send(JSON.stringify({ t: "ack", id: frame.id, ok: false, err: "busy" }));
                if (mode === "readback") {
                    socket.send(JSON.stringify({ t: "ack", id: frame.id, ok: true }));
                    socket.send(JSON.stringify({ t: "config", "factory.sn": "P2A-NORMAL" }));
                }
            });
        });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        await page.getByRole("button", { name: "Factory access" }).click();
        const card = page.locator("[data-card=factory-maintenance]");
        const serial = page.getByLabel("Serial number", { exact: true });
        const write = page.getByRole("button", { name: "Write serial number" });
        await serial.fill("P4A-TEST");
        await write.click();
        await expect(card.getByText("Save failed", { exact: true })).toBeVisible();
        await expect(card.getByText(/\(busy\)/)).toBeVisible();
        await expect(serial).toHaveValue("P4A-TEST");

        mode = "unknown";
        await write.click();
        await expect(card.getByText("Saving", { exact: true })).toBeVisible();
        await page.clock.runFor(3500);
        await expect(card.getByText("Partially saved or outcome unknown", { exact: true })).toBeVisible();
        await expect(card.getByRole("listitem")).toHaveText("Outcome unknown. Reconnect to synchronize.");
        expect(writes).toBe(2);

        mode = "readback";
        await write.click();
        await expect(card.getByText(/The device reported a different serial number/)).toBeVisible();
        await expect(serial).toBeEditable();
        await expect(serial).toHaveValue("P4A-TEST");
        await expect(page.getByRole("button", { name: "Factory reset" })).toBeEnabled();
        expect(writes).toBe(3);
    });

    test("factory reset failure and unknown stay beside reset without a serial save state", async ({ page, scenarioOrigin }) => {
        await page.clock.install();
        let resets = 0;
        await page.routeWebSocket("**/ws", (socket) => {
            const device = socket.connectToServer();
            socket.onMessage((raw) => {
                if (typeof raw !== "string") { device.send(raw); return; }
                const frame = JSON.parse(raw);
                if (frame.t !== "cmd" || frame.name !== "freset") { device.send(raw); return; }
                if (++resets === 1) socket.send(JSON.stringify({ t: "ack", id: frame.id, ok: false, err: "busy" }));
            });
        });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        await page.getByRole("button", { name: "Factory access" }).click();
        const reset = page.getByRole("button", { name: "Factory reset", exact: true });
        const confirm = page.getByRole("dialog").getByRole("button", { name: "Confirm" });
        const card = page.locator("[data-card=factory-maintenance]");
        await reset.click();
        await confirm.click();
        await expect(card.getByText(/\(busy\)/)).toBeVisible();
        await expect(card.locator(".save-state")).toBeHidden();
        await page.getByLabel("Serial number", { exact: true }).fill("P4A-TEST");
        await page.getByRole("button", { name: "Write serial number" }).click();
        await expect(card.getByText("Saved", { exact: true })).toBeVisible();
        await reset.click();
        await confirm.click();
        await page.clock.runFor(3500);
        await expect(card.getByText("Outcome unknown. Reconnect to synchronize.", { exact: true })).toBeVisible();
        await expect(card.locator(".save-state")).toBeHidden();
        await expect(page.locator("#connection")).toHaveText("Connected");
        expect(resets).toBe(2);
    });

    test("inflight exit and SN write both interlock Firmware until each ACK deadline", async ({ page, scenarioOrigin }) => {
        await page.clock.install();
        await page.routeWebSocket("**/ws", (socket) => {
            const device = socket.connectToServer();
            socket.onMessage((raw) => {
                if (typeof raw !== "string") { device.send(raw); return; }
                const frame = JSON.parse(raw);
                if (frame.name !== "exit" && frame.key !== "factory.sn") device.send(raw);
            });
        });
        await open(page, scenarioOrigin, "system");
        await page.getByRole("button", { name: "Exit and return to Bluetooth" }).click();
        await page.getByRole("dialog").getByRole("button", { name: "Confirm" }).click();
        const firmware = page.locator(".sidebar").getByRole("link", { name: "Firmware" });
        const upload = page.getByRole("button", { name: "Upload and update" });
        const assertInterlock = async () => {
            await firmware.click();
            const picker = page.getByLabel("Choose firmware file");
            await expect(picker).toBeEnabled();
            const bytes = Buffer.alloc(289);
            bytes[0] = 0xe9;
            bytes.writeUInt32LE(0xabcd5432, 32);
            bytes.write("rtk_main", 80);
            await picker.setInputFiles({ name: "p4a-interlock.bin", mimeType: "application/octet-stream", buffer: bytes });
            await expect(page.getByText("Image header validated", { exact: true })).toBeVisible();
            await expect(upload).toBeDisabled();
            await page.clock.runFor(3500);
            await expect(upload).toBeEnabled();
            await expect(page.locator("#connection")).toHaveText("Connected");
        };
        await assertInterlock();
        await page.locator(".sidebar").getByRole("link", { name: "System" }).click();
        await page.getByRole("link", { name: "Factory", exact: true }).click();
        await unlock(page);
        await page.getByLabel("Serial number", { exact: true }).fill("P4A-TEST");
        await page.getByRole("button", { name: "Write serial number" }).click();
        await assertInterlock();
    });

    test("P4a unlocked Factory review screenshot", async ({ page, scenarioOrigin }) => {
        mkdirSync(SCREENS, { recursive: true });
        await page.addInitScript(() => localStorage.setItem("rtk.theme", "dark"));
        await page.setViewportSize({ width: 390, height: 844 });
        await open(page, scenarioOrigin, "system/factory");
        await unlock(page);
        await expect(page.getByText("UNLOCKED", { exact: true })).toBeVisible();
        await expect(page.getByLabel("Serial number", { exact: true })).toHaveValue("P2A0001");
        await page.locator("h1").focus();
        await page.screenshot({ path: SCREENS + "factory-unlocked-dark-390x844.png", animations: "disabled" });
    });
});

test("E-35 clears the retained SN from System on disconnect", async ({ page, scenarioOrigin }) => {
    let client: WebSocketRoute | undefined;
    await page.routeWebSocket("**/ws", (socket) => { client = socket; socket.connectToServer(); });
    await open(page, scenarioOrigin, "system");
    const serial = page.getByText("Serial number", { exact: true }).locator("..").locator("dd");
    await expect(serial).toHaveText("P2A0001");
    await client!.close();
    await expect(serial).toHaveText("--");
});
