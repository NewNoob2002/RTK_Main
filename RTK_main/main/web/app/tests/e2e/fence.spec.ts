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
        await expect(row(page, 0)).toContainText("#0 · Sound+LED");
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

    test("creates a fence and replaces its live polygon using sequential point pages", async ({ page, scenarioOrigin }) => {
        const writes: Record<string, number | string>[] = [];
        page.on("websocket", (ws) => ws.on("framesent", ({ payload }) => {
            if (typeof payload !== "string") return;
            const req = JSON.parse(payload) as { name?: string; args: Record<string, number | string> };
            if (req.name === "fence.put") writes.push(req.args);
        }));
        await openFence(page, scenarioOrigin);
        await row(page, 1).getByRole("button", { name: "New fence" }).click();
        const ed = page.locator("[data-card=fx-ed]");
        const svg = page.locator("svg.fx-svg");
        const save = ed.getByRole("button", { name: "Save" });
        await expect(ed.getByRole("button", { name: "Delete", exact: true })).toBeHidden();
        await ed.getByLabel("Name").fill("New zone");
        await ed.getByLabel("Latitude 1", { exact: true }).fill("39.9");
        await ed.getByLabel("Longitude 1", { exact: true }).fill("116.4");
        await ed.getByLabel("Latitude 2", { exact: true }).fill("39.91");
        await ed.getByLabel("Longitude 2", { exact: true }).fill("116.4");
        await ed.getByRole("button", { name: "Remove vertex 3" }).click();
        await save.click();
        await expect(ed).toContainText("Enter 3–40 vertices.");
        await ed.getByRole("button", { name: "Add vertex" }).click();
        await ed.getByLabel("Latitude 3", { exact: true }).fill("39.90000001");
        const lon = ed.getByLabel("Longitude 3", { exact: true });
        await lon.fill("116.4");
        await save.click();
        await expect(ed).toContainText("Remove the repeated last vertex.");
        expect(writes).toHaveLength(0);
        await lon.fill("116.42");
        await expect(svg.locator("polygon")).toHaveCount(1);
        await save.click();
        await expect(row(page, 1)).toContainText("New zone");
        expect(writes).toEqual([{
            slot: 1, page: 0, pages: 1, name: "New zone", en: 0, warn: 1, type: 0, led: 0, beep: 0, motor: 0,
            pts: "399000000,1164000000;399100000,1164000000;399000000,1164200000",
        }]);

        await ed.getByText("Paste coordinates", { exact: true }).click();
        const paste = ed.getByRole("textbox", { name: "Paste coordinates" });
        await paste.fill("39,116\nnot a point\n40,117");
        await ed.getByRole("button", { name: "Replace vertices" }).click();
        await expect(ed).toContainText("Enter 3–40 valid latitude,longitude pairs");
        await expect(svg.locator("circle")).toHaveCount(3);
        const coords = Array.from({ length: 33 }, (_, i) => "39." + String(900 + i) + ",116.4");
        await paste.fill(coords.join("\n"));
        await ed.getByRole("button", { name: "Replace vertices" }).click();
        await expect(svg.locator("circle")).toHaveCount(33);
        const last = ed.getByLabel("Longitude 33", { exact: true });
        const before = await svg.locator("polygon").getAttribute("points");
        await last.fill("116.42");
        await expect(svg.locator("polygon")).not.toHaveAttribute("points", before!);
        await save.click();
        await expect(row(page, 1)).toContainText("33");
        const pages = writes.slice(1);
        expect(pages.map((p) => [p.page, p.pages, String(p.pts).split(";").length])).toEqual([[0, 3, 16], [1, 3, 16], [2, 3, 1]]);
        expect(pages[0]).toMatchObject({ name: "New zone", warn: 1, type: 0 });
        expect(pages[2]).toEqual({ slot: 1, page: 2, pages: 3, pts: "399320000,1164200000" });
        await row(page, 1).getByRole("button", { name: "Open" }).click();
        await expect(last).toHaveValue("116.4200000");
        await expect(svg.locator("circle")).toHaveCount(33);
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
        await pro.getByLabel("Type").selectOption("3");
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
        await expect(row(page, 3)).toContainText("#3 · Light only");
        await row(page, 3).getByRole("button", { name: "Open" }).click();
        await expect(page.locator("[data-card=fx-ed] option:checked").filter({ hasText: "#3 · Light only" })).toHaveCount(1);
        // 切到别的类型再切回，设备值被带回表单
        await pro.getByLabel("Type").selectOption("2");
        await pro.getByLabel("Type").selectOption("3");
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
