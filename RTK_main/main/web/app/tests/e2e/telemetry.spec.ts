import { expect, type Page } from "@playwright/test";
import { test } from "./scenario";

const telemetryCommands = (page: Page): string[] => {
    const commands: string[] = [];
    page.on("websocket", (socket) => socket.on("framesent", ({ payload }) => {
        const frame = JSON.parse(String(payload));
        if (frame.t === "cmd" && frame.name.startsWith("tele.")) commands.push(frame.name);
    }));
    return commands;
};

test.describe("fixed telemetry", () => {
    test.use({ scenario: "fixed" });

    test("filters satellites, shows position and keeps one subscription while switching through More", async ({ page, scenarioOrigin }) => {
        await page.setViewportSize({ width: 390, height: 844 });
        const commands = telemetryCommands(page);
        await page.goto(scenarioOrigin + "/#/satellites");
        await expect(page.getByRole("img", { name: /Sky view.*In view 30, Tracked 26/ })).toBeVisible();
        const table = page.getByRole("table", { name: "Satellite list" });
        await expect(table.getByRole("row")).toHaveCount(31);
        await expect(table.getByText("Unavailable", { exact: true })).toHaveCount(4);
        await expect(table.getByText("Not tracked")).toHaveCount(4);
        await page.getByRole("combobox", { name: "Constellation" }).selectOption("0");
        await expect(table.getByRole("row")).toHaveCount(9);
        await table.getByRole("button", { name: "GPS 3", exact: true }).press("Enter");
        await expect(page.getByRole("region", { name: "Satellite details" })).toContainText("GPS 3");
        await page.getByRole("button", { name: "More" }).click();
        await page.getByRole("link", { name: "Position", exact: true }).click();
        await expect(page.getByRole("heading", { name: "Position", exact: true })).toBeFocused();
        const coords = page.getByRole("region", { name: "Coordinates" });
        await expect(coords).toContainText(/31\.234\d{6}°/);
        await expect(coords).toContainText(/2\.4\d\d m/);
        await expect(coords).toContainText("-9.876 m");
        await expect(page.getByRole("region", { name: "Position quality" })).toContainText("Unavailable");
        await expect(page.getByRole("region", { name: "Solution details" })).toContainText("1234");
        await expect(page.getByRole("img", { name: "HACC · mm" })).toBeVisible();
        await expect(page.locator(".enu-latest")).toBeVisible();
        await page.getByRole("button", { name: "Clear history" }).click();
        await expect(page.getByText("No samples yet.").first()).toBeVisible();
        await expect.poll(() => commands.slice()).toEqual(["tele.on"]);
        await page.locator(".bottom-tabs").getByRole("link", { name: "Overview", exact: true }).click();
        await expect.poll(() => commands.slice()).toEqual(["tele.on", "tele.off"]);
        await page.getByRole("button", { name: "More" }).click();
        await page.getByRole("link", { name: "Satellites", exact: true }).click();
        await expect(table).toBeVisible();
        await expect.poll(() => commands.slice()).toEqual(["tele.on", "tele.off", "tele.on"]);
    });

    test("does not redraw charts in a hidden tab and resubscribes on reconnect", async ({ page, scenarioOrigin }) => {
        let closeSocket: (() => void) | undefined;
        let positions = 0;
        let sockets = 0;
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            sockets++;
            closeSocket = () => server.close();
            server.onMessage((raw) => {
                if (JSON.parse(String(raw)).t === "pos") positions++;
                ws.send(raw);
            });
        });
        const commands = telemetryCommands(page);
        await page.goto(scenarioOrigin + "/#/position");
        await expect(page.locator(".enu-latest")).toBeVisible();
        const previous = await page.locator(".position-trends").innerHTML();
        const last = positions;
        await page.evaluate(() => {
            Object.defineProperty(document, "visibilityState", { configurable: true, value: "hidden" });
            document.dispatchEvent(new Event("visibilitychange"));
        });
        await expect.poll(() => positions).toBeGreaterThan(last + 1);
        expect(await page.locator(".position-trends").innerHTML()).toBe(previous);
        await page.evaluate(() => {
            Object.defineProperty(document, "visibilityState", { configurable: true, value: "visible" });
            document.dispatchEvent(new Event("visibilitychange"));
        });
        await expect.poll(() => page.locator(".position-trends").innerHTML()).not.toBe(previous);
        closeSocket?.();
        await expect.poll(() => sockets).toBe(2);
        await expect.poll(() => commands.slice()).toEqual(["tele.on", "tele.on"]);
        await expect(page.locator(".enu-latest")).toBeVisible();
        await expect(page.locator(".enu-sample")).toHaveCount(0);
    });
});

test.describe("empty telemetry", () => {
    test.use({ scenario: "none" });
    test("displays the empty satellite snapshot and unavailable position fields", async ({ page, scenarioOrigin }) => {
        await page.goto(scenarioOrigin + "/#/satellites");
        await expect(page.getByText("The receiver reports no satellites in view.")).toBeVisible();
        await expect(page.locator(".telemetry-stats .solution-value")).toHaveText(["0", "0", "0"]);
        await expect(page.getByRole("table", { name: "Satellite list" })).toHaveCount(0);
        await page.getByRole("link", { name: "Position", exact: true }).click();
        const coordinates = page.getByRole("region", { name: "Coordinates" });
        await expect(coordinates).toContainText("NO FIX");
        await expect(coordinates.locator("dd")).toHaveText(new Array(5).fill("Unavailable"));
        await expect(page.getByRole("button", { name: "Clear history" })).toBeDisabled();
    });
});

test("old firmware routes show the support state without sending commands", async ({ page, scenarioOrigin }) => {
    const commands = telemetryCommands(page);
    await page.goto(scenarioOrigin + "/#/satellites");
    await expect(page.getByRole("heading", { name: "Requires firmware support" })).toBeVisible();
    await page.evaluate(() => { location.hash = "#/position"; });
    await expect(page.getByRole("heading", { name: "Position", exact: true })).toBeVisible();
    await expect(page.getByRole("heading", { name: "Requires firmware support" })).toBeVisible();
    expect(commands).toEqual([]);
});

test("an advertised stream with an unsupported command falls back to the firmware state", async ({ page, scenarioOrigin }) => {
    await page.routeWebSocket("**/ws", (ws) => {
        const server = ws.connectToServer();
        server.onMessage((raw) => {
            const frame = JSON.parse(String(raw));
            if (frame.t === "hello") frame.caps.tele = ["sats", "pos"];
            if (frame.t === "ack" && !frame.ok) delete frame.err;
            ws.send(JSON.stringify(frame));
        });
    });
    const commands = telemetryCommands(page);
    await page.goto(scenarioOrigin + "/#/position");
    await expect(page.getByRole("heading", { name: "Requires firmware support" })).toBeVisible();
    expect(commands).toEqual(["tele.on"]);
});
