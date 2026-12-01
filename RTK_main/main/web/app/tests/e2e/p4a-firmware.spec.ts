import { expect, type Page } from "@playwright/test";
import { test } from "./scenario";

const UPLOAD = "Upload and update";
const ROLLBACK = "Switch to the other version";

/** Creates the minimal ESP-IDF-shaped fixture understood by the Python mock. */
function image(version = "2.1.0-mock", project = "rtk_main", bytes = 4096, corrupt = false) {
    const buffer = Buffer.alloc(Math.max(bytes, 288));
    buffer[0] = corrupt ? 0 : 0xe9;
    buffer.writeUInt32LE(0xabcd5432, 32);
    buffer.write(version, 48, 32);
    buffer.write(project, 80, 32);
    return { name: "test.bin", mimeType: "application/octet-stream", buffer: buffer.subarray(0, bytes) };
}

/** Enters Firmware and waits for its independent HTTP snapshot. */
async function open(page: Page, origin: string): Promise<void> {
    await page.goto(origin + "/#/firmware");
    await expect(page.locator("[data-card=firmware-info]")).toContainText("0.1.0-mock");
}

/** Requires a second deliberate action and returns immediately after submission. */
async function confirm(page: Page, name: string): Promise<void> {
    await page.getByRole("button", { name, exact: true }).click();
    await page.getByRole("dialog").getByRole("button", { name: "Confirm" }).click();
}

test("E-19 preflight rejects bad headers, wrong project, empty, truncated and oversized images", async ({ page, scenarioOrigin }) => {
    await open(page, scenarioOrigin);
    const file = page.getByLabel("Choose firmware file");
    const upload = page.getByRole("button", { name: UPLOAD });
    await expect(upload).toBeDisabled();
    for (const [fixture, message] of [
        [image("2", "rtk_main", 4096, true), "The image header is invalid."],
        [image("2", "wrong_project"), "Firmware project mismatch."],
        [image("2", "rtk_main", 0), "Empty or truncated firmware file."],
        [image("2", "rtk_main", 287), "Empty or truncated firmware file."],
        [image("2", "rtk_main", 288), "Empty or truncated firmware file."],
        [image("2", "rtk_main", 2_000_000), "File exceeds the partition limit."],
    ] as const) {
        await file.setInputFiles(fixture);
        await expect(page.getByText(message, { exact: true })).toBeVisible();
        await expect(upload).toBeDisabled();
    }
    await file.setInputFiles(image("0.1.0-mock"));
    await expect(page.getByText("Same version as the running firmware")).toBeVisible();
    await expect(upload).toBeEnabled();
    const disabled = await file.evaluate((node, fixtures) => {
        const input = node as HTMLInputElement;
        for (const bytes of fixtures) {
            const transfer = new DataTransfer();
            transfer.items.add(new File([Uint8Array.from(bytes)], "reselected.bin"));
            input.files = transfer.files;
            input.dispatchEvent(new Event("change"));
        }
        return Array.from(document.querySelectorAll("button"))
            .find((button) => button.textContent?.trim() === "Upload and update")?.disabled;
    }, [Array.from(image("2.1.0-mock").buffer), Array.from(image("3.0.0-mock", "wrong_project").buffer)]);
    expect(disabled).toBe(true);
    await expect(page.getByText("Firmware project mismatch.")).toBeVisible();
    await expect(upload).toBeDisabled();
    await file.setInputFiles(image("4.0.0-mock"));
    await expect(page.getByText(/Image header validated.*4\.0\.0-mock/)).toBeVisible();
    await expect(upload).toBeEnabled();
});

test.describe("E-20/E-22/E-23 confirmed update and rollback", () => {
    test.use({ scenario: "ota-ok", scenarioArgs: ["--ota-slow-kbps", "16"] });

    test("100% waits for acceptance, locks settings across routes, and verifies a fresh boot", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await expect(page.getByRole("button", { name: ROLLBACK })).toBeDisabled();
        await page.getByLabel("Choose firmware file").setInputFiles(image("2.1.0-mock", "rtk_main", 65536));
        const button = page.getByRole("button", { name: UPLOAD });
        await button.click();
        const dialog = page.getByRole("dialog");
        await expect(dialog.getByRole("button", { name: "Cancel" })).toBeFocused();
        await expect(dialog).toContainText("closes Wi-Fi");
        await page.keyboard.press("Escape");
        await expect(dialog).toBeHidden();
        await expect(button).toBeFocused();
        const [post] = await Promise.all([
            page.waitForRequest((request) => request.method() === "POST" && request.url().endsWith("/ota")),
            confirm(page, UPLOAD),
        ]);
        expect(post.headers()["content-type"]).toBe("application/octet-stream");
        await expect(page.locator("#connection")).toHaveText("Upgrading");
        await expect(page.getByText("100% uploaded. Waiting for image verification.")).toBeVisible();
        await expect(page.getByText("Accepted", { exact: true })).toBeHidden();
        await expect(page.getByLabel("Choose firmware file")).toBeDisabled();

        await page.locator(".sidebar").getByRole("link", { name: "System" }).click();
        await expect(page.getByRole("button", { name: "Exit and return to Bluetooth" })).toBeDisabled();
        await page.getByRole("link", { name: "Factory", exact: true }).click();
        await expect(page.getByLabel("Factory unlock token")).toBeDisabled();
        await page.locator(".sidebar").getByRole("link", { name: "Firmware" }).click();
        await expect(page.getByText("Verifying", { exact: true })).toBeVisible();

        await expect(page.getByText("Accepted", { exact: true })).toBeVisible({ timeout: 12000 });
        await expect(page.locator("#connection")).toHaveText("Rebooting");
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeHidden();
        const beforeReload = await page.request.get(scenarioOrigin + "/ota/info");
        expect(beforeReload.ok()).toBe(true);
        await expect.poll(async () => (await (await page.request.get(scenarioOrigin + "/ota/info")).json()).running)
            .toBe("2.1.0-mock");
        await page.reload();
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeVisible();

        await page.getByRole("button", { name: ROLLBACK }).click();
        await expect(dialog).toContainText("disconnects Wi-Fi");
        await expect(dialog).toContainText("Confirm restart");
        await dialog.getByRole("button", { name: "Confirm" }).click();
        await expect(page.getByText("Accepted", { exact: true })).toBeVisible();
        await expect(page.locator("#connection")).toHaveText("Rebooting");
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeHidden();
    });
});

test.describe("E-21/E-23 OTA server failures", () => {
    test.use({ scenario: "ota-fail" });

    test("all upload codes and no_valid_other are localized and keep the original code", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await page.getByLabel("Choose firmware file").setInputFiles(image());
        for (const [code, message] of [
            ["busy", "The receiver is busy."], ["state", "Wait for the running firmware"],
            ["length", "Missing request length"], ["too_large", "File exceeds the partition limit."],
            ["bad_image", "The image header is invalid."], ["validate", "could not verify the image."],
            ["timeout", "operation timed out."], ["aborted", "The update was aborted."], ["flash", "Flash operation failed."],
        ] as const) {
            await test.step(code, async () => {
                if (code === "timeout") {
                    // Chromium 会在复用连接收到 408 时隐式重发，透传 mock 的第一份应答验证 UI。
                    await page.route("**/ota", async (route) => route.fulfill({ response: await route.fetch() }), { times: 1 });
                }
                const response = page.waitForResponse((reply) => reply.url().endsWith("/ota"));
                await confirm(page, UPLOAD);
                expect(await (await response).json()).toMatchObject({ err: code });
                await expect(page.getByText(new RegExp("\\(" + code + "\\)"))).toContainText(message);
                await expect(page.getByRole("progressbar")).toBeHidden();
                await expect(page.getByRole("button", { name: UPLOAD })).toBeEnabled();
            });
        }
        const reply = page.waitForResponse((response) => response.url().endsWith("/ota/rollback"));
        await confirm(page, ROLLBACK);
        expect((await reply).status()).toBe(409);
        await expect(page.getByText(/No bootable firmware.*\(no_valid_other\)/)).toBeVisible();
    });
});

test.describe("E-21 connection and watchdog", () => {
    test.use({ scenario: "ota-stall" });

    test("45 s stall aborts once; network failures and unknown errors stay distinct", async ({ page, scenarioOrigin }) => {
        await page.clock.install();
        await open(page, scenarioOrigin);
        const file = page.getByLabel("Choose firmware file");
        await file.setInputFiles(image());
        let posts = 0;
        page.on("request", (request) => { if (request.url().endsWith("/ota") && request.method() === "POST") posts++; });
        await confirm(page, UPLOAD);
        await expect(page.locator("#connection")).toHaveText("Upgrading");
        await page.clock.runFor(45001);
        await expect(page.getByText(/operation timed out.*\(timeout\)/)).toBeVisible();
        expect(posts).toBe(1);
        await expect(file).toBeEnabled();

        await page.route("**/ota", (route) => route.abort("connectionreset"), { times: 1 });
        await confirm(page, UPLOAD);
        await expect(page.getByText(/Connection lost.*\(disconnected\)/)).toBeVisible();
        expect(posts).toBe(2);
        await page.route("**/ota", (route) => route.fulfill({ status: 409,
            json: { ok: false, err: "future_ota_code" } }), { times: 1 });
        await confirm(page, UPLOAD);
        await expect(page.getByText("future_ota_code (HTTP 409)", { exact: true })).toBeVisible();
        expect(posts).toBe(3);
    });
});

test.describe("E-23 firmware information error", () => {
    test.use({ scenario: "ota-info-fail" });

    test("shows a retry and issues a fresh read only when asked", async ({ page, scenarioOrigin }) => {
        await page.goto(scenarioOrigin + "/#/firmware");
        await expect(page.getByText("Could not load data")).toBeVisible();
        await expect(page.getByText("HTTP 500", { exact: true })).toBeVisible();
        await expect(page.getByRole("button", { name: UPLOAD })).toBeDisabled();
        const retry = page.waitForResponse((response) => response.url().endsWith("/ota/info"));
        await page.getByRole("button", { name: "Retry" }).click();
        expect((await retry).status()).toBe(500);
        await expect(page.getByRole("button", { name: "Retry" })).toBeVisible();
        await page.route("**/ota/info", (route) => route.fulfill({ json: {
            running: "0.1.0-mock", project: "rtk_main", part: "app0",
            state: "valid", other: null, max: 1048576, busy: false,
        } }), { times: 1 });
        await page.getByRole("button", { name: "Retry" }).click();
        await expect(page.getByText("1.00 MB", { exact: true })).toBeVisible();
        await expect(page.getByText("Could not load data")).toBeHidden();
    });
});

test.describe("E-23 rollback busy", () => {
    test.use({ scenario: "ota-busy" });

    test("shows the busy response and does not mark a boot confirmed", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await confirm(page, ROLLBACK);
        await expect(page.getByText(/The receiver is busy.*\(busy\)/)).toBeVisible();
        await expect(page.locator("#connection")).toHaveText("Connected");
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeHidden();
    });
});

test.describe("E-23 pending verification", () => {
    test.use({ scenario: "ota-fail", scenarioArgs: ["--ota-err", "state"] });

    test("blocks a new upload while preserving the option to roll back", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await expect(page.getByText("Awaiting confirmation (pending_verify)", { exact: true })).toBeVisible();
        await page.getByLabel("Choose firmware file").setInputFiles(image());
        await expect(page.getByText("Image header validated", { exact: true })).toBeVisible();
        await expect(page.getByRole("button", { name: UPLOAD })).toBeDisabled();
        await expect(page.getByRole("button", { name: ROLLBACK })).toBeEnabled();
    });
});
