// F3b-ui 围栏页端到端验收：编辑、删除、SVG 预览、报警档案、改动记录与外部变化横幅。
import { expect, type Page } from "@playwright/test";
import { test } from "./scenario";

/** Opens the fence route and waits for the hello and first list. */
async function openFence(page: Page, origin: string): Promise<void> {
    await page.goto(origin + "/#/fence");
    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
    await expect(page.locator("[data-card=fx-sl] tbody tr")).toHaveCount(10);
}
const row = (page: Page, i: number) => page.locator("[data-card=fx-sl] tbody tr").nth(i);

test.describe("F3b fence page", () => {
    test.use({ scenario: "fence" });

    test("lists ten slots, previews the polygon offline and sends time.sync silently", async ({ page, scenarioOrigin }) => {
        const sent: string[] = [];
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            ws.onMessage((msg) => { if (typeof msg === "string") sent.push(msg); server.send(msg); });
            server.onMessage((msg) => ws.send(msg));
        });
        const requests: string[] = [];
        page.on("request", (r) => requests.push(r.url()));
        await openFence(page, scenarioOrigin);
        await expect.poll(() => sent.some((m) => /"name":"time.sync".*"epoch_ms":\d{13}/.test(m))).toBe(true);
        await expect(page.locator(".toast")).toHaveCount(0);
        await expect(row(page, 0)).toContainText("Field-A");
        await expect(row(page, 3)).toContainText("Gate");
        await expect(row(page, 7)).toContainText("工地B");
        await expect(row(page, 1)).toContainText("Slot is empty");
        await expect(page.locator("[data-card=fx-sl]")).toContainText("6");
        await row(page, 0).getByRole("button", { name: "Open" }).click();
        const svg = page.locator("svg.fx-svg");
        await expect(svg.locator("circle")).toHaveCount(40);
        await expect(svg.locator("polygon")).toHaveCount(1);
        await expect(svg.locator("line.fx-bar")).toHaveCount(1);
        await expect(svg.locator("text").first()).toHaveText("1");
        expect(requests.filter((u) => !u.startsWith(scenarioOrigin) && !u.startsWith("data:") && !u.startsWith("blob:"))).toEqual([]);
        expect(requests.some((u) => /tile|map|png/i.test(u.replace(/logo\.png/, "")))).toBe(false);
        // 小屏仍无横向溢出
        await page.setViewportSize({ width: 360, height: 640 });
        expect(await page.evaluate(() => document.documentElement.scrollWidth)).toBeLessThanOrEqual(360);
    });

    test("edits a slot, shows dup_name inline, then deletes only after confirmation", async ({ page, scenarioOrigin }) => {
        await openFence(page, scenarioOrigin);
        await row(page, 3).getByRole("button", { name: "Open" }).click();
        const ed = page.locator("[data-card=fx-ed]");
        const name = ed.getByLabel("Name");
        await expect(name).toHaveValue("Gate");
        await name.fill("Field-A"); // 与 slot0 重名
        await ed.getByRole("button", { name: "Save" }).click();
        await expect(ed).toContainText("Name already in use");
        await name.fill("Gate-2");
        await name.press("Tab");
        await ed.getByLabel("Type").selectOption("5");
        await ed.getByRole("button", { name: "Save" }).click();
        await expect(row(page, 3)).toContainText("Gate-2");
        await expect(row(page, 3)).toContainText("2"); // ver 1 → 2
        await expect(page.locator("[data-card=fx-lg] tbody tr").first()).toContainText("web");
        // 名称超过 16 字节时不提交
        await name.fill("工".repeat(6));
        await name.press("Tab");
        await ed.getByRole("button", { name: "Save" }).click();
        await expect(row(page, 3)).toContainText("Gate-2");
        // 删除：取消不删，确认才删
        await ed.getByRole("button", { name: "Delete" }).click();
        await page.getByRole("dialog").getByRole("button", { name: "Cancel" }).click();
        await expect(row(page, 3)).toContainText("Gate-2");
        await ed.getByRole("button", { name: "Delete" }).click();
        await page.getByRole("dialog").getByRole("button", { name: "Delete" }).click();
        await expect(row(page, 3)).toContainText("Slot is empty");
        await expect(page.locator("svg.fx-svg")).toBeHidden();
    });

    test("edits the alarm profile per type and lists the newest log rows first", async ({ page, scenarioOrigin }) => {
        await openFence(page, scenarioOrigin);
        const pro = page.locator("[data-card=fx-pr]");
        await pro.getByLabel("Type").selectOption("4");
        await pro.getByLabel("Mode").selectOption("3");
        await pro.getByLabel("Blink", { exact: true }).selectOption("custom");
        const ms = pro.getByLabel("Blink period (ms)");
        await ms.fill("50");
        await ms.press("Tab");
        await expect(pro).toContainText("100");
        await pro.getByRole("button", { name: "Save" }).click();
        await expect(page.locator(".toast")).toHaveCount(0); // 非法值不提交
        await ms.fill("800");
        await ms.press("Tab");
        await pro.getByRole("button", { name: "Save" }).click();
        await expect(page.locator(".toast").last()).toContainText("Saved");
        await expect(pro).toContainText("4"); // 修订版从 3 到 4
        // 切到别的类型再切回，设备值被带回表单
        await pro.getByLabel("Type").selectOption("2");
        await pro.getByLabel("Type").selectOption("4");
        await expect(pro.getByLabel("Mode")).toHaveValue("3");
        await expect(pro.getByLabel("Blink period (ms)")).toHaveValue("800");
        const log = page.locator("[data-card=fx-lg] tbody tr");
        await expect(log.first()).toContainText(/\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}/);
        await expect(log.first()).toContainText("profile");
        await expect(log.last()).toContainText("+");
    });
});

test.describe("F3b fence external changes", () => {
    test.use({ scenario: "fence-ext" });

    test("shows the conflict banner when another source rewrites the open slot", async ({ page, scenarioOrigin, request }) => {
        await openFence(page, scenarioOrigin);
        await row(page, 0).getByRole("button", { name: "Open" }).click();
        const ed = page.locator("[data-card=fx-ed]");
        await expect(ed.getByLabel("Name")).toHaveValue("Field-A");
        await expect(ed.getByText("Changed externally.")).toBeHidden();
        expect((await request.post(scenarioOrigin + "/mock/fence-ext")).status()).toBe(204);
        await expect(ed.getByText("Changed externally.")).toBeVisible();
        await expect(row(page, 0)).toContainText("MQTT-Edit");
        await expect(ed.getByLabel("Name")).toHaveValue("Field-A"); // 未被静默覆盖
        await ed.getByRole("button", { name: "Reload" }).click();
        await expect(ed.getByLabel("Name")).toHaveValue("MQTT-Edit");
        await expect(ed.getByText("Changed externally.")).toBeHidden();
        // 外部删除或再次修改后选择“覆盖”：横幅消失但保留本地值
        await request.post(scenarioOrigin + "/mock/fence-ext");
        await expect(ed.getByText("Changed externally.")).toBeVisible();
        await ed.getByLabel("Name").fill("Mine");
        await ed.getByLabel("Name").press("Tab");
        await ed.getByRole("button", { name: "Overwrite" }).click();
        await expect(ed.getByText("Changed externally.")).toBeHidden();
        await ed.getByRole("button", { name: "Save" }).click();
        await expect(row(page, 0)).toContainText("Mine");
    });
});
