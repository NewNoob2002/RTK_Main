#!/usr/bin/env node
// S0 v1.0 双向一致性测试工具。
//   测设备： node dist/conformance/cli.js device --broker mqtt://host:1883 --sn SN001 [--write] [--slow]
//   测服务器：node dist/conformance/cli.js server --server-url http://host:8080 --user admin --password *** --broker mqtt://host:1883
// 输出：终端文本；--json <file> / --text <file> 另存报告。存在失败用例时退出码为 1。
import { readFileSync, writeFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { CA3_TARGETS, type Ca3Target } from "../protocol/codes.js";
import { inspectCaPem, isCaTarget } from "../protocol/ca3.js";
import { describe } from "../protocol/client.js";
import { Schemas, resolveSpecDir } from "../protocol/schemas.js";
import { redactText } from "../src/redact.js";
import { buildReport, toText, type CaseResult } from "./report.js";
import { runCases } from "./runner.js";
import { ServerSide, type ServerSideTls } from "./serverSide.js";
import { deviceSuite } from "./testDevice.js";
import { serverSuite } from "./testServer.js";

const HELP = `用法:
  conformance device --broker <mqtt-url> --sn <SN> [--username u --password p] [--write] [--slow] [--only <regex>]
      对真实设备/模拟器执行 S0 + CA3 用例（本工具扮演服务器）。默认只跑只读用例；--write 才执行会改变设备的用例
      （仅用空闲槽/空 http CA 槽，结束时清理）；--slow 包含 60 s 事务超时等慢用例。
  conformance server --server-url <http(s)://host:port> --user <u> --password <p> --broker <mqtt-url>
                     [--broker-user u --broker-password p] [--sn <测试SN>] [--slow] [--insecure] [--only <regex>]
      对 fence-svc 执行 S0 用例（本工具扮演设备，需与被测服务器共用 broker；使用随机测试 SN，结束后重置该 SN）。
  conformance ca3 <get|set|reset> --broker <mqtt-url> --sn <SN> [--target mqtt|ntrip|http|all]
                  [--pem <file>] [--skip-precheck] [--wait-event <sec>] [--username u --password p]
      直连 broker 对真实 P2 设备或模拟器执行 CA3 远程查询、分片上传（含 MQTT 两段试连等待 dev.ca 与对账）或删除。
TLS 选项: --ca <file> --cert <file> --key <file> --servername <host> --insecure
通用: --json <file> --text <file> --spec-dir <dir> --quiet
环境变量: MQTT_URL MQTT_USERNAME MQTT_PASSWORD MQTT_CA_FILE MQTT_CERT_FILE MQTT_KEY_FILE MQTT_TLS_SERVERNAME FENCE_SERVER_URL FENCE_USER FENCE_PASSWORD FENCE_SPEC_DIR`;

const { values: v, positionals } = parseArgs({
  allowPositionals: true,
  options: {
    broker: { type: "string" },
    username: { type: "string" },
    password: { type: "string" },
    "broker-user": { type: "string" },
    "broker-password": { type: "string" },
    sn: { type: "string" },
    write: { type: "boolean" },
    slow: { type: "boolean" },
    only: { type: "string" },
    json: { type: "string" },
    text: { type: "string" },
    "spec-dir": { type: "string" },
    "server-url": { type: "string" },
    user: { type: "string" },
    insecure: { type: "boolean" },
    ca: { type: "string" },
    cert: { type: "string" },
    key: { type: "string" },
    servername: { type: "string" },
    target: { type: "string" },
    pem: { type: "string" },
    "skip-precheck": { type: "boolean" },
    "wait-event": { type: "string" },
    quiet: { type: "boolean" },
    help: { type: "boolean", short: "h" },
  },
});

const mode = positionals[0];
if (v.help || (mode !== "device" && mode !== "server" && mode !== "ca3")) {
  console.log(HELP);
  process.exit(v.help ? 0 : 2);
}

const broker = v.broker ?? process.env.MQTT_URL ?? "mqtt://127.0.0.1:1883";
const specDir = resolveSpecDir(v["spec-dir"]);
const schemas = new Schemas(specDir);
const mqttTls: ServerSideTls = {
  caFile: v.ca ?? process.env.MQTT_CA_FILE,
  certFile: v.cert ?? process.env.MQTT_CERT_FILE,
  keyFile: v.key ?? process.env.MQTT_KEY_FILE,
  servername: v.servername ?? process.env.MQTT_TLS_SERVERNAME,
  rejectUnauthorized: v.insecure ? false : process.env.MQTT_TLS_REJECT_UNAUTHORIZED !== "false",
};
const secrets: string[] = [];
const pw = v.password ?? process.env.FENCE_PASSWORD ?? process.env.MQTT_PASSWORD;
if (pw) secrets.push(pw);
if (v["broker-password"]) secrets.push(v["broker-password"]);
const out = (s: string): void => {
  if (!v.quiet) process.stdout.write(redactText(s, secrets));
};

if (mode === "ca3") {
  const action = positionals[1];
  const sn = v.sn;
  if (!sn || !["get", "set", "reset"].includes(action ?? "")) {
    console.error("ca3 模式需要子命令 <get|set|reset> 与 --sn <SN>");
    process.exit(2);
  }
  const s = new ServerSide(broker, sn, schemas, { username: v.username ?? process.env.MQTT_USERNAME, password: v.password ?? process.env.MQTT_PASSWORD, tls: mqttTls });
  await s.start();
  let exitCode = 0;
  try {
    const caps = await s.fence.getCaps();
    if (caps.kind !== "ok") throw new Error(`dev.caps 失败：${describe(caps)}`);
    out(`设备 ${sn} fw=${caps.data.fw} CA3=${s.fence.supports("cfg.ca.get") && s.fence.supports("cfg.ca.set") && s.fence.supports("cfg.ca.reset") ? "已宣告" : "未宣告"}\n`);
    if (action === "get") {
      const t = v.target ?? "all";
      const list: readonly Ca3Target[] = t === "all" ? CA3_TARGETS : isCaTarget(t) ? [t] : (() => { throw new Error(`非法 target: ${t}`); })();
      const summary: Record<string, unknown> = {};
      for (const item of list) {
        const r = await s.fence.caGet(item);
        summary[item] = r;
        out(`cfg.ca.get(${item}) → ${r.kind === "ok" ? JSON.stringify(r.data) : describe(r)}\n`);
        if (r.kind !== "ok") exitCode = 1;
      }
      if (v.json) writeFileSync(v.json, JSON.stringify({ sn, action, results: summary }, null, 2) + "\n");
    } else if (action === "reset") {
      const t = v.target;
      if (!isCaTarget(t)) throw new Error("reset 需要 --target mqtt|ntrip|http");
      const r = await s.fence.caReset(t);
      out(`cfg.ca.reset(${t}) → ${r.kind === "ok" ? JSON.stringify(r.data) : describe(r)}\n`);
      if (r.kind !== "ok") exitCode = 1;
      if (v.json) writeFileSync(v.json, JSON.stringify({ sn, action, target: t, result: r }, null, 2) + "\n");
    } else {
      const t = v.target;
      if (!isCaTarget(t)) throw new Error("set 需要 --target mqtt|ntrip|http");
      if (!v.pem) throw new Error("set 需要 --pem <file>");
      const pem = readFileSync(v.pem);
      const inspect = inspectCaPem(pem);
      out(`本地预检: size=${inspect.size} B pages=${inspect.pages} sha256=${inspect.sha256.slice(0, 16)}… ok=${inspect.ok}${inspect.reason ? ` (${inspect.reason})` : ""}\n`);
      if (!v["skip-precheck"] && !inspect.ok) {
        throw new Error(`本地预检未通过（code=${inspect.code} ${inspect.reason ?? ""}）；负向联调请加 --skip-precheck`);
      }
      const evtFrom = s.events.length;
      const onlineFrom = s.online.length;
      const t0 = Date.now();
      const up = await s.fence.caUpload(t, pem, {
        onPage: ({ page, pages, result }) => {
          out(`  page ${page + 1}/${pages}: ${result.kind === "ok" ? JSON.stringify(result.data) : describe(result)}\n`);
        },
      });
      const uploadMs = Date.now() - t0;
      const record: Record<string, unknown> = { sn, target: t, sha256: up.sha256, size: up.size, pages: up.pages, upload_ms: uploadMs, result: up.result };
      if (up.result.kind !== "ok") {
        exitCode = 1;
      } else if (t === "mqtt" && up.result.data.staged) {
        const waitSec = Number(v["wait-event"] ?? 75);
        if (waitSec > 0) {
          out(`已暂存（${uploadMs} ms），等待 dev.ca 事件（最多 ${waitSec} s）…\n`);
          const tWait = Date.now();
          const evt = await s.waitEvent((e) => e.evt === "dev.ca" && e.sha256 === up.sha256, waitSec * 1000, evtFrom);
          const settleMs = Date.now() - tWait;
          record.settle_ms = settleMs;
          record.event = evt ?? null;
          if (evt) {
            const schemaErrs = schemas.checkEvent(evt);
            out(`收到 dev.ca（${settleMs} ms）：${JSON.stringify(evt)}${schemaErrs.length ? ` [Schema异常: ${schemaErrs[0].message}]` : ""}\n`);
            if (schemaErrs.length || evt.applied !== true) exitCode = 1;
          } else {
            out(`等待 dev.ca 超时（${waitSec} s），等待设备上线并对账…\n`);
            await s.waitOnline(true, 15_000, onlineFrom);
            exitCode = 1;
          }
          const after = await s.fence.caGet("mqtt");
          record.after = after;
          out(`对账 cfg.ca.get(mqtt) → ${after.kind === "ok" ? JSON.stringify(after.data) : describe(after)}\n`);
        }
      }
      if (v.json) writeFileSync(v.json, JSON.stringify(record, null, 2) + "\n");
    }
  } finally {
    await s.stop();
  }
  process.exit(exitCode);
}
const onResult = (r: CaseResult): void => out(`[${r.status.toUpperCase()}] ${r.id} ${r.title}${r.status === "fail" ? "\n        " + r.detail : ""}\n`);
const only = v.only ? new RegExp(v.only) : undefined;
const t0 = Date.now();

let results: CaseResult[] = [];
let target: Record<string, unknown> = {};
if (mode === "device") {
  const sn = v.sn;
  if (!sn) {
    console.error("device 模式需要 --sn");
    process.exit(2);
  }
  target = { broker: broker.replace(/\/\/[^@/]*@/, "//***@"), sn, write: !!v.write, slow: !!v.slow };
  const s = new ServerSide(broker, sn, schemas, { username: v.username ?? process.env.MQTT_USERNAME, password: v.password ?? process.env.MQTT_PASSWORD, tls: mqttTls });
  await s.start();
  try {
    results = await runCases(deviceSuite(s, { schemas, specDir }), { slow: !!v.slow, write: !!v.write, only, onResult });
  } finally {
    await s.stop();
  }
} else {
  const serverUrl = v["server-url"] ?? process.env.FENCE_SERVER_URL;
  const user = v.user ?? process.env.FENCE_USER ?? "admin";
  const password = v.password ?? process.env.FENCE_PASSWORD;
  if (!serverUrl || !password) {
    console.error("server 模式需要 --server-url 与 --password（或环境变量 FENCE_SERVER_URL / FENCE_PASSWORD）");
    process.exit(2);
  }
  target = { server: serverUrl, broker: broker.replace(/\/\/[^@/]*@/, "//***@"), slow: !!v.slow };
  const suite = serverSuite({
    serverUrl,
    user,
    password,
    brokerUrl: broker,
    brokerUser: v["broker-user"] ?? process.env.MQTT_USERNAME,
    brokerPass: v["broker-password"] ?? process.env.MQTT_PASSWORD,
    sn: v.sn,
    schemas,
    insecureTls: v.insecure,
  });
  await suite.start();
  try {
    results = await runCases(suite.cases, { slow: !!v.slow, write: true, only, onResult });
  } finally {
    await suite.stop();
  }
}

const report = buildReport(mode, target, t0, results);
const text = redactText(toText(report), secrets);
out("\n" + text);
if (v.json) writeFileSync(v.json, redactText(JSON.stringify(report, null, 2), secrets) + "\n");
if (v.text) writeFileSync(v.text, text);
process.exit(report.summary.fail === 0 ? 0 : 1);
