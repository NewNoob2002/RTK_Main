// WV2-P4b 端到端验收测试（E-02、E-04–E-18、E-28、E-29 与 24 张审阅截图）。
import { mkdirSync } from "node:fs";
import { resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, type Page } from "@playwright/test";
import { test } from "./scenario";

const repoRoot = fileURLToPath(new URL("../../../../../", import.meta.url));
const screensDir = resolve(repoRoot, "builds/web-artifacts/p4b-screens");

/** Opens a route on the running mock and waits for WebSocket hello. */
async function openRoute(page: Page, origin: string, route: string): Promise<void> {
    await page.goto(origin + "/#/" + route);
    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
}

// ---------------------------------------------------------------- E-04 / E-05 / E-06: GNSS
test.describe("E-04/E-05/E-06 GNSS controls", () => {
    test.use({ scenario: "normal" });
    test("GNSS rate success, constellations, elevation cutoff coalesce and local range block", async ({ page, scenarioOrigin }) => {
        const sentSets: { key: string; value: string }[] = [];
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            ws.onMessage((msg) => {
                if (typeof msg === "string") {
                    try {
                        const p = JSON.parse(msg);
                        if (p.t === "set") sentSets.push({ key: p.key, value: p.value });
                    } catch { /* 忽略非 JSON */ }
                }
                server.send(msg);
            });
            server.onMessage((msg) => ws.send(msg));
        });
        await openRoute(page, scenarioOrigin, "gnss");
        await expect(page.getByText("UM980")).toBeVisible();
        await expect(page.getByText("1.2.3")).toBeVisible();

        // E-04 定位速率成功
        const rate5 = page.getByRole("radio", { name: "5 Hz" });
        await rate5.click({ force: true });
        await expect(rate5).toBeChecked();
        await expect(page.locator(".toast").last()).toContainText("Saved");

        // E-05 星座开关
        const glo = page.getByRole("switch", { name: "GLONASS" });
        await expect(glo).toHaveAttribute("aria-checked", "true");
        await glo.click({ force: true });
        await expect(glo).toHaveAttribute("aria-checked", "false");

        // E-06 截止角越界本地拦截，不发 set
        const beforeCount = sentSets.filter((s) => s.key === "gnss.cutoff").length;
        const cutoffInp = page.getByRole("spinbutton", { name: "Elevation mask" });
        await cutoffInp.fill("95");
        await expect(page.getByText("Out of range.")).toBeVisible();
        await page.waitForTimeout(800);
        expect(sentSets.filter((s) => s.key === "gnss.cutoff")).toHaveLength(beforeCount);

        // Stepper 连续点击 700 ms 内合并为一次提交
        await cutoffInp.fill("15");
        await page.waitForTimeout(800);
        const baseSets = sentSets.filter((s) => s.key === "gnss.cutoff").length;
        const inc = page.getByRole("button", { name: "Increase" });
        await inc.click();
        await inc.click();
        await inc.click();
        await page.waitForTimeout(900);
        const afterSets = sentSets.filter((s) => s.key === "gnss.cutoff");
        expect(afterSets).toHaveLength(baseSets + 1);
        expect(afterSets[afterSets.length - 1]!.value).toBe("18");
    });
});

test.describe("E-04 GNSS rate bad_value and timeout unknown", () => {
    test.use({ scenario: "ack-error", scenarioArgs: ["--scenario-key", "gnss.rate"] });
    test("shows protocol error code and reverts selection on bad_value", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "gnss");
        // ack-error 循环返回 bad_json, too_long, unknown_key, bad_value...
        const rate5 = page.getByRole("radio", { name: "5 Hz" });
        for (const code of ["bad_json", "too_long", "unknown_key", "bad_value"] as const) {
            await expect(rate5).toBeEnabled();
            await rate5.click({ force: true });
            await expect(page.locator(".toast").last()).toContainText(code);
        }
        await expect(page.getByRole("radio", { name: "10 Hz" })).toBeChecked();
    });
});

test.describe("E-04 GNSS rate timeout unknown", () => {
    test.use({ scenario: "ack-timeout", scenarioArgs: ["--scenario-key", "gnss.rate"] });
    test("shows Outcome unknown with Reconnect to sync instead of failure", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "gnss");
        await page.getByRole("radio", { name: "5 Hz" }).click({ force: true });
        await expect(page.getByText("Outcome unknown")).toBeVisible({ timeout: 5000 });
        await expect(page.getByRole("radio", { name: "10 Hz" })).toBeChecked();
        await page.getByRole("button", { name: "Reconnect to sync" }).click();
        await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
        await expect(page.getByText("Outcome unknown")).toBeHidden();
    });
});

test.describe("E-05 limited capabilities", () => {
    test.use({ scenario: "limited" });
    test("hides unsupported constellations/cutoff and lists skipped preset messages", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "gnss");
        await expect(page.getByRole("switch", { name: "GPS" })).toBeHidden();
        await expect(page.getByRole("spinbutton", { name: "Elevation mask" })).toBeHidden();
        await expect(page.getByText("Not supported").first()).toBeVisible();

        // E-08 limited 目录下预设过滤并在确认框列出跳过项
        await openRoute(page, scenarioOrigin, "output");
        await expect(page.getByRole("table", { name: "Message outputs" })).toBeVisible();
        await page.getByRole("button", { name: "Rover 1 Hz" }).click();
        const dlg = page.getByRole("dialog");
        await expect(dlg).toBeVisible();
        await expect(dlg).toContainText("Skipped:");
        await expect(dlg).toContainText("GSA");
        await expect(dlg).toContainText("not atomic");
        await expect(dlg.getByRole("button", { name: "Cancel" })).toBeFocused();
        await dlg.getByRole("button", { name: "Confirm" }).click();
        await expect(page.getByText("Saved").first()).toBeVisible();
    });
});

// ---------------------------------------------------------------- E-07 / E-08 / E-09 / E-10 / E-11: Data Output
test.describe("E-07/E-08/E-09/E-10/E-11 Data Output", () => {
    test.use({ scenario: "catalog-ignored" });
    test("catalog-ignored mock, cross-client refresh, partial preset, restore defaults, GGA gate, cmd save", async ({ page, context, scenarioOrigin }) => {
        let failSecondOut = false;
        let outCount = 0;
        const restoreKeys: string[] = [];
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            ws.onMessage((msg) => {
                if (typeof msg === "string") {
                    const p = JSON.parse(msg);
                    if (p.t === "set" && typeof p.key === "string" && p.key.startsWith("gnss.out.")) {
                        if (p.value === "default") restoreKeys.push(p.key);
                        if (failSecondOut) {
                            outCount++;
                            if (outCount === 2) {
                                ws.send(JSON.stringify({ t: "ack", id: p.id, ok: false, err: "failed" }));
                                return;
                            }
                        }
                    }
                }
                server.send(msg);
            });
            server.onMessage((msg) => ws.send(msg));
        });

        await openRoute(page, scenarioOrigin, "output");
        await expect(page.getByText("Ignored outputs: 2")).toBeVisible();
        await page.getByRole("tab", { name: /^RTCM/ }).click();
        await expect(page.getByText("RTCM applies in Base mode only.")).toBeVisible();
        await page.getByRole("tab", { name: /^NMEA/ }).click();

        const ggaSelect = page.getByLabel("GGA", { exact: true });
        await expect(ggaSelect.locator('option[value="0"]')).toHaveCount(0);
        const rmcSelect = page.getByLabel("RMC", { exact: true });
        await expect(rmcSelect.locator('option[value="0.3"]')).toBeDisabled();

        // 跨客户端修改：浏览器 B 修改 GGA 周期，浏览器 A 收到 config 广播自动回查目录并更新 Applied
        const peer = await context.newPage();
        try {
            await openRoute(peer, scenarioOrigin, "output");
            await peer.getByLabel("GGA", { exact: true }).selectOption("2");
            await expect(peer.locator(".toast").last()).toContainText("Saved");
            await expect(ggaSelect).toHaveValue("2", { timeout: 5000 });
            await expect(page.locator("tr", { hasText: "GGA" }).locator("td").nth(3)).toContainText("2 s");
        } finally {
            await peer.close();
        }

        // E-07 单条修改，并等待目录刷新清除 pending
        await ggaSelect.selectOption("1");
        await expect(page.locator(".toast").last()).toContainText("Saved");
        await expect(ggaSelect).toHaveValue("1");
        await expect(ggaSelect.locator("..")).not.toHaveAttribute("data-control", "pending");

        // E-09 恢复默认仅发送被覆盖项
        await page.getByRole("button", { name: "Restore defaults" }).click();
        await page.getByRole("dialog").getByRole("button", { name: "Confirm" }).click();
        await expect(ggaSelect).toHaveValue("default");
        await expect(rmcSelect).toHaveValue("default");
        await expect(page.getByRole("button", { name: "Rover 1 Hz" })).toBeEnabled();
        expect(restoreKeys).toContain("gnss.out.gga");
        expect(restoreKeys).not.toContain("gnss.out.gsv");

        // E-08 部分失败三组结果
        failSecondOut = true;
        outCount = 0;
        await page.getByRole("button", { name: "Rover 1 Hz" }).click();
        await page.getByRole("dialog").getByRole("button", { name: "Confirm" }).click();
        await expect(page.getByText("Partially saved or outcome unknown").first()).toBeVisible();
        await expect(page.getByRole("heading", { name: "Applied", exact: true })).toBeVisible();
        await expect(page.getByRole("heading", { name: "Failed or unknown", exact: true })).toBeVisible();
        await expect(page.getByRole("heading", { name: "Not applied", exact: true })).toBeVisible();
        failSecondOut = false;

        // E-10 GGA Gate 开关与阈值
        await page.getByRole("tab", { name: "GGA gate" }).click();
        const gateSw = page.getByRole("switch", { name: "Enable GGA gate" });
        await gateSw.click({ force: true });
        await expect(gateSw).toHaveAttribute("aria-checked", "true");
        await page.getByRole("spinbutton", { name: "Minimum satellites" }).fill("30");
        await page.waitForTimeout(900);
        await expect(page.locator("#gga-held")).toBeVisible();
        await expect(page.getByText("Holding")).toBeVisible();

        // E-11 cmd save 成功
        await page.locator("button.button-primary", { hasText: "Save to device" }).click();
        await expect(page.getByText("Saved to flash").first()).toBeVisible();
    });
});

test.describe("E-11 cmd save failure", () => {
    test.use({ scenario: "save-fail" });
    test("shows error code on save-fail", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "output");
        await page.locator("button.button-primary", { hasText: "Save to device" }).click();
        await expect(page.getByText("Rejected (failed)").first()).toBeVisible();
    });
});

test.describe("E-11 cmd save timeout", () => {
    test.use({ scenario: "save-timeout" });
    test("shows Outcome unknown on save-timeout", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "output");
        await page.locator("button.button-primary", { hasText: "Save to device" }).click();
        await expect(page.getByText("Outcome unknown")).toBeVisible({ timeout: 9500 });
        await expect(page.getByRole("button", { name: "Reconnect to sync" })).toBeVisible();
    });
});

// ---------------------------------------------------------------- E-12 / E-15: Network 4G & Wi-Fi
test.describe("E-12/E-15 Network 4G five states, net.enable last, CSQ 99, enable_pending, dirty draft preserved", () => {
    test.use({ scenario: "cell-pending" });
    test("handles Wi-Fi read-only, CSQ 99, real enable_pending transitions, net.enable last, five SaveStates and E-15", async ({ page, scenarioOrigin }) => {
        const setOrder: string[] = [];
        let injectMode: "none" | "fail-first" | "fail-second" = "none";
        let seq = 0;
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            ws.onMessage((msg) => {
                if (typeof msg === "string") {
                    const p = JSON.parse(msg);
                    if (p.t === "set") {
                        setOrder.push(p.key + "=" + p.value);
                        seq++;
                        if ((injectMode === "fail-first" && seq === 1) || (injectMode === "fail-second" && seq === 2)) {
                            ws.send(JSON.stringify({ t: "ack", id: p.id, ok: false, err: "failed" }));
                            return;
                        }
                    }
                }
                server.send(msg);
            });
            server.onMessage((msg) => ws.send(msg));
        });

        await openRoute(page, scenarioOrigin, "network");
        await expect(page.getByText("P2-A1B2").first()).toBeVisible();
        await expect(page.getByText("SoftAP (read-only)")).toBeVisible();
        await expect(page.getByText("Enable pending")).toBeVisible();
        const csqRow = page.locator("dl.readouts div", { hasText: "CSQ" });
        await expect(csqRow.locator("dd")).toHaveText("--");

        // 关掉 4G 验证 mock enable_pending 由 true 变为 false
        const cellFormCard = page.locator('[data-card="n-fg"]');
        await page.getByRole("switch", { name: "Enable 4G" }).click({ force: true });
        await expect(page.getByText(/1 unsaved change/i)).toBeVisible();
        await cellFormCard.getByRole("button", { name: "Save" }).click();
        await expect(page.getByText("Saved", { exact: true }).first()).toBeVisible();
        await expect(page.getByText("Enable pending")).toBeHidden({ timeout: 3000 });

        // 同时改 APN 和打开 net.enable=1 验证最后发送且 enable_pending 回到 true
        setOrder.length = 0;
        await page.getByRole("switch", { name: "Enable 4G" }).click({ force: true });
        await page.getByLabel("APN").fill("iot.apn");
        // E-15 等待 1.2 s 心跳状态更新，验证脏草稿未被覆盖
        await page.waitForTimeout(1200);
        await expect(page.getByLabel("APN")).toHaveValue("iot.apn");
        await cellFormCard.getByRole("button", { name: "Save" }).click();
        await expect(page.getByText("4G enable requested").first()).toBeVisible();
        expect(setOrder).toEqual(["net.apn=iot.apn", "net.enable=1"]);
        await expect(page.getByText("Enable pending")).toBeVisible({ timeout: 3000 });

        // 多字段首条明确失败 -> Save failed 并列出失败项与未执行项
        injectMode = "fail-first";
        seq = 0;
        await page.getByLabel("APN").fill("apn.fail");
        await cellFormCard.getByLabel("Username").fill("u1");
        await cellFormCard.getByRole("button", { name: "Save" }).click();
        await expect(page.getByText("Save failed")).toBeVisible();
        await expect(page.getByRole("heading", { name: "Failed or unknown", exact: true })).toBeVisible();
        await expect(page.getByRole("heading", { name: "Not applied", exact: true })).toBeVisible();

        // 部分成功态 (partial)
        injectMode = "fail-second";
        seq = 0;
        await page.getByLabel("APN").fill("apn2");
        await cellFormCard.getByRole("button", { name: "Save" }).click();
        await expect(page.getByText("Partially saved or outcome unknown").first()).toBeVisible();
    });
});

// ---------------------------------------------------------------- F2: MQTT 状态卡片
test.describe("F2 MQTT status card (online / warn / backoff)", () => {
    test.use({ scenario: "mqtt-online" });
    test("displays MQTT online badge, counters, server alarm none, and transitions to off", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "network");
        const card = page.locator('[data-card="n-mq"]');
        await expect(card).toBeVisible();
        const stateBadge = card.locator(".card-header .badge");
        await expect(stateBadge).toHaveText("Online");
        await expect(stateBadge).toHaveAttribute("data-tone", "primary");
        await expect(stateBadge).toHaveAttribute("data-shape", "check");
        await expect(card.locator("dl.readouts div", { hasText: "Last error" }).locator("dd")).toHaveText("0 · None");
        await expect(card.locator("dl.readouts div", { hasText: "Publish OK / fail" }).locator("dd")).toHaveText("12 / 0");
        await expect(card.locator("dl.readouts div", { hasText: "Received" }).locator("dd")).toHaveText("1");
        await expect(card.locator("dl.readouts div", { hasText: "Server alarm" }).locator("dd")).toHaveText("None");

        for (const width of [1280, 360]) {
            await page.setViewportSize({ width, height: 800 });
            let previousY = -1;
            for (const [left, right] of [
                [card.locator(".toggle", { hasText: "Enable MQTT" }), card.locator(".toggle", { hasText: "TLS 1.2" })],
                [card.getByLabel("Broker host"), card.getByLabel("Port", { exact: true })],
                [card.getByLabel("Password"), card.getByLabel("Interval (s)")],
            ] as const) {
                const [a, b] = await Promise.all([left.boundingBox(), right.boundingBox()]);
                expect(a!.y).toBeCloseTo(b!.y);
                expect(a!.x).toBeLessThan(b!.x);
                expect(a!.y).toBeGreaterThan(previousY);
                previousY = a!.y;
            }
        }
        await card.getByRole("switch", { name: "Enable MQTT" }).click({ force: true });
        await card.getByRole("button", { name: "Save", exact: true }).click();
        await expect(stateBadge).toHaveText("Off", { timeout: 3000 });
    });
});

test.describe("F2 MQTT server alarm active", () => {
    test.use({ scenario: "mqtt-warn" });
    test("shows danger server alarm badge with text and shape", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "network");
        const card = page.locator('[data-card="n-mq"]');
        const warnBadge = card.locator("dl.readouts div", { hasText: "Server alarm" }).locator(".badge");
        await expect(warnBadge).toHaveText("Alarm");
        await expect(warnBadge).toHaveAttribute("data-tone", "danger");
        await expect(warnBadge).toHaveAttribute("data-shape", "diamond");
    });
});

test.describe("F2 MQTT backoff with error code", () => {
    test.use({ scenario: "mqtt-backoff" });
    test("shows backoff danger badge, negative error code and fail counter", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "network");
        const card = page.locator('[data-card="n-mq"]');
        const stateBadge = card.locator(".card-header .badge");
        await expect(stateBadge).toHaveText("Backoff");
        await expect(stateBadge).toHaveAttribute("data-tone", "danger");
        await expect(stateBadge).toHaveAttribute("data-shape", "square");
        await expect(card.locator("dl.readouts div", { hasText: "Last error" }).locator("dd")).toHaveText("-5");
        await expect(card.locator("dl.readouts div", { hasText: "Publish OK / fail" }).locator("dd")).toHaveText("0 / 3");
    });
});

// ---------------------------------------------------------------- E-13 / E-14: NTRIP form & 6-state source table
test.describe("E-13/E-14 NTRIP form, write-only password, source table success and caster invalidation", () => {
    test.use({ scenario: "table-ok" });
    test("verifies write-only password, source table picker and caster change invalidation", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "ntrip");
        const fetchBtn = page.getByRole("button", { name: "Fetch mountpoints" });
        await fetchBtn.click();
        const picker = page.getByLabel("Select mountpoint");
        await expect(picker).toBeVisible();
        await picker.selectOption("Office");
        await expect(page.getByLabel("Mountpoint", { exact: true })).toHaveValue("Office");
        await expect(page.getByText(/1 unsaved change/i)).toBeVisible();

        // 密码只写不回显且不入 localStorage
        const pwd = page.getByLabel("Password");
        await pwd.fill("secret42");
        await page.getByRole("button", { name: "Save", exact: true }).click();
        await expect(page.getByText("Saved", { exact: true }).first()).toBeVisible();
        await expect(pwd).toHaveValue("");
        await expect(pwd).toHaveAttribute("placeholder", "Password set");
        const lsDump = await page.evaluate(() => JSON.stringify(window.localStorage));
        expect(lsDump).not.toContain("secret42");

        // 改动 caster 立即使源表作废
        await fetchBtn.click();
        await expect(picker).toBeVisible();
        await page.getByLabel("Caster host").fill("other.caster");
        await expect(picker).toHaveCount(0);
        await expect(page.getByText("Caster changed; save & fetch again.")).toBeVisible();
    });
});

test.describe("E-14 NTRIP source table empty", () => {
    test.use({ scenario: "table-empty" });
    test("renders empty state with retry", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "ntrip");
        await page.getByRole("button", { name: "Fetch mountpoints" }).click();
        await expect(page.getByText("No mountpoints.").first()).toBeVisible();
        await expect(page.getByRole("button", { name: "Retry" })).toBeVisible();
    });
});

test.describe("E-14 NTRIP source table error and retry", () => {
    test.use({ scenario: "table-error" });
    test("renders failed then busy on retry", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "ntrip");
        await page.getByRole("button", { name: "Fetch mountpoints" }).click();
        await expect(page.getByText("Rejected (failed)").first()).toBeVisible();
        await page.getByRole("button", { name: "Retry" }).click();
        await expect(page.getByText("Busy (busy)").first()).toBeVisible();
    });
});

test.describe("E-14 NTRIP source table loading across navigation and 33s timeout", () => {
    test.use({ scenario: "table-timeout" });
    test("keeps loading after route switch and settles to timeout at 33s", async ({ page, scenarioOrigin }) => {
        test.setTimeout(45_000);
        await openRoute(page, scenarioOrigin, "ntrip");
        const fetchBtn = page.getByRole("button", { name: "Fetch mountpoints" });
        await fetchBtn.click();
        await expect(fetchBtn).toBeDisabled();
        // 切页到 GNSS 再切回 NTRIP，仍显示 Loading 且按钮保持禁用
        await page.locator('nav a[href="#/gnss"]').first().click();
        await expect(page.getByRole("heading", { level: 1, name: "GNSS" })).toBeVisible();
        await page.locator('nav a[href="#/ntrip"]').first().click();
        await expect(page.getByRole("heading", { level: 1, name: "Correction" })).toBeVisible();
        await expect(page.getByRole("button", { name: "Fetch mountpoints" })).toBeDisabled();
        await expect(page.getByText("Loading").first()).toBeVisible();
        await expect(page.getByText("Source table timed out (33 s).").first()).toBeVisible({ timeout: 37_000 });
        await expect(page.getByRole("button", { name: "Fetch mountpoints" })).toBeEnabled();
        await expect(page.getByRole("button", { name: "Retry" })).toBeVisible();
    });
});

// ---------------------------------------------------------------- E-16 / E-17: Bluetooth
test.describe("E-16/E-17 Bluetooth", () => {
    test.use({ scenario: "normal" });
    test("Bluetooth whitelist add/validate/limit-4/remove and pairing window", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "bluetooth");
        await expect(page.getByText("2 / 4")).toBeVisible();

        // 格式校验拦截
        const inp = page.getByLabel("MAC address");
        await inp.fill("AABB");
        await page.getByRole("button", { name: "Add" }).click();
        await expect(page.getByText("Invalid MAC.")).toBeVisible();

        // 重复地址拦截
        await inp.fill("aabbccddee01");
        await page.getByRole("button", { name: "Add" }).click();
        await expect(page.getByText("Already in whitelist.").first()).toBeVisible();

        // 添加到上限 4
        await inp.fill("aabbccddee03");
        await page.getByRole("button", { name: "Add" }).click();
        await expect(page.getByText("3 / 4")).toBeVisible();
        await inp.fill("aabbccddee04");
        await page.getByRole("button", { name: "Add" }).click();
        await expect(page.getByText("4 / 4")).toBeVisible();
        await expect(page.getByText("Whitelist full (max 4).")).toBeVisible();
        await expect(page.getByRole("button", { name: "Add" })).toBeDisabled();

        // 删除一条
        await page.getByRole("button", { name: "Remove AA:BB:CC:DD:EE:04" }).click();
        await expect(page.getByText("3 / 4")).toBeVisible();

        // E-17 配对窗口
        const pair = page.getByRole("switch", { name: "Allow pairing on next Bluetooth boot" });
        await pair.click({ force: true });
        await expect(pair).toHaveAttribute("aria-checked", "true");
    });
});

// ---------------------------------------------------------------- E-18: Diagnostics
test.describe("E-18 Diagnostics", () => {
    test.use({ scenario: "diag-trunc" });
    test("Diagnostics runtime, frontend counters, real mock cmd diag (truncated) and cmd diag.tasks", async ({ page, scenarioOrigin }) => {
        await openRoute(page, scenarioOrigin, "diagnostics");
        await expect(page.getByText("poweron")).toBeVisible();
        await expect(page.getByText("Dropped")).toBeVisible();

        const queries = page.getByRole("button", { name: "Query" });
        await queries.nth(0).click();
        await expect(page.getByText("1024 B limit; totals kept, entries omitted.")).toBeVisible();
        await expect(page.getByText("web", { exact: true })).toBeVisible();

        await queries.nth(1).click();
        await expect(page.getByText("Task stacks: 14")).toBeVisible();
        await expect(page.getByText("web_srv", { exact: true })).toBeVisible();
    });
});

// ---------------------------------------------------------------- E-02: Disconnect -> backoff -> recover, draft retained
test.describe("E-02 reconnect preserves unsaved draft", () => {
    test.use({ scenario: "reconnect", scenarioArgs: ["--scenario-delay-s", "2"] });
    test("recovers session after disconnect without losing edits", async ({ page, scenarioOrigin }) => {
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            server.onMessage((msg) => {
                ws.send(msg);
                if (typeof msg === "string" && msg.includes('"t":"hello"')) {
                    ws.send(JSON.stringify({ t: "caps", cellular: true, caps: { "net.enable": [0, 1], "net.apn": { maxLen: 31 } } }));
                }
            });
            ws.onMessage((msg) => server.send(msg));
        });
        await openRoute(page, scenarioOrigin, "network");
        await page.getByLabel("APN").fill("keep.me");
        await expect(page.locator("#connection")).toHaveAttribute("data-state", "offline", { timeout: 6000 });
        await expect(page.locator("#connection")).toHaveAttribute("data-state", "online", { timeout: 12000 });
        await expect(page.getByLabel("APN")).toHaveValue("keep.me");
    });
});

// ---------------------------------------------------------------- E-28: Invalid scenario (no exception, no XSS)
test.describe("E-28 invalid scenario on P4b pages", () => {
    test.use({ scenario: "invalid" });
    test("renders hostile device strings as text with zero uncaught errors", async ({ page, scenarioOrigin }) => {
        const errors: Error[] = [];
        page.on("pageerror", (e) => errors.push(e));
        await openRoute(page, scenarioOrigin, "gnss");
        await expect(page.getByText("<script>document.body.hidden=true</script>")).toBeVisible();
        await expect(page.locator("body")).toBeVisible();
        await openRoute(page, scenarioOrigin, "diagnostics");
        await expect(page.locator("dl.readouts div", { hasText: "Dropped" }).locator("dd")).not.toHaveText("0");
        expect(errors).toEqual([]);
    });
});

// ---------------------------------------------------------------- E-29: caps-change invalidation
test.describe("E-29 caps-change updates GNSS rates and invalidates unsupported draft", () => {
    test.use({ scenario: "caps-change", scenarioArgs: ["--scenario-delay-s", "1"] });
    test("drops removed rate on GNSS while keeping cellular caps and flags invalidated drafts", async ({ page, scenarioOrigin }) => {
        let sendCaps: (() => void) | undefined;
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            server.onMessage((msg) => ws.send(msg));
            ws.onMessage((msg) => server.send(msg));
            sendCaps = () => ws.send(JSON.stringify({ t: "caps", cellular: true, caps: { "net.enable": [0, 1], "net.apn": { maxLen: 3 } } }));
        });
        await openRoute(page, scenarioOrigin, "gnss");
        await expect(page.getByRole("radio", { name: "20 Hz" })).toBeVisible();
        await expect(page.getByRole("radio", { name: "20 Hz" })).toHaveCount(0, { timeout: 5000 });
        // 蜂窝 caps 未丢，NTRIP 导航依然存在
        expect(await page.locator('nav a[href="#/ntrip"]').count()).toBeGreaterThanOrEqual(1);

        // 在 Network 页制造脏草稿，然后推送缩小后的蜂窝 caps 触发草稿作废提示
        await openRoute(page, scenarioOrigin, "network");
        await page.getByLabel("APN").fill("long.apn.name");
        sendCaps?.();
        await expect(page.locator('[data-card="n-fg"]').getByText("Capabilities changed; unsupported draft cleared.")).toBeVisible();
    });
});

// ---------------------------------------------------------------- 24 张审阅截图（6 页 × 2 视口 × 2 主题）
test.describe("P4b visual screenshots", () => {
    test.use({ scenario: "table-ok" });
    test("captures 24 screenshots across 6 pages, 2 viewports and 2 themes without horizontal overflow", async ({ page, scenarioOrigin }) => {
        mkdirSync(screensDir, { recursive: true });
        const pages = ["gnss", "output", "network", "ntrip", "bluetooth", "diagnostics"] as const;
        const viewports = [[390, 844], [1440, 900]] as const;
        const themes = ["light", "dark"] as const;

        for (const [width, height] of viewports) {
            await page.setViewportSize({ width, height });
            for (const appearance of themes) {
                for (const route of pages) {
                    await openRoute(page, scenarioOrigin, route);
                    await page.evaluate((value) => localStorage.setItem("rtk.theme", value), appearance);
                    await page.reload();
                    await expect(page.locator("#connection")).toHaveAttribute("data-state", "online");
                    await expect(page.locator("html")).toHaveAttribute("data-theme", appearance);
                    if (route === "output") {
                        await expect(page.getByRole("table", { name: "Message outputs" })).toBeVisible();
                    }
                    const scrollW = await page.evaluate(() => document.documentElement.scrollWidth);
                    expect(scrollW).toBeLessThanOrEqual(width);
                    if (width < 768) {
                        // 先在真实视口（固定底栏）下滚到底，确认正文末项和保存条没有被底栏遮住。
                        const overlap = await page.evaluate(() => {
                            window.scrollTo(0, document.documentElement.scrollHeight);
                            const nav = document.querySelector(".mobile-navigation");
                            const content = document.querySelector(".content");
                            if (!nav || !content) return "missing";
                            const navTop = nav.getBoundingClientRect().top;
                            const targets = [content.lastElementChild, ...Array.from(content.querySelectorAll(".save-bar"))];
                            for (const el of targets) {
                                if (!el) continue;
                                const r = el.getBoundingClientRect();
                                if (r.height > 0 && r.bottom > navTop + 1) return el.className || el.tagName;
                            }
                            return "";
                        });
                        expect(overlap, `${route} bottom content hidden by bottom tabs`).toBe("");
                        await page.addStyleTag({ content: ".mobile-navigation{position:static}.content{padding-bottom:var(--s-5)}" });
                    }
                    await page.screenshot({
                        path: resolve(screensDir, `${route}-${width}x${height}-${appearance}.png`),
                        fullPage: true,
                    });
                }
            }
        }
    });
});

// ---------------------------------------------------------------- R1C #1：差分模式属于表单草稿
test.describe("R1C correction mode is a form draft", () => {
    test.use({ scenario: "table-ok" });
    test("mode change waits for Save and Discard restores it", async ({ page, scenarioOrigin }) => {
        const sentSets: { key: string; value: string }[] = [];
        await page.routeWebSocket("**/ws", (ws) => {
            const server = ws.connectToServer();
            ws.onMessage((msg) => {
                if (typeof msg === "string") {
                    try {
                        const p = JSON.parse(msg);
                        if (p.t === "set") sentSets.push({ key: p.key, value: p.value });
                    } catch { /* 忽略非 JSON */ }
                }
                server.send(msg);
            });
            server.onMessage((msg) => ws.send(msg));
        });
        await openRoute(page, scenarioOrigin, "ntrip");
        const phone = page.getByRole("radio", { name: "Handheld app" });
        const auto = page.getByRole("radio", { name: "Auto" });
        await expect(auto).toBeChecked();
        await phone.check();
        await expect(phone).toBeChecked();
        await page.waitForTimeout(300);
        expect(sentSets.filter((s) => s.key === "rtcm.source")).toHaveLength(0);

        await page.getByRole("button", { name: "Discard" }).click();
        await expect(auto).toBeChecked();
        expect(sentSets.filter((s) => s.key === "rtcm.source")).toHaveLength(0);

        await phone.check();
        await page.getByRole("button", { name: "Save", exact: true }).click();
        await expect.poll(() => sentSets.filter((s) => s.key === "rtcm.source").map((s) => s.value)).toEqual(["phone"]);
        await expect(phone).toBeChecked();
    });
});
