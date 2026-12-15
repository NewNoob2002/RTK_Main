// CA2 证书页端到端：上传、摘要/CN、过期拒绝与删除二次确认。
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { expect, type Page } from "@playwright/test";
import { test } from "./scenario";

const valid = readFileSync(new URL("./fixtures/ca-valid.pem", import.meta.url));
const expired = readFileSync(new URL("./fixtures/ca-expired.pem", import.meta.url));
const validSha = createHash("sha256").update(valid).digest("hex");

/** Opens the certificates route and waits for the first CA snapshot. */
async function openCerts(page: Page, origin: string): Promise<void> {
    await page.goto(origin + "/#/system/certs");
    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
    await expect(page.locator('[data-card="ca-mqtt"] .badge')).toHaveText("Not installed");
}

test.describe("CA certificates page", () => {
    test("uploads a valid CA, shows metadata, rejects an expired CA and deletes after confirmation",
        async ({ page, scenarioOrigin }) => {
            await openCerts(page, scenarioOrigin);
            const mqtt = page.locator('[data-card="ca-mqtt"]');
            const ntrip = page.locator('[data-card="ca-ntrip"]');
            await mqtt.locator('input[type="file"]').setInputFiles({
                name: "ca-valid.pem", mimeType: "application/x-pem-file", buffer: valid,
            });
            const upload = mqtt.getByRole("button", { name: "Upload CA" });
            await expect(upload).toBeEnabled();
            const posted = page.waitForRequest((request) => request.method() === "POST" &&
                request.url().includes("/ca?target=mqtt"));
            await upload.click();
            const request = await posted;
            expect(request.headers()["content-type"]).toBe("application/x-pem-file");
            expect(request.headers()["x-ca-sha256"]).toBe(validSha);
            await expect(mqtt.locator(".badge")).toHaveText("Valid");
            await expect(mqtt).toContainText("P2 Test CA");
            await expect(mqtt.locator(".cert-hash .cert-sha")).toHaveText(validSha);
            await expect(mqtt.locator(".readouts dd").nth(1)).toHaveText("2036-12-04");

            await ntrip.locator('input[type="file"]').setInputFiles({
                name: "ca-expired.pem", mimeType: "application/x-pem-file", buffer: expired,
            });
            await ntrip.getByRole("button", { name: "Upload CA" }).click();
            await expect(page.locator("aside.alert").filter({ hasText: "expired · 7" })).toBeVisible();
            await expect(ntrip.locator(".badge")).toHaveText("Not installed");

            await mqtt.getByRole("button", { name: "Delete CA" }).click();
            const dialog = page.getByRole("dialog");
            await expect(dialog).toContainText("Delete this certificate?");
            await dialog.getByRole("button", { name: "Delete CA" }).click();
            await expect(mqtt.locator(".badge")).toHaveText("Not installed");
        });
});
