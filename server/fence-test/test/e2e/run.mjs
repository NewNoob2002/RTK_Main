// 端到端：进程内 aedes broker + fence-svc（托管 web/dist）+ 模拟器；Playwright 驱动系统 Chrome。
// 需先 npm run build:server && npm run build:web。浏览器：CHROME_BIN 或 /usr/sbin/google-chrome-stable。
import { mkdtempSync, mkdirSync, rmSync, existsSync, writeFileSync } from "node:fs";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import aedesPkg from "aedes";
const createBroker = aedesPkg.createBroker ?? ((o) => new aedesPkg(o));
import { chromium } from "playwright-core";
import { startApp } from "../../dist/src/app.js";
import { loadConfig } from "../../dist/src/config.js";
import { SimFleet } from "../../dist/sim/fleet.js";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const shots = path.join(root, "test-results");
mkdirSync(shots, { recursive: true });
const chrome = process.env.CHROME_BIN ?? ["/usr/sbin/google-chrome-stable", "/usr/bin/google-chrome-stable", "/usr/bin/chromium"].find(existsSync);
if (!chrome) throw new Error("找不到 Chrome/Chromium（可设 CHROME_BIN）");
if (!existsSync(path.join(root, "web/dist/index.html"))) throw new Error("缺少 web/dist，请先 npm run build:web");

const results = [];
const step = async (name, fn) => {
  const t0 = Date.now();
  try {
    await fn();
    results.push({ name, ok: true, ms: Date.now() - t0 });
    console.log(`  ✓ ${name}`);
  } catch (e) {
    results.push({ name, ok: false, ms: Date.now() - t0, error: String(e?.message ?? e) });
    console.log(`  ✗ ${name}\n      ${String(e?.message ?? e).split("\n")[0]}`);
    throw e;
  }
};
const eq = (a, b, m) => {
  if (a !== b) throw new Error(`${m}：期望 ${JSON.stringify(b)}，实际 ${JSON.stringify(a)}`);
};
const until = async (fn, ms, what) => {
  const t0 = Date.now();
  for (;;) {
    const v = await fn();
    if (v) return v;
    if (Date.now() - t0 > ms) throw new Error(`等待${what}超时`);
    await new Promise((r) => setTimeout(r, 50));
  }
};

const aedes = createBroker();
const tcp = createServer(aedes.handle);
await new Promise((r) => tcp.listen(0, "127.0.0.1", r));
const brokerUrl = `mqtt://127.0.0.1:${tcp.address().port}`;
const dir = mkdtempSync(path.join(tmpdir(), "fence-e2e-"));
const cfg = loadConfig({ PORT: "0", HOST: "127.0.0.1", MQTT_URL: brokerUrl, DB_PATH: path.join(dir, "e2e.sqlite"), WEB_DIR: path.join(root, "web/dist"), RECONCILE_DEBOUNCE_MS: "20", RECONCILE_INTERVAL_MS: "0", LOG_LEVEL: "warn" });
const app = await startApp(cfg);
const SN = "E2E00001";
const fleet = new SimFleet({ url: brokerUrl, sns: [SN], seed: true, telemetryMs: 0 });
await fleet.start();
const base = `http://127.0.0.1:${app.port}`;
const dev = () => fleet.get(SN).device;

const browser = await chromium.launch({ executablePath: chrome, headless: true, args: ["--no-sandbox"] });
const ctx = await browser.newContext({ viewport: { width: 1360, height: 900 } });
const page = await ctx.newPage();
let dialogs = 0;
page.on("dialog", async (d) => {
  if (d.type() === "confirm") return d.accept();
  dialogs++; // 任何 alert/prompt 都视为 XSS 触发
  await d.dismiss();
});
const pageErrors = [];
page.on("pageerror", (e) => pageErrors.push(String(e)));
const t = (id) => page.locator(`[data-test="${id}"]`);
let failed = false;

try {
  await step("未登录访问 → 登录页", async () => {
    await page.goto(base + "/#/devices");
    await t("login-submit").waitFor();
  });
  await step("错误口令被拒", async () => {
    await t("login-user").fill("admin");
    await t("login-pass").fill("wrong");
    await t("login-submit").click();
    await t("login-error").waitFor({ state: "visible" });
  });
  await step("admin/admin 登录 → 设备列表出现模拟设备且已同步", async () => {
    await t("login-pass").fill("admin");
    await t("login-submit").click();
    const row = t(`dev-${SN}`);
    await row.waitFor();
    await until(async () => (await row.locator('[data-test="sync"]').innerText()).includes("已同步"), 15000, "同步状态=已同步");
    await page.screenshot({ path: path.join(shots, "01-devices.png") });
  });
  await step("Cookie 为 HttpOnly 且 SameSite=Strict", async () => {
    const c = (await ctx.cookies()).find((x) => x.name === "fsid");
    if (!c) throw new Error("没有会话 Cookie");
    eq(c.httpOnly, true, "HttpOnly");
    eq(c.sameSite, "Strict", "SameSite");
    eq(await page.evaluate(() => document.cookie.includes("fsid")), false, "脚本不可读 Cookie");
  });
  await step("设备详情：GGA 定位 + 围栏地图", async () => {
    fleet.position(SN, 31.2304, 121.4737, "fixed");
    fleet.get(SN).publishTelemetry();
    await t(`dev-${SN}`).locator("a").click();
    await t("fence-map").waitFor();
    await until(async () => /31\.23/.test(await t("gga-pos").innerText()), 15000, "GGA 位置显示");
    await t("slot-0").waitFor();
    await page.waitForSelector(".leaflet-container");
    await until(async () => (await page.locator(".leaflet-interactive").count()) > 0, 5000, "地图上有围栏多边形");
    await page.screenshot({ path: path.join(shots, "02-detail.png") });
  });
  await step("在空槽新建围栏：地图点 3 点并保存 → 设备落盘", async () => {
    const empty = (await dev().slots.map((s, i) => (s.raw ? -1 : i)).filter((i) => i >= 0))[0];
    await t(`edit-${empty}`).click();
    await t("f-name").fill("e2e-new");
    const box = await t("fence-map").boundingBox();
    for (const [dx, dy] of [[0.4, 0.4], [0.6, 0.4], [0.5, 0.6]]) await page.mouse.click(box.x + box.width * dx, box.y + box.height * dy);
    await until(async () => (await t("pt-count").innerText()).startsWith("3"), 3000, "顶点计数=3");
    await page.screenshot({ path: path.join(shots, "03-editing.png") });
    await t("f-save").click();
    await until(() => dev().slots[empty].raw, 10000, "设备收到并存储围栏");
    await until(async () => (await t(`slot-${empty}`).innerText()).includes("e2e-new"), 10000, "列表刷新");
  });
  await step("code=9 冲突：设备本地先改写 → 保存触发对比界面 → 采用设备版本", async () => {
    await page.reload();
    await t("slot-0").waitFor();
    await t("edit-0").click();
    await t("f-name").fill("mine-0");
    fleet.localPut(SN, 0, { name: "device-0", enable: 1, led_warn: 1, beep_warn: 1, motor_warn: 1, warn_type: 1, type: 0, points: [{ lat: 31.2, lon: 121.4 }, { lat: 31.2, lon: 121.41 }, { lat: 31.21, lon: 121.4 }] }, "bt");
    await t("f-save").click();
    await t("conflict-modal").waitFor();
    await t("diff-name").waitFor();
    const txt = await t("diff-name").innerText();
    if (!txt.includes("mine-0") || !txt.includes("device-0")) throw new Error(`对比表缺少双方名称：${txt}`);
    await page.screenshot({ path: path.join(shots, "04-conflict.png") });
    await t("resolve-use-device").click();
    await t("conflict-modal").waitFor({ state: "detached" });
    await until(async () => (await t("slot-0").innerText()).includes("device-0"), 10000, "界面显示设备版本");
    const raw = dev().slots[0];
    if (!raw.raw) throw new Error("设备槽 0 不应被清空");
  });
  await step("XSS：设备侧围栏名为 HTML/脚本时仅按文本渲染", async () => {
    const xss = "<svg/onload=x>";
    fleet.localPut(SN, 3, { name: xss, enable: 1, led_warn: 1, beep_warn: 1, motor_warn: 1, warn_type: 1, type: 0, points: [{ lat: 31.2, lon: 121.4 }, { lat: 31.2, lon: 121.41 }, { lat: 31.21, lon: 121.4 }] }, "bt");
    await until(async () => (await t("slot-3").innerText()).includes(xss), 10000, "名称原样显示为文本");
    eq(await page.locator("svg[onload]").count(), 0, "页面中不应出现带 onload 的 svg 元素");
    eq(dialogs, 0, "未弹出对话框");
  });
  await step("报警档案编辑", async () => {
    await t("tab-profiles").click();
    await t("p0-mode").waitFor();
    await t("p0-mode").selectOption("2");
    await t("p0-save").click();
    await until(() => dev().profiles[0]?.mode === 2, 10000, "设备档案 mode=2");
  });
  await step("MQTT 流水：可见 + 筛选 + 导出", async () => {
    await t("nav-log").click();
    await until(async () => (await page.locator('[data-test="log-row"]').count()) > 5, 8000, "流水行");
    await t("flt-op").fill("fence.put");
    await t("flt-apply").click();
    await until(async () => {
      const n = await page.locator('[data-test="log-row"]').count();
      if (!n) return false;
      const ops = await page.locator('[data-test="log-row"] td:nth-child(5)').allInnerTexts();
      return ops.every((o) => o === "fence.put");
    }, 8000, "按 op 过滤");
    await page.screenshot({ path: path.join(shots, "05-log.png") });
    const r = await page.request.get(base + "/api/mqtt-log/export?format=csv&op=fence.put");
    eq(r.status(), 200, "导出 HTTP");
    if (!(await r.text()).startsWith("id,ts,sn,dir")) throw new Error("CSV 表头不符");
  });
  await step("事件页", async () => {
    await t("nav-events").click();
    await until(async () => (await page.locator('[data-test="event-row"]').count()) > 0, 8000, "事件行");
  });
  await step("管理员手动 op：dev.status", async () => {
    await t("nav-admin").click();
    await t("op-sn").fill(SN);
    await t("op-name").fill("dev.status");
    await t("op-send").click();
    await until(async () => (await t("op-result").innerText()).includes('"outcome": "response"'), 10000, "操作结果");
    await page.screenshot({ path: path.join(shots, "06-admin.png") });
  });
  await step("退出后 API 401、回登录页", async () => {
    await t("logout").click();
    await t("login-submit").waitFor();
    const r = await page.request.get(base + "/api/devices");
    eq(r.status(), 401, "退出后 /api/devices");
  });
  eq(pageErrors.length, 0, `页面脚本错误：${pageErrors.join(" | ")}`);
} catch {
  failed = true;
  await page.screenshot({ path: path.join(shots, "failure.png") }).catch(() => undefined);
} finally {
  await browser.close().catch(() => undefined);
  await fleet.stop().catch(() => undefined);
  await app.close().catch(() => undefined);
  await new Promise((r) => aedes.close(() => r()));
  tcp.close();
  rmSync(dir, { recursive: true, force: true });
}
const pass = results.filter((r) => r.ok).length;
writeFileSync(path.join(shots, "e2e-result.json"), JSON.stringify({ browser: chrome, passed: pass, total: results.length, results }, null, 2));
console.log(`\nE2E：${pass}/${results.length} 通过${failed ? "（有失败，见 test-results/failure.png）" : ""}`);
process.exit(failed ? 1 : 0);
