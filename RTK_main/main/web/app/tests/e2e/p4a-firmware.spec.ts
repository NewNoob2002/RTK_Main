import { mkdirSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { expect, type Page, type WebSocketRoute } from "@playwright/test";
import { test } from "./scenario";

const SCREENS = fileURLToPath(new URL("../../../../../builds/web-artifacts/p4a-screens/", import.meta.url));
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
    await expect(page.locator("[data-card=firmware-info] dd")).toHaveText([
        "0.1.0-mock (0000000 · a1b2c3d4)", "app0", "Confirmed (valid)", "None", "1.88 MB",
    ]);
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
    test.use({ scenario: "ota-ok", scenarioArgs: ["--ota-slow-kbps", "16", "--unlock-token", "p4a-ota-token"] });

    test("100% waits for acceptance, locks settings across routes, and verifies a fresh boot", async ({ page, scenarioOrigin }) => {
        await page.clock.install();
        let sockets = 0;
        page.on("websocket", (socket) => { if (socket.url().endsWith("/ws")) sockets++; });
        await page.goto(scenarioOrigin + "/#/system/factory");
        await page.getByLabel("Factory unlock token").fill("p4a-ota-token");
        await page.getByRole("button", { name: "Unlock", exact: true }).click();
        await expect(page.getByText("UNLOCKED", { exact: true })).toBeVisible();
        await page.locator(".sidebar").getByRole("link", { name: "Firmware" }).click();
        await expect(page.locator("[data-card=firmware-info]")).toContainText("0.1.0-mock");
        await expect(page.getByRole("button", { name: ROLLBACK })).toBeDisabled();
        const observer = page.waitForEvent("websocket", (socket) => socket.url().endsWith("/ws"));
        await page.evaluate(() => new Promise<void>((resolve, reject) => {
            const socket = new WebSocket(location.origin.replace(/^http/, "ws") + "/ws");
            socket.onopen = () => resolve();
            socket.onerror = () => reject(new Error("observer did not connect"));
        }));
        const observerClosed = (await observer).waitForEvent("close");
        await page.getByLabel("Choose firmware file").setInputFiles(image("2.1.0-mock", "rtk_main", 96 * 1024));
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
        mkdirSync(SCREENS, { recursive: true });
        const themeBtn = page.locator("header .header-theme");
        while (await themeBtn.getAttribute("data-theme-mode") !== "dark") await themeBtn.click();
        await themeBtn.blur();
        await page.screenshot({ path: SCREENS + "firmware-verifying-dark-1280x720.png", animations: "disabled" });
        await expect(page.getByText("Accepted", { exact: true })).toBeHidden();
        await expect(page.getByLabel("Choose firmware file")).toBeDisabled();
        await expect(button).toBeDisabled();

        await page.locator(".sidebar").getByRole("link", { name: "System" }).click();
        await expect(page.getByRole("button", { name: "Exit and return to Bluetooth" })).toBeDisabled();
        await page.getByRole("link", { name: "Factory", exact: true }).click();
        await expect(page.getByLabel("Serial number", { exact: true })).toBeDisabled();
        await expect(page.getByRole("button", { name: "Write serial number" })).toBeDisabled();
        await expect(page.getByRole("button", { name: "Factory reset" })).toBeDisabled();
        for (const name of ["GNSS", "Data Output", "Bluetooth"]) {
            await page.locator(".sidebar").getByRole("link", { name, exact: true }).click();
            await expect(page.locator("main")).toHaveAttribute("data-readonly", "true");
            await expect(page.locator("main fieldset.device-controls")).toHaveAttribute("disabled", "");
        }
        await page.locator(".sidebar").getByRole("link", { name: "Firmware" }).click();
        await expect(page.getByText("Verifying", { exact: true })).toBeVisible();
        await expect(page.locator("[data-card=firmware-info]").getByText("Unavailable")).toBeVisible();

        await expect(page.getByText("Accepted", { exact: true })).toBeVisible({ timeout: 12000 });
        await expect(page.locator("#connection")).toHaveText("Rebooting");
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeHidden();
        for (const [width, height] of [[390, 844], [1280, 720]] as const) {
            await page.setViewportSize({ width, height });
            const positions = await page.locator("main").evaluate((main) => {
                const alert = main.querySelector(":scope > .alert")!.getBoundingClientRect();
                const info = main.querySelector("[data-card=firmware-info]")!.getBoundingClientRect();
                const update = main.querySelector("[data-card=firmware-update]")!.getBoundingClientRect();
                return { sameLeft: alert.left === info.left, sameRight: alert.right === update.right };
            });
            expect(positions).toEqual({ sameLeft: true, sameRight: true });
        }
        await observerClosed;
        await page.clock.runFor(10000);
        expect(sockets).toBe(2);
        await expect.poll(async () => (await (await page.request.get(scenarioOrigin + "/ota/info")).json()).running)
            .toBe("2.1.0-mock");
        await page.reload();
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeVisible();
        await page.getByLabel("Choose firmware file").setInputFiles(image("3.0.0-mock"));
        await expect(page.getByText("Ready", { exact: true })).toBeVisible();
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeHidden();

        let rollbackPosts = 0;
        page.on("request", (request) => { if (request.url().endsWith("/ota/rollback")) rollbackPosts++; });
        await page.getByRole("button", { name: ROLLBACK }).click();
        expect(rollbackPosts).toBe(0);
        await expect(dialog).toContainText("disconnects Wi-Fi");
        await expect(dialog).toContainText("Confirm restart");
        await dialog.getByRole("button", { name: "Confirm" }).click();
        await expect(page.getByText("Accepted", { exact: true })).toBeVisible();
        await expect(page.locator("#connection")).toHaveText("Rebooting");
        await expect(page.getByRole("button", { name: ROLLBACK })).toBeDisabled();
        expect(rollbackPosts).toBe(1);
        await expect(page.getByRole("progressbar")).toBeHidden();
        await expect(page.getByText("Boot Confirmed", { exact: true })).toBeHidden();
    });
});

test.describe("E-21/E-23 OTA server failures", () => {
    test.use({ scenario: "ota-fail" });

    test("all upload codes and no_valid_other are localized and keep the original code", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await page.getByLabel("Choose firmware file").setInputFiles(image());
        for (const [code, message] of [
            ["busy", "The receiver is busy."], ["state", "Wait about 30 seconds"],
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
                await expect(page.getByLabel("Choose firmware file")).toBeEnabled();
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
        await expect(page.locator("main").getByText(/operation timed out.*\(timeout\)/)).toBeVisible();
        expect(posts).toBe(1);
        await expect(file).toBeEnabled();

        await page.route("**/ota", (route) => route.abort("connectionreset"), { times: 1 });
        await confirm(page, UPLOAD);
        await expect(page.getByText(/Connection lost.*\(disconnected\)/)).toBeVisible();
        expect(posts).toBe(2);
        await expect(page.getByRole("progressbar")).toBeHidden();
        await expect(file).toBeEnabled();
        await expect(page.getByRole("button", { name: UPLOAD })).toBeEnabled();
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
        await expect(page.getByText("Wait about 30 seconds for confirmation, then select Retry.", { exact: true })).toBeVisible();
        await page.getByLabel("Choose firmware file").setInputFiles(image());
        await expect(page.getByText("Image header validated", { exact: true })).toBeVisible();
        await expect(page.getByRole("button", { name: UPLOAD })).toBeDisabled();
        await expect(page.getByRole("button", { name: ROLLBACK })).toBeEnabled();
    });
});

test.describe("E-23 receiver without the OTA endpoint", () => {
    test.use({ scenarioArgs: ["--no-ota"] });

    test("shows unsupported after 404 without disabling other pages", async ({ page, scenarioOrigin }) => {
        const info = page.waitForResponse((reply) => reply.url().endsWith("/ota/info"));
        await page.goto(scenarioOrigin + "/#/firmware");
        expect((await info).status()).toBe(404);
        await expect(page.getByText("Not supported", { exact: true })).toBeVisible();
        await expect(page.getByRole("button", { name: UPLOAD })).toBeDisabled();
        await page.locator(".sidebar").getByRole("link", { name: "System" }).click();
        await expect(page.getByRole("button", { name: "Exit and return to Bluetooth" })).toBeEnabled();
    });
});

test("E-19 reports a FileReader failure inline and in the global live region", async ({ page, scenarioOrigin }) => {
    await page.clock.install();
    await page.addInitScript(() => {
        FileReader.prototype.readAsArrayBuffer = function () {
            setTimeout(() => this.dispatchEvent(new ProgressEvent("loadend")), 0);
        };
    });
    await open(page, scenarioOrigin);
    await page.getByLabel("Choose firmware file").setInputFiles(image());
    await expect(page.locator("main").getByText("Could not read the selected file.")).toBeVisible();
    await expect(page.getByRole("button", { name: UPLOAD })).toBeDisabled();
    await page.clock.runFor(6000);
    await expect(page.locator('[aria-live="polite"]')).toContainText("Could not read the selected file.");
});

test("E-20 confirmation expires after three seconds and a replacement hello disarms it", async ({ page, scenarioOrigin }) => {
    let client: WebSocketRoute | undefined;
    await page.clock.install();
    await page.routeWebSocket("**/ws", (socket) => { client = socket; socket.connectToServer(); });
    let posts = 0;
    page.on("request", (request) => { if (request.method() === "POST" && request.url().endsWith("/ota")) posts++; });
    await open(page, scenarioOrigin);
    const file = page.getByLabel("Choose firmware file");
    const upload = page.getByRole("button", { name: UPLOAD });
    const dialog = page.getByRole("dialog");
    await file.setInputFiles(image());
    await upload.click();
    await expect(dialog).toBeVisible();
    // 墙上时间回拨不影响单调时钟计算的确认期限。
    await page.clock.setSystemTime(new Date("2020-01-01"));
    await page.clock.runFor(3100);
    await expect(dialog).toBeHidden();
    await expect(upload).toBeFocused();

    await upload.click();
    await expect(dialog).toBeVisible();
    client!.send(JSON.stringify({ t: "hello", proto: 1, fw: "0.1.0-mock", bt_name: "New session" }));
    await expect(page.locator("#device-name")).toHaveText("New session");
    await expect(dialog).toBeHidden();
    await expect(upload).toBeEnabled();
    expect(posts).toBe(0);
});

test.describe("E-21 restores transport after upload failure", () => {
    test.use({ scenario: "ota-stall" });

    for (const loss of ["close", "bye", "page-exit"] as const) {
        test("holds reconnect for " + loss + " until the upload ends", async ({ page, scenarioOrigin }) => {
            let client: WebSocketRoute | undefined;
            let sockets = 0;
            let fail!: () => void;
            const failed = new Promise<void>((resolve) => { fail = resolve; });
            if (loss !== "page-exit") {
                await page.route("**/ota", async (route) => {
                    await failed;
                    await route.fulfill({ status: 503, json: { ok: false, err: "aborted" } });
                });
            }
            await page.clock.install();
            await page.routeWebSocket("**/ws", (socket) => {
                sockets++;
                client = socket;
                socket.connectToServer();
            });
            await open(page, scenarioOrigin);
            await page.getByLabel("Choose firmware file").setInputFiles(image());
            await confirm(page, UPLOAD);
            await expect(page.locator("#connection")).toHaveText("Upgrading");
            if (loss === "bye") client!.send(JSON.stringify({ t: "bye", reason: "idle" }));
            else await client!.close();
            await expect(page.locator("#connection")).toHaveAttribute("data-state", "offline");
            await expect(page.locator("#connection")).toHaveText("Upgrading");
            await page.clock.runFor(9000);
            expect(sockets).toBe(1);
            if (loss === "page-exit") {
                // 上传在后台继续：离开 Firmware 视图不得恢复 WS 重连（V1 otaUploading 保护）。
                await page.locator(".sidebar").getByRole("link", { name: "System" }).click();
                await page.clock.runFor(9000);
                expect(sockets).toBe(1);
                await expect(page.locator("#connection")).toHaveAttribute("data-state", "offline");
                await expect(page.locator("#connection")).toHaveText("Upgrading");
                await expect(page.getByRole("button", { name: "Exit and return to Bluetooth" })).toBeDisabled();
                await page.getByRole("link", { name: "Factory", exact: true }).click();
                await expect(page.getByLabel("Factory unlock token")).toBeDisabled();
                await expect(page.getByRole("button", { name: "Unlock", exact: true })).toBeDisabled();
            } else {
                fail();
                await expect(page.locator("#connection")).toHaveText("Connected");
                await expect(page.locator("main").getByText(/The update was aborted.*\(aborted\)/)).toBeVisible();
                await expect(page.getByRole("progressbar")).toBeHidden();
                await expect(page.getByRole("button", { name: UPLOAD })).toBeEnabled();
                expect(sockets).toBe(2);
            }
        });
    }

    test("native total timeout clears progress and unlocks the page", async ({ page, scenarioOrigin }) => {
        await page.addInitScript(() => {
            const timeout = Object.getOwnPropertyDescriptor(XMLHttpRequest.prototype, "timeout")!;
            Object.defineProperty(XMLHttpRequest.prototype, "timeout", {
                ...timeout,
                set(value: number) {
                    if (value === 180000) document.documentElement.dataset.testUploadTimeout = String(value);
                    timeout.set!.call(this, value === 180000 ? 1400 : value);
                },
            });
        });
        await open(page, scenarioOrigin);
        await page.getByLabel("Choose firmware file").setInputFiles(image());
        await confirm(page, UPLOAD);
        await expect(page.locator("html")).toHaveAttribute("data-test-upload-timeout", "180000");
        await expect(page.locator("main").getByText(/operation timed out.*\(timeout\)/)).toBeVisible();
        await expect(page.getByRole("progressbar")).toBeHidden();
        await expect(page.getByRole("button", { name: UPLOAD })).toBeEnabled();
    });
});

test("E-20 shows an intermediate upload byte count under throttling", async ({ page, scenarioOrigin }) => {
    await open(page, scenarioOrigin);
    const cdp = await page.context().newCDPSession(page);
    await cdp.send("Network.emulateNetworkConditions", {
        offline: false, latency: 0, downloadThroughput: -1, uploadThroughput: 128 * 1024,
    });
    await page.getByLabel("Choose firmware file").setInputFiles(image("2.1.0-mock", "rtk_main", 512 * 1024));
    await confirm(page, UPLOAD);
    await expect(page.getByText("Uploading", { exact: true })).toBeVisible();
    await expect(page.getByText(/^[1-9]\d?% · .* \/ 512\.0 KB$/)).toBeVisible();
    await expect(page.getByText("Accepted", { exact: true })).toBeVisible({ timeout: 10000 });
    await cdp.detach();
});

test("P4a Firmware Chinese 360 px and confirmation/error screenshots", async ({ page, scenarioOrigin }) => {
    mkdirSync(SCREENS, { recursive: true });
    await page.setViewportSize({ width: 360, height: 640 });
    await page.addInitScript(() => {
        localStorage.setItem("rtk.lang", "zh");
        localStorage.setItem("rtk.theme", "light");
    });
    await open(page, scenarioOrigin);
    await expect(page.getByRole("heading", { level: 1, name: "固件" })).toBeVisible();
    expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBe(360);
    await page.screenshot({ path: SCREENS + "firmware-zh-light-360x640.png", animations: "disabled" });

    const picker = page.getByLabel("选择固件文件");
    await picker.setInputFiles(image());
    await page.getByRole("button", { name: "上传并更新" }).click();
    await expect(page.getByRole("dialog")).toBeVisible();
    await page.screenshot({ path: SCREENS + "firmware-confirm-zh-light-360x640.png", animations: "disabled" });
    await page.keyboard.press("Escape");
    await picker.setInputFiles(image("3.0", "wrong_project"));
    await expect(page.locator("main").getByText("固件项目不匹配。", { exact: true })).toBeVisible();
    await page.screenshot({ path: SCREENS + "firmware-error-zh-light-360x640.png", animations: "disabled" });
});
