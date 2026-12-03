#!/usr/bin/env node
// S0 v1.0 双向一致性测试工具。
//   测设备： node dist/conformance/cli.js device --broker mqtt://host:1883 --sn SN001 [--write] [--slow]
//   测服务器：node dist/conformance/cli.js server --server-url http://host:8080 --user admin --password *** --broker mqtt://host:1883
// 输出：终端文本；--json <file> / --text <file> 另存报告。存在失败用例时退出码为 1。
import { writeFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { Schemas, resolveSpecDir } from "../protocol/schemas.js";
import { redactText } from "../src/redact.js";
import { buildReport, toText, type CaseResult } from "./report.js";
import { runCases } from "./runner.js";
import { ServerSide } from "./serverSide.js";
import { deviceSuite } from "./testDevice.js";
import { serverSuite } from "./testServer.js";

const HELP = `用法:
  conformance device --broker <mqtt-url> --sn <SN> [--username u --password p] [--write] [--slow] [--only <regex>]
      对真实设备/模拟器执行 S0 用例（本工具扮演服务器）。默认只跑只读用例；--write 才执行会改变设备的用例
      （仅用空闲槽，结束时清理）；--slow 包含 60 s 事务超时等慢用例。
  conformance server --server-url <http(s)://host:port> --user <u> --password <p> --broker <mqtt-url>
                     [--broker-user u --broker-password p] [--sn <测试SN>] [--slow] [--insecure] [--only <regex>]
      对 fence-svc 执行 S0 用例（本工具扮演设备，需与被测服务器共用 broker；使用随机测试 SN，结束后重置该 SN）。
通用: --json <file> --text <file> --spec-dir <dir> --quiet
环境变量: MQTT_URL MQTT_USERNAME MQTT_PASSWORD FENCE_SERVER_URL FENCE_USER FENCE_PASSWORD FENCE_SPEC_DIR`;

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
    quiet: { type: "boolean" },
    help: { type: "boolean", short: "h" },
  },
});

const mode = positionals[0];
if (v.help || (mode !== "device" && mode !== "server")) {
  console.log(HELP);
  process.exit(v.help ? 0 : 2);
}

const broker = v.broker ?? process.env.MQTT_URL ?? "mqtt://127.0.0.1:1883";
const specDir = resolveSpecDir(v["spec-dir"]);
const schemas = new Schemas(specDir);
const secrets: string[] = [];
const pw = v.password ?? process.env.FENCE_PASSWORD ?? process.env.MQTT_PASSWORD;
if (pw) secrets.push(pw);
if (v["broker-password"]) secrets.push(v["broker-password"]);
const out = (s: string): void => {
  if (!v.quiet) process.stdout.write(redactText(s, secrets));
};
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
  const s = new ServerSide(broker, sn, schemas, { username: v.username ?? process.env.MQTT_USERNAME, password: v.password ?? process.env.MQTT_PASSWORD });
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
