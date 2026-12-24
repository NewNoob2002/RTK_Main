// 端到端：进程内 aedes broker + fence-svc（托管 web/dist）+ 模拟器；Playwright 驱动系统 Chrome。
// 需先 npm run build:server && npm run build:web。浏览器：CHROME_BIN 或 /usr/sbin/google-chrome-stable。
import { execFileSync, spawn } from "node:child_process";
import { mkdtempSync, mkdirSync, readFileSync, rmSync, existsSync, writeFileSync } from "node:fs";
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
import { decodeRecord } from "../../dist/protocol/record.js";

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
// 真实账户服务；broker 重载用 true 代替。
const accountDir = path.join(dir, "accounts");
mkdirSync(accountDir);
writeFileSync(path.join(accountDir, "passwd"), "backend:x\n");
writeFileSync(path.join(accountDir, "acl"), "user backend\n");
writeFileSync(path.join(accountDir, "ca.pem"), "-----BEGIN CERTIFICATE-----\n");
const accountToken = "e2e-account-token-0001";
const accountSvc = spawn("python3", ["-I", path.join(root, "accounts/account_service.py")], {
  env: { PATH: process.env.PATH, ACCOUNTS_TOKEN: accountToken, ACCOUNTS_PASSWD: path.join(accountDir, "passwd"), ACCOUNTS_ACL: path.join(accountDir, "acl"), ACCOUNTS_CA: path.join(accountDir, "ca.pem"), ACCOUNTS_RELOAD: "true", ACCOUNTS_PORT: "0" },
  stdio: ["ignore", "pipe", "inherit"],
});
const accountUrl = await new Promise((resolve, reject) => {
  accountSvc.once("exit", () => reject(new Error("账户服务启动失败")));
  accountSvc.stdout.on("data", (b) => { const m = /listening (\S+)/.exec(String(b)); if (m) resolve(`http://${m[1]}`); });
});
const cfg = loadConfig({ ACCOUNT_SVC_URL: accountUrl, ACCOUNT_SVC_TOKEN: accountToken, DEVICE_MQTT_HOST: "broker.test", PORT: "0", HOST: "127.0.0.1", MQTT_URL: brokerUrl, DB_PATH: path.join(dir, "e2e.sqlite"), WEB_DIR: path.join(root, "web/dist"), RECONCILE_DEBOUNCE_MS: "20", RECONCILE_INTERVAL_MS: "0", LOG_LEVEL: "warn" });
const app = await startApp(cfg);
const SN = "E2E00001";
const fleet = new SimFleet({ url: brokerUrl, sns: [SN], seed: true, telemetryMs: 0, device: { maxPoints: 6, ca3: { enabled: true } } });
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
    await page.waitForSelector(".leaflet-container");
    await until(async () => (await page.locator(".leaflet-interactive").count()) > 0, 5000, "地图上有围栏多边形");
    await page.screenshot({ path: path.join(shots, "02-detail.png") });
  });
  await step("v1.1 远程报警与档案批量刷新", async () => {
    await t("remote-start").click();
    await until(async () => (await t("remote-start").isDisabled()) && (await t("remote-stop").isEnabled()), 8000, "远程报警启动确认");
    await t("remote-stop").click();
    await until(async () => (await t("remote-start").isEnabled()) && (await t("remote-stop").isDisabled()), 8000, "远程报警停止确认");
    await t("tab-profiles").click();
    const [r] = await Promise.all([
      page.waitForResponse((response) => response.url().endsWith("/profiles/refresh") && response.request().method() === "POST"),
      t("profiles-refresh").click(),
    ]);
    eq(r.status(), 200, "档案刷新 HTTP");
    await until(() => t("profiles-refresh").isEnabled(), 8000, "档案刷新完成");
    eq(await page.locator('[data-test^="profile-"]').count(), 16, "显示全部报警档案");
    const before = await t("p15-blink").inputValue();
    const draft = before === "420" ? "421" : "420";
    await t("p15-blink").fill(draft);
    await t("p15-blink").focus();
    fleet.get(SN).publishTelemetry();
    await page.waitForTimeout(250);
    eq(await t("p15-blink").inputValue(), draft, "遥测推送保留档案草稿");
    eq(await t("p15-blink").evaluate((el) => el === document.activeElement), true, "遥测推送保留焦点");
    await t("tab-fences").click();
    await t("slot-0").waitFor();
  });

  await step("在空槽新建围栏：地图点 3 点并保存 → 设备落盘", async () => {
    const empty = (await dev().slots.map((s, i) => (s.raw ? -1 : i)).filter((i) => i >= 0))[0];
    await t(`edit-${empty}`).click();
    await t("f-name").fill("e2e-new");
    const box = await t("fence-map").boundingBox();
    for (const [dx, dy] of [[0.4, 0.4], [0.6, 0.4], [0.5, 0.6]]) await page.mouse.click(box.x + box.width * dx, box.y + box.height * dy);
    await until(async () => (await t("pt-count").innerText()).startsWith("3"), 3000, "顶点计数=3");
    eq(await t("coordinate-rows").locator("input").count(), 6, "地图点自动进入坐标列表");
    await page.screenshot({ path: path.join(shots, "03-editing.png") });
    await t("f-save").click();
    await until(() => dev().slots[empty].raw, 10000, "设备收到并存储围栏");
    await until(async () => (await t(`slot-${empty}`).innerText()).includes("e2e-new"), 10000, "列表刷新");
  });
  await step("已有围栏：坐标输入实时更新地图，拖动标记回填坐标", async () => {
    await t("edit-0").click();
    const marker = page.locator(".leaflet-marker-icon.vtx").nth(1);
    const polygon = page.locator(".draft-shape");
    const lat = t("vertex-2-lat");
    const lon = t("vertex-2-lon");
    await marker.waitFor();
    const beforePath = await polygon.getAttribute("d");
    const beforePosition = await marker.getAttribute("style");
    const beforeVer = dev().slots[0].ver;
    const nextLat = Number(await lat.inputValue()) + 0.001;
    const nextLon = Number(await lon.inputValue()) + 0.001;
    await lat.fill("91");
    await until(async () => (await t("coordinate-error").innerText()).includes("−90 至 90"), 3000, "无效纬度提示");
    eq(await polygon.getAttribute("d"), beforePath, "无效输入保持原多边形");
    await t("f-save").click();
    await until(async () => (await t("toast").last().innerText()).includes("有效纬度"), 3000, "无效输入阻止保存");
    eq(dev().slots[0].ver, beforeVer, "无效输入未写设备");
    await lat.fill(String(nextLat));
    await lon.fill(String(nextLon));
    eq(await lon.evaluate((el) => el === document.activeElement), true, "更新地图后坐标框仍保有焦点");
    await until(async () => (await polygon.getAttribute("d")) !== beforePath && (await marker.getAttribute("style")) !== beforePosition, 3000, "多边形和标记即时更新");
    const box = await marker.boundingBox();
    await page.mouse.move(box.x + box.width / 2, box.y + box.height / 2);
    await page.mouse.down();
    await page.mouse.move(box.x + 28, box.y + 20, { steps: 8 });
    await page.mouse.up();
    await until(async () => Number(await lat.inputValue()) !== nextLat && Number(await lon.inputValue()) !== nextLon, 3000, "地图拖动回填两个坐标");
  });
  await step("坐标列表：单点、批量、校验、重排与删除，按顺序保存到设备", async () => {
    const firstLat = await t("vertex-1-lat").inputValue();
    const firstLon = await t("vertex-1-lon").inputValue();
    const batch = t("paste-coordinates");
    const batchAdd = t("paste-add");
    const addLat = t("add-lat");
    const addLon = t("add-lon");
    const add = t("add-vertex");
    await addLat.fill("31.235");
    await addLon.fill("181");
    await add.click();
    eq(await t("pt-count").innerText(), "3 点 / 6", "单点越界不追加");
    await addLon.fill("121.476");
    await add.click();
    eq(await t("vertex-4-lat").inputValue(), "31.235", "单点追加");
    await batch.fill("31.233,121.474\n31.234,181");
    await batchAdd.click();
    eq(await batch.inputValue(), "31.233,121.474\n31.234,181", "拒绝后保留待修正文本");
    eq(await t("pt-count").innerText(), "4 点 / 6", "批量越界不部分追加");
    await until(async () => (await t("coordinate-error").innerText()).includes("第 2 行"), 3000, "批量行号提示");
    await batch.fill(`31.233,121.474\n${firstLat},${firstLon}`);
    await batchAdd.click();
    await until(async () => (await t("coordinate-error").innerText()).includes("首尾"), 3000, "重复闭合点提示");
    eq(await t("pt-count").innerText(), "4 点 / 6", "首尾重合不追加");
    await batch.fill("31.233,121.474\n31.234,121.475\n31.235,121.477");
    await batchAdd.click();
    await until(async () => (await t("coordinate-error").innerText()).includes("最多允许 6"), 3000, "累计点数限制提示");
    eq(await t("pt-count").innerText(), "4 点 / 6", "超出 caps 不追加");
    await batch.fill("31.233,121.474\n31.234,121.475");
    await batchAdd.click();
    eq(await page.locator(".leaflet-marker-icon.vtx").count(), 6, "批量追加标记至 caps 上限");
    await page.getByRole("button", { name: "上移顶点 6", exact: true }).click();
    eq(await t("vertex-5-lat").inputValue(), "31.234", "上移后重排");
    await page.getByRole("button", { name: "下移顶点 5", exact: true }).click();
    eq(await t("vertex-6-lat").inputValue(), "31.234", "下移后重排");
    await page.getByRole("button", { name: "上移顶点 6", exact: true }).click();
    await page.getByRole("button", { name: "删除顶点 4", exact: true }).click();
    eq(await page.locator(".leaflet-marker-icon.vtx").count(), 5, "删除坐标同步移除标记");
    eq(await t("vertex-4-lat").inputValue(), "31.234", "删除后保留调整顺序");
    eq(JSON.stringify(await t("f-type").locator("option").allTextContents()),
      JSON.stringify(Array.from({ length: 16 }, (_, type) => `Alarm Profile ${type}`)), "完整 Type 映射");
    await t("f-type").selectOption("15");
    const expected = [];
    for (let n = 1; n <= 5; n++) {
      expected.push({ lat: Number(await t(`vertex-${n}-lat`).inputValue()), lon: Number(await t(`vertex-${n}-lon`).inputValue()) });
    }
    await page.screenshot({ path: path.join(shots, "07-coordinate-editor.png") });
    await t("f-save").click();
    await until(async () => (await t("slot-0").innerText()).includes("Alarm Profile 15"), 10000, "设备确认写入并显示 Alarm Profile 15");
    const slot = dev().slots[0];
    const view = decodeRecord(slot.raw, slot.crc);
    eq(view.type, 15, "设备保存 Type 15");
    eq(JSON.stringify(view.points), JSON.stringify(expected), "设备按坐标列表顺序保存顶点");
  });
  await step("code=9 冲突：设备本地先改写 → 保存触发对比界面 → 采用设备版本", async () => {
    await page.reload();
    await t("tab-fences").click();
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
  await step("整套围栏同步保留槽位并更新选定档案", async () => {
    await t("batch-open").click();
    const editor = t("batch-json");
    const fences = JSON.parse(await editor.inputValue());
    const current = fences.find((f) => f.slot === 0);
    current.type = 3;
    await editor.fill(JSON.stringify(fences));
    await t("batch-save").click();
    await until(() => decodeRecord(dev().slots[0].raw, dev().slots[0].crc).type === 3, 10000, "设备接收整套围栏");
    await until(async () => (await t("slot-0").innerText()).includes("Alarm Profile 3"), 10000, "界面显示整套同步结果");
    eq(dev().slots.filter((slot) => slot.raw).length, fences.length, "保留清单内的槽");
  });
  await step("报警档案编辑", async () => {
    await t("tab-profiles").click();
    await t("p0-mode").waitFor();
    await t("p0-mode").selectOption("2");
    await t("p0-save").click();
    await until(() => dev().profiles[0]?.mode === 2, 10000, "设备档案 mode=2");
  });
  await step("CA3 证书面板：查询、本地预检、分片下发 http CA 与删除", async () => {
    const caKey = path.join(dir, "e2e-ca.key");
    const caPemPath = path.join(dir, "e2e-ca.pem");
    execFileSync("openssl", ["req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "365", "-subj", "/CN=E2E CA3 Test", "-addext", "basicConstraints=critical,CA:TRUE", "-keyout", caKey, "-out", caPemPath], { stdio: "pipe" });
    const caPem = readFileSync(caPemPath, "utf8");
    await t("tab-ca").click();
    await t("ca-refresh").waitFor();
    await t("ca-refresh").click();
    await until(async () => (await t("ca-row-http").innerText()).includes("none"), 8000, "查询 http=none");
    await t("ca-target").selectOption("http");
    await t("ca-pem").fill(caPem);
    await t("ca-inspect").click();
    await until(async () => (await t("ca-output").innerText()).includes("E2E CA3 Test"), 5000, "本地预检输出");
    await t("ca-upload").click();
    await until(async () => (await t("ca-row-http").innerText()).includes("E2E CA3 Test"), 10000, "http CA 生效");
    await t("ca-reset-http").click();
    await until(async () => (await t("ca-row-http").innerText()).includes("none"), 10000, "http CA 删除后恢复 none");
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
    eq(await page.locator("#ops option").count(), 17, "操作自动补全");
    await page.screenshot({ path: path.join(shots, "06-admin.png") });
  });
  const managed = "E2E-PREGISTERED";
  const managedRow = t(`dev-${managed}`);
  await step("设备总览新增离线设备并从详情预配围栏", async () => {
    await t("nav-devices").click();
    await t("device-create").click();
    await t("device-create-sn").fill(managed);
    await t("device-create-alias").fill("北门");
    await t("device-create-account").uncheck();
    await t("device-create-save").click();
    await managedRow.getByText("北门", { exact: true }).waitFor();
    await t("device-provision").click();
    await t("provision-slot").fill("4");
    await t("provision-start").click();
    await t("f-name").fill("预配围栏");
    await t("paste-coordinates").fill("31.2,121.4\n31.2,121.41\n31.21,121.4");
    await t("paste-add").click();
    await t("f-save").click();
    await t("fence-editor").waitFor({ state: "detached" });
    await t("tab-queue").click();
    await t("queue-rows").getByText("fence.put 槽 4").waitFor();
  });
  await step("设备总览编辑备注、按别名搜索、暂停与恢复监听", async () => {
    await t("nav-devices").click();
    await managedRow.getByRole("button", { name: "编辑别名" }).click();
    await t("device-edit-alias").fill("北门备用机");
    await t("device-dialog-save").click();
    await managedRow.getByText("北门备用机", { exact: true }).waitFor();
    const search = page.getByRole("searchbox", { name: "搜索设备" });
    await search.fill("备用机");
    await t(`dev-${SN}`).waitFor({ state: "detached" });
    await managedRow.getByRole("button", { name: "暂停监听" }).click();
    await managedRow.getByText("已暂停", { exact: true }).waitFor();
    await search.fill("");
    const filter = page.getByRole("combobox", { name: "筛选设备" });
    await filter.selectOption("paused");
    await t(`dev-${SN}`).waitFor({ state: "detached" });
    await managedRow.getByRole("button", { name: "恢复监听" }).click();
    await managedRow.waitFor({ state: "detached" });
    await filter.selectOption("all");
    await managedRow.getByRole("button", { name: "暂停监听" }).waitFor();
  });
  await step("MQTT 页切换订阅模式并实时增删自定义主题", async () => {
    await t("manage-subscriptions").click();
    const mode = t("discovery-mode");
    const rows = t("subscription-rows");
    await mode.selectOption("allowlist");
    await rows.getByText(`p2/${managed}/online`, { exact: true }).waitFor();
    await t("custom-topic").fill("lab/+/status");
    await t("custom-qos").selectOption("1");
    await t("custom-add").click();
    const custom = rows.getByRole("row").filter({ hasText: "lab/+/status" });
    await custom.getByText("自定义", { exact: true }).waitFor();
    await custom.getByRole("button", { name: "取消订阅" }).click();
    await custom.waitFor({ state: "detached" });
    await mode.selectOption("auto");
    await rows.getByText("p2/+/online", { exact: true }).waitFor();
  });
  await step("确认删除设备时，另一窗口通过 WebSocket 实时移除设备", async () => {
    await t("nav-devices").click();
    const observer = await ctx.newPage();
    try {
      await observer.goto(base + "/#/devices");
      const peerRow = observer.locator(`[data-test="dev-${managed}"]`);
      await peerRow.waitFor();
      await observer.locator('[data-test="ws-dot"].on').waitFor();
      await managedRow.getByRole("button", { name: "删除", exact: true }).click();
      eq(await t("device-clear-retained").isChecked(), true, "默认清理 Broker 保留态");
      eq(await t("device-purge-logs").isChecked(), false, "默认保留历史记录");
      await t("device-purge-logs").check();
      await t("device-dialog-save").click();
      await managedRow.waitFor({ state: "detached" });
      await peerRow.waitFor({ state: "detached" });
      eq((await page.request.get(`${base}/api/devices/${managed}`)).status(), 404, "设备已删除");
    } finally {
      await observer.close();
    }
  });
  await step("批量创建设备账户、一次性展示密码、重置与删除", async () => {
    await t("nav-devices").click();
    await t("account-batch").click();
    await t("account-batch-list").fill("PILOT001\nPILOT002, PILOT001");
    await t("account-batch-save").click();
    const rows = t("account-issued").locator("tr");
    await until(async () => (await rows.count()) === 2, 5000, "生成 2 个账户");
    const first = await rows.first().locator("td").nth(1).innerText();
    if (!/^[a-z][a-z2-9]{14}$/.test(first)) throw new Error("密码格式不符");
    eq((await t("account-dialog").innerText()).includes("broker.test"), true, "显示接入地址");
    await page.keyboard.press("Escape");
    eq(await t("account-dialog").isVisible(), true, "Esc 不关闭密码弹窗");
    await page.screenshot({ path: path.join(shots, "accounts-issued.png") });
    const [csv] = await Promise.all([page.waitForEvent("download"), t("account-csv").click()]);
    eq(readFileSync(await csv.path(), "utf8").includes(`PILOT001,PILOT001,${first},broker.test,8883`), true, "CSV 内容");
    await t("account-close").click();
    await t("dev-PILOT002").waitFor();
    await t("dev-PILOT001").locator('[data-test="account-manage"]').click();
    await t("account-reset").click();
    await t("account-issued").waitFor();
    eq((await rows.first().locator("td").nth(1).innerText()) === first, false, "重置后密码已变");
    await t("account-close").click();
    await t("dev-PILOT001").locator('[data-test="account-manage"]').click();
    await t("account-delete").click();
    await until(async () => (await t("dev-PILOT001").locator('[data-test="account-manage"]').innerText()) === "创建 MQTT 账户", 5000, "账户已删除");
    // 单台创建默认同时生成账户
    await t("device-create").click();
    await t("device-create-sn").fill("PILOT003");
    await t("device-create-save").click();
    await t("account-issued").waitFor();
    await t("account-close").click();
    await t("dev-PILOT003").waitFor();
    await page.screenshot({ path: path.join(shots, "accounts-devices.png") });
  });
  await step("窄屏设备总览筛选及实时日志", async () => {
    await page.setViewportSize({ width: 390, height: 844 });
    await t("nav-devices").click();
    await page.getByRole("searchbox", { name: "搜索设备" }).fill("不存在");
    await t(`dev-${SN}`).waitFor({ state: "detached" });
    await page.getByRole("searchbox", { name: "搜索设备" }).fill(SN);
    await t(`dev-${SN}`).locator("a").click();
    await t("tab-events").click();
    await until(async () => (await t("dev-log").locator("tr").count()) > 0, 8000, "详情日志");
    fleet.alarm(SN, { slot: 0, state: "enter" });
    await until(async () => (await t("dev-events").locator("tr").first().innerText()).includes("fence.alarm"), 8000, "实时围栏报警事件");
    eq(await page.evaluate(() => document.documentElement.scrollWidth), 390, "窄屏无页面级横向溢出");
  });
  await step("退出后 API 401、回登录页", async () => {
    await t("logout").click();
    await t("login-submit").waitFor();
    const r = await page.request.get(base + "/api/devices");
    eq(r.status(), 401, "退出后 /api/devices");
  });
  eq(pageErrors.length, 0, `页面脚本错误：${pageErrors.join(" | ")}`);
} catch (error) {
  failed = true;
  console.error(error);
  await page.screenshot({ path: path.join(shots, "failure.png") }).catch(() => undefined);
} finally {
  await browser.close().catch(() => undefined);
  await fleet.stop().catch(() => undefined);
  await app.close().catch(() => undefined);
  await new Promise((r) => aedes.close(() => r()));
  tcp.close();
  accountSvc.removeAllListeners("exit");
  accountSvc.kill();
  rmSync(dir, { recursive: true, force: true });
}
const pass = results.filter((r) => r.ok).length;
writeFileSync(path.join(shots, "e2e-result.json"), JSON.stringify({ browser: chrome, passed: pass, total: results.length, results }, null, 2));
console.log(`\nE2E：${pass}/${results.length} 通过${failed ? "（有失败，见 test-results/failure.png）" : ""}`);
process.exit(failed ? 1 : 0);
