import { expect, test } from "@playwright/test";

test("E-01 packed production page uses three business requests and has no browser errors", async ({ page, baseURL }) => {
    const origin = new URL(baseURL!).origin;
    const requests: string[] = [];
    const external: string[] = [];
    const missing: string[] = [];
    const consoleErrors: string[] = [];
    const exceptions: string[] = [];
    const sent: string[] = [];

    page.on("request", (request) => {
        const url = new URL(request.url());
        // WebSocket 握手由 websocket 事件统计，避免浏览器重复计入。
        if ((url.protocol === "http:" || url.protocol === "https:") && url.origin === origin &&
            url.pathname !== "/favicon.ico") requests.push(request.method() + " " + url.pathname);
    });
    await page.route("**/*", async (route) => {
        if (new URL(route.request().url()).origin === origin) await route.continue();
        else {
            external.push(route.request().url());
            await route.abort();
        }
    });
    page.on("websocket", (socket) => {
        const url = new URL(socket.url());
        if (url.origin.replace(/^ws/, "http") !== origin) external.push(socket.url());
        else requests.push("WS " + url.pathname);
        socket.on("framesent", ({ payload }) => sent.push(String(payload)));
    });
    page.on("response", (response) => { if (response.status() === 404) missing.push(response.url()); });
    page.on("console", (message) => { if (message.type() === "error") consoleErrors.push(message.text()); });
    page.on("pageerror", (error) => exceptions.push(error.message));

    const otaInfo = page.waitForResponse((response) => new URL(response.url()).pathname === "/ota/info");
    const document = await page.goto("/");
    expect(document?.status()).toBe(200);
    expect(document?.headers()["content-encoding"]).toBe("gzip");
    expect((await otaInfo).status()).toBe(200);
    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
    await expect(page.locator("#device-name")).not.toHaveText(/^(?:Unavailable|不可用)?$/);
    await expect(page.locator("#overview-fix")).toContainText("FIXED");
    await expect(page.locator("#hacc")).toHaveText(/^[1-9]\d* mm$/);
    await page.waitForLoadState("networkidle");
    expect(await page.evaluate(() => "__rtkDebug" in window)).toBe(false);
    expect(requests.sort()).toEqual(["GET /", "GET /ota/info", "WS /ws"]);
    expect(sent).toEqual([]);
    expect(external).toEqual([]);
    expect(missing).toEqual([]);
    expect(consoleErrors).toEqual([]);
    expect(exceptions).toEqual([]);
});
