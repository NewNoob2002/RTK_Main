import { expect, test as base, type Page } from "@playwright/test";
import { test } from "./scenario";

const GALLERY = "http://127.0.0.1:" + (process.env.WV2_GALLERY_PORT ?? "8788") + "/#/dev/components";
const VIEWPORTS = [[360, 640], [390, 844], [412, 915], [768, 1024], [1024, 768], [1280, 800], [1440, 900], [1920, 1080]] as const;

/** Opens a page from the real mock and waits for the WS hello to be rendered. */
async function open(page: Page, path = "/"): Promise<void> {
    await page.goto(path);
    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
}

/** Cycles the header theme button until the desired mode is active. */
async function theme(page: Page, value: "light" | "dark" | "system"): Promise<void> {
    const btn = page.locator("header .header-theme");
    for (let i = 0; i < 4; i++) {
        if (await btn.getAttribute("data-theme-mode") === value) return;
        await btn.click();
    }
    await expect(btn).toHaveAttribute("data-theme-mode", value);
}

/** Opens a page through the responsive controls and verifies the heading receives focus. */
async function navigate(page: Page, path: string, width: number, label: string): Promise<void> {
    let link = page.locator('.sidebar nav a[href="#/' + path + '"]');
    if (width < 768) {
        const direct = ["overview", "gnss", "output", "ntrip"].includes(path);
        if (!direct) await page.getByRole("button", { name: "More", exact: true }).click();
        link = page.locator((direct ? ".bottom-tabs" : ".drawer") + ' a[href="#/' + path + '"]');
    }
    await link.click();
    const heading = page.getByRole("heading", { level: 1, name: label, exact: true });
    await expect(heading).toBeFocused();
    await expect(page).toHaveTitle(label + " | SingularXYZ RTK");
}

/** Checks layout overflow without hiding or clipping wide content. */
async function noOverflow(page: Page): Promise<void> {
    expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(
        page.viewportSize()!.width);
}

const fixes = [
    ["normal", "FIXED", "primary", "check", /^[1-9]\d* mm$/],
    ["nofix", "NO FIX", "danger", "dash", null],
    ["single", "SINGLE", "warn", "ring", "2.20 m"],
    ["float", "FLOAT", "info", "diamond", "180 mm"],
    ["fixed", "FIXED", "primary", "check", "12 mm"],
] as const;
for (const [scenario, label, tone, shape, hacc] of fixes) {
    test.describe("E-03 " + scenario, () => {
        test.use({ scenario });
        test("renders positioning quality, colors, marks and available measurements", async ({ page, scenarioOrigin }) => {
            await open(page, scenarioOrigin);
            const fix = page.locator("#overview-fix .badge");
            await expect(fix).toHaveText(label);
            await expect(fix).toHaveAttribute("data-tone", tone);
            await expect(fix).toHaveAttribute("data-shape", shape);
            await expect(fix).toHaveCSS("background-color", {
                primary: "rgb(20, 108, 46)", danger: "rgb(186, 26, 26)",
                warn: "rgb(138, 80, 0)", info: "rgb(0, 99, 155)",
            }[tone]);
            await expect(fix.locator(".badge-mark")).toBeVisible();
            const mark = fix.locator(".badge-mark");
            if (shape === "check") await expect(mark.locator("svg")).toBeVisible();
            else expect(await mark.evaluate((el) => getComputedStyle(el, "::before").content)).toBe('""');
            await expect(page.locator("#header-fix")).toHaveText(label);
            if (hacc === null) await expect(page.locator("#hacc")).toBeHidden();
            else await expect(page.locator("#hacc")).toHaveText(hacc);
            await expect(page.locator("#fix-validity")).toHaveText(label === "NO FIX" ? "No valid position" : "Valid position");
            for (const value of ["UM980", "running", "P2A0001", "Wi-Fi configuration", "8"]) {
                await expect(page.getByText(value, { exact: true }).first()).toBeVisible();
            }
        });
    });
}

test.describe("E-03 receiver failure", () => {
    test.use({ scenario: "gnss-fail" });
    test("shows failure and hides missing readings without a fabricated fix or placeholder", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await expect(page.getByText("The GNSS module reported a failure.")).toBeVisible();
        await expect(page.locator("#hacc")).toBeHidden();
        await expect(page.locator("#overview-fix .badge")).toHaveText("Unavailable");
        await expect(page.locator(".solution-strip")).not.toContainText("--");
    });
});

base("E-26 theme choices persist, drawer follows tonal theme, and System tracks media changes", async ({ page }) => {
    await open(page);
    const root = page.locator("html");
    const bg = page.locator("body");
    const side = page.locator(".sidebar");
    await expect(root).not.toHaveAttribute("data-theme", /./);
    await expect(side).toHaveCSS("background-color", "rgb(243, 243, 250)");
    await theme(page, "dark");
    await expect(root).toHaveAttribute("data-theme", "dark");
    await expect(bg).toHaveCSS("background-color", "rgb(17, 19, 24)");
    await expect(side).toHaveCSS("background-color", "rgb(26, 27, 32)");
    await page.reload();
    await expect(root).toHaveAttribute("data-theme", "dark");
    await theme(page, "light");
    await expect(bg).toHaveCSS("background-color", "rgb(249, 249, 255)");
    await expect(side).toHaveCSS("background-color", "rgb(243, 243, 250)");
    await theme(page, "system");
    await expect(root).not.toHaveAttribute("data-theme", /./);
    await page.emulateMedia({ colorScheme: "dark" });
    await expect(bg).toHaveCSS("background-color", "rgb(17, 19, 24)");
    await expect(side).toHaveCSS("background-color", "rgb(26, 27, 32)");
    await page.emulateMedia({ colorScheme: "light" });
    await expect(bg).toHaveCSS("background-color", "rgb(249, 249, 255)");
    await expect(side).toHaveCSS("background-color", "rgb(243, 243, 250)");
});

base("E-26 storage-off keeps the portal and local controls usable", async ({ page }) => {
    const errors: Error[] = [];
    page.on("pageerror", (error) => errors.push(error));
    await page.addInitScript(() => {
        Object.defineProperty(window, "localStorage", { get() { throw new Error("storage-off"); } });
    });
    await open(page, "/#/system");
    await theme(page, "dark");
    await expect(page.locator("html")).toHaveAttribute("data-theme", "dark");
    await page.locator("main").getByLabel("Language", { exact: true }).selectOption("zh");
    await expect(page.locator("html")).toHaveAttribute("lang", "zh-CN");
    await page.reload();
    await expect(page.locator("html")).not.toHaveAttribute("data-theme", /./);
    await expect(page.locator("html")).toHaveAttribute("lang", "en");
    expect(errors).toEqual([]);
});

base("E-27 360 px bilingual UI retains protocol readings and wraps long text", async ({ page }) => {
    await page.setViewportSize({ width: 360, height: 640 });
    await page.addInitScript(() => {
        Object.defineProperty(navigator, "language", { value: "zh-CN" });
    });
    await open(page, "/#/system");
    await expect(page.getByRole("heading", { level: 1, name: "系统" })).toBeVisible();
    await page.locator("main").getByLabel("语言", { exact: true }).selectOption("en");
    await expect(page.getByRole("heading", { level: 1, name: "System" })).toBeVisible();
    await page.locator("main").getByLabel("Language", { exact: true }).selectOption("zh");
    await page.reload();
    await expect(page.getByRole("heading", { level: 1, name: "系统" })).toBeVisible();
    await page.locator('.bottom-tabs a[href="#/overview"]').click();
    await expect(page.locator("#header-fix")).toHaveText("FIXED");
    await expect(page.getByText("running", { exact: true })).toBeVisible();
    await expect(page.getByText("UM980", { exact: true })).toBeVisible();
    await expect(page.getByText("P2A0001", { exact: true })).toBeVisible();

    const name = "长型号_RX-" + "ABCDEFGHIJKLMNOPQRSTUVWXYZ".repeat(4);
    await page.routeWebSocket("**/ws", (client) => {
        const server = client.connectToServer();
        server.onMessage((message) => {
            if (typeof message === "string" && message.includes('"t":"hello"')) {
                client.send(JSON.stringify({ ...JSON.parse(message), bt_name: name }));
            } else client.send(message);
        });
    });
    await page.reload();
    const wrappedName = page.locator('[data-card="device"]').getByText(name, { exact: true });
    await expect(wrappedName).toBeVisible();
    await expect(page.locator("#header-fix")).toBeVisible();
    await expect(page.locator("#connection")).toHaveText("已连接");
    const nameBox = await wrappedName.boundingBox();
    expect(nameBox!.height).toBeGreaterThan(32);
    await noOverflow(page);
});

base.describe("keyboard and touch gallery", () => {
    base.use({ hasTouch: true });
    base("E-30 keyboard dialog focus, tab arrows, disclosure and narrow table", async ({ page }) => {
        await open(page, GALLERY);
        await expect(page.getByRole("heading", { level: 1 })).toHaveText("Component gallery");
        const trigger = page.getByRole("button", { name: "Open dialog" });
        await trigger.focus();
        await page.keyboard.press("Enter");
        const modal = page.getByRole("dialog");
        const cancel = modal.getByRole("button", { name: "Cancel" });
        const confirm = modal.getByRole("button", { name: "Confirm", exact: true });
        await expect(cancel).toBeFocused();
        await page.keyboard.press("Shift+Tab");
        await expect(confirm).toBeFocused();
        await page.keyboard.press("Tab");
        await expect(cancel).toBeFocused();
        await page.keyboard.press("Escape");
        await expect(modal).toBeHidden();
        await expect(trigger).toBeFocused();
        const tabs = page.getByRole("tablist").getByRole("tab");
        await tabs.first().focus();
        await page.keyboard.press("ArrowRight");
        await expect(tabs.nth(1)).toBeFocused();
        await expect(tabs.nth(1)).toHaveAttribute("aria-selected", "true");
        const table = page.getByRole("table", { name: "Satellites" });
        await expect(table.locator("tbody tr").first()).toHaveCSS("display", "table-row");
        await page.setViewportSize({ width: 390, height: 844 });
        await expect(table.locator("tbody tr").first()).toHaveCSS("display", "block");
        await expect(table.locator(".cell-label").first()).toBeVisible();
        await noOverflow(page);
        const more = page.locator(".mobile-navigation").getByRole("button", { name: "More", exact: true });
        await more.focus();
        await page.keyboard.press("Enter");
        await expect(page.getByRole("button", { name: "Close", exact: true })).toBeFocused();
        await page.keyboard.press("Escape");
        await expect(more).toBeFocused();
        const help = page.getByRole("button", { name: "Link quality information" });
        await help.scrollIntoViewIfNeeded();
        const following = page.locator(".tooltip + .gallery-grid");
        const before = await following.evaluate((el) => el.getBoundingClientRect().top + window.scrollY);
        await help.tap();
        const tooltip = page.getByRole("tooltip");
        await expect(tooltip).toBeVisible();
        await expect(tooltip).toHaveCSS("position", "absolute");
        expect(await following.evaluate((el) => el.getBoundingClientRect().top + window.scrollY)).toBe(before);
        await noOverflow(page);
    });
});

base("E-33 global Upgrading, Rebooting and prefer-reduced-motion feedback", async ({ page }) => {
    await page.emulateMedia({ reducedMotion: "reduce" });
    await open(page, GALLERY);
    const preview = page.getByLabel("Preview receiver state");
    const input = page.getByLabel("Receiver name");
    await expect(input).toBeEnabled();
    await preview.selectOption("ota.uploading");
    await expect(page.locator("#connection")).toHaveText("Upgrading");
    await expect(input).toBeDisabled();
    await preview.selectOption("rebooting");
    await expect(page.locator("#connection")).toHaveText("Rebooting");
    await expect(input).toBeDisabled();
    await preview.selectOption("idle");
    await expect(input).toBeEnabled();
    await page.getByRole("button", { name: "Open dialog" }).click();
    await expect(page.getByRole("dialog")).toHaveCSS("animation-name", "none");
});

for (const appearance of ["Light", "Dark"] as const) {
    base("review: " + appearance + " control states apply opacity once, including the shell lock", async ({ page }) => {
        await open(page, GALLERY);
        await theme(page, appearance === "Light" ? "light" : "dark");
        const form = page.getByRole("region", { name: "Form controls" });
        for (const state of ["disabled", "readonly", "pending"]) {
            const fields = form.locator('.field[data-control="' + state + '"]');
            await expect(fields).toHaveCount(3);
            for (const field of await fields.all()) await expect(field).toHaveCSS("opacity", "0.58");
            for (const control of await fields.locator("input, select, button").all()) {
                await expect(control).toHaveCSS("opacity", "1");
            }
        }

        const radios = form.getByRole("radiogroup").first();
        const inactive = radios.locator('input[value="10"] + span');
        const available = radios.locator('input[value="1"] + span');
        await expect(radios).toHaveCSS("opacity", "1");
        await expect(radios.getByRole("radio", { name: "10 Hz" })).toBeDisabled();
        await expect(inactive).toHaveCSS("opacity", "0.58");
        await expect(available).toHaveCSS("opacity", "1");
        const onOff = form.getByRole("switch", { name: "GGA gate" });
        const check = form.getByRole("checkbox", { name: "Satellites" });
        const pending = form.locator('.toggle-switch[data-control="pending"]').getByRole("switch");
        await expect(pending).toBeDisabled();
        await expect(onOff).toBeEnabled();
        await onOff.press("Space");
        await expect(onOff).toHaveAttribute("aria-checked", "true");
        await expect(check).toBeEnabled();

        const operation = page.getByLabel("Preview receiver state");
        await operation.selectOption("ota.uploading");
        for (const control of [onOff, check]) {
            await expect(control).toBeDisabled();
            await expect(control).toHaveCSS("opacity", "0");
            await expect(control.locator("..")).toHaveCSS("opacity", "0.58");
            await expect(control.locator("..")).toHaveCSS("cursor", "default");
        }
        await expect(radios.getByRole("radio", { name: "1 Hz" })).toBeDisabled();
        await expect(radios).toHaveCSS("opacity", "0.58");
        await expect(inactive).toHaveCSS("opacity", "1");
        await expect(available).toHaveCSS("opacity", "1");
        await expect(available).toHaveCSS("cursor", "default");
        await operation.selectOption("idle");
        await expect(onOff).toBeEnabled();
        await expect(radios).toHaveCSS("opacity", "1");
        await expect(inactive).toHaveCSS("opacity", "0.58");
    });
}

test.describe("E-33 offline", () => {
    test.use({ scenario: "disconnect", scenarioArgs: ["--scenario-delay-s", "1"] });
    test("clears readings and locks page controls after the real mock disconnects", async ({ page, scenarioOrigin }) => {
        await open(page, scenarioOrigin);
        await expect(page.locator("#hacc")).toBeVisible();
        await expect(page.locator("#connection")).toHaveAttribute("data-state", "offline");
        await expect(page.locator("#hacc")).toBeHidden();
        await expect(page.getByText("Device controls are read-only. Check", { exact: false })).toBeVisible();
        await navigate(page, "gnss", 1280, "GNSS");
        await expect(page.locator("main fieldset")).toHaveJSProperty("disabled", true);
        await expect(page.locator("header .header-theme")).toBeEnabled();
    });
});

base("E-34 card layout survives navigation and reload and resets from System", async ({ page }) => {
    await open(page);
    const toggle = page.getByRole("button", { name: "Correction" });
    await toggle.click();
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
    await navigate(page, "system", 1280, "System");
    await navigate(page, "overview", 1280, "Overview");
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
    await page.reload();
    await expect(toggle).toHaveAttribute("aria-expanded", "false");
    await navigate(page, "system", 1280, "System");
    await page.getByRole("button", { name: "Reset card layout" }).click();
    await expect(page.getByText("Card layout reset")).toBeVisible();
    await navigate(page, "overview", 1280, "Overview");
    await expect(toggle).toHaveAttribute("aria-expanded", "true");
});

test.describe("responsive navigation with cellular capabilities", () => {
    test.use({ scenario: "cell-offline" });
    for (const [width, height] of VIEWPORTS) {
        test(width + "×" + height + " has no horizontal overflow and reaches all visible routes", async ({ page, scenarioOrigin }) => {
            await page.setViewportSize({ width, height });
            await open(page, scenarioOrigin);
            const routes = [["gnss", "GNSS"], ["output", "Data Output"], ["diagnostics", "Diagnostics"],
                ["network", "Network"], ["ntrip", "Correction"], ["bluetooth", "Bluetooth"], ["firmware", "Firmware"],
                ["system", "System"]] as const;
            await noOverflow(page);
            if (width < 768) {
                const tabs = page.locator(".bottom-tabs .nav-link");
                await expect(tabs).toHaveCount(5);
                const targets = await page.locator(".bottom-tabs .nav-link, main .card-toggle")
                    .evaluateAll((nodes) => nodes.map((node) => node.getBoundingClientRect().height));
                expect(targets.every((target) => target >= 44)).toBe(true);
            }
            if (width >= 768 && width < 1024) {
                await expect(page.locator('.sidebar a[href="#/gnss"]')).toHaveAttribute("title", "GNSS");
                await expect(page.locator('.sidebar a[href="#/gnss"]')).toHaveAttribute("aria-label", "GNSS");
            }
            for (const [route, label] of routes) {
                await navigate(page, route, width, label);
                await noOverflow(page);
            }
            await page.getByRole("link", { name: "Factory", exact: true }).click();
            await expect(page.getByRole("heading", { level: 1, name: "Factory" })).toBeFocused();
            await expect(page).toHaveURL(/#\/system\/factory$/);
            await expect(page.locator('nav a[href="#/system/factory"]')).toHaveCount(0);
            await expect(page.locator('nav a[href="#/satellites"], nav a[href="#/position"]')).toHaveCount(0);
            await noOverflow(page);
            await navigate(page, "overview", width, "Overview");
        });
    }
});

test.describe("R1 alias and missing-field fidelity", () => {
    test.use({ scenario: "fixed" });
    test("supports #/correction alias and omits missing Overview fields without placeholders", async ({ page, scenarioOrigin }) => {
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            server.onMessage((raw) => {
                if (typeof raw === "string") {
                    const frame = JSON.parse(raw);
                    if (frame.t === "status" && frame.gnss) {
                        delete frame.gnss.sats;
                        delete frame.gnss.hacc_mm;
                        delete frame.gnss.hz;
                        ws.send(JSON.stringify(frame));
                        return;
                    }
                }
                ws.send(raw);
            });
            ws.onMessage((msg) => server.send(msg));
        });
        await open(page, scenarioOrigin + "/#/overview");
        await expect(page.locator("#overview-fix .badge")).toHaveText("FIXED");
        await expect(page.locator("#hacc")).toBeHidden();
        await expect(page.locator("#header-sats")).toBeHidden();
        await expect(page.locator("#header-hacc")).toBeHidden();
        await expect(page.locator(".solution-strip")).not.toContainText("--");
        // 缺失的卫星数/更新率整格隐藏，而非显示 0；差分龄期是真实字段，不在此列。
        await expect(page.locator(".solution-cell", { hasText: "Satellites used" })).toBeHidden();
        await expect(page.locator(".solution-cell", { hasText: "Update rate" })).toBeHidden();

        await page.goto(scenarioOrigin + "/#/correction");
        await expect(page.getByRole("heading", { level: 1, name: "Correction" })).toBeVisible();
        // 仅手簿链路的机型：4G、Wi-Fi STA、电台卡保留但置灰并标"不支持"；Wi-Fi 模式下蓝牙关闭。
        const cards = page.locator(".link-grid .link-card");
        await expect(cards).toHaveCount(4);
        await expect(page.locator('.link-card[data-unsupported="true"]')).toHaveCount(3);
        await expect(page.locator('.link-card[data-unsupported="true"] .link-unsup')).toHaveText(
            ["Not supported", "Not supported", "Not supported"]);
        await expect(cards.nth(3)).toContainText("BT off in Wi-Fi mode");
    });
});
