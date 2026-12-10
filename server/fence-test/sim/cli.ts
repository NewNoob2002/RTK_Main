#!/usr/bin/env node
// 设备模拟器命令行：多 SN、可选控制面、状态持久化。
//   node dist/sim/cli.js --broker mqtt://127.0.0.1:1883 --count 3 --prefix SIM --seed --control-port 7071
import { readFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { startControl } from "./control.js";
import { OPS } from "../protocol/codes.js";
import { SimFleet } from "./fleet.js";

const { values: v } = parseArgs({
  options: {
    broker: { type: "string" },
    username: { type: "string" },
    password: { type: "string" },
    sn: { type: "string" },
    count: { type: "string" },
    prefix: { type: "string" },
    "telemetry-ms": { type: "string" },
    "control-port": { type: "string" },
    "control-host": { type: "string" },
    "state-dir": { type: "string" },
    seed: { type: "boolean" },
    legacy: { type: "boolean" },
    ca3: { type: "boolean" },
    "ca3-mqtt-pem": { type: "string" },
    slots: { type: "string" },
    "max-up-bytes": { type: "string" },
    "max-down-bytes": { type: "string" },
    help: { type: "boolean", short: "h" },
  },
});

if (v.help) {
  console.log(`用法: sim --broker <url> [--sn A,B | --count N --prefix P] [--seed] [--legacy [--ca3]] [--ca3-mqtt-pem file]
          [--telemetry-ms 5000] [--control-port 7071] [--state-dir dir] [--slots 10] [--max-up-bytes 1024] [--max-down-bytes 1500]
环境变量: MQTT_URL MQTT_USERNAME MQTT_PASSWORD SIM_CONTROL_TOKEN`);
  process.exit(0);
}

const url = v.broker ?? process.env.MQTT_URL ?? "mqtt://127.0.0.1:1883";
const sns = v.sn ? v.sn.split(",").map((s) => s.trim()).filter(Boolean) : Array.from({ length: Number(v.count ?? 1) }, (_, i) => `${v.prefix ?? "SIM"}${String(i + 1).padStart(4, "0")}`);
const fleet = new SimFleet({
  url,
  username: v.username ?? process.env.MQTT_USERNAME,
  password: v.password ?? process.env.MQTT_PASSWORD,
  sns,
  telemetryMs: v["telemetry-ms"] ? Number(v["telemetry-ms"]) : 5000,
  stateDir: v["state-dir"],
  seed: v.seed,
  device: {
    ops: v.legacy ? OPS : undefined,
    slots: v.slots ? Number(v.slots) : undefined,
    maxUpBytes: v["max-up-bytes"] ? Number(v["max-up-bytes"]) : undefined,
    maxDownBytes: v["max-down-bytes"] ? Number(v["max-down-bytes"]) : undefined,
    ca3:
      v.ca3 || v["ca3-mqtt-pem"]
        ? { enabled: true, initial: v["ca3-mqtt-pem"] ? { mqtt: readFileSync(v["ca3-mqtt-pem"]) } : undefined }
        : undefined,
  },
  log: (m) => console.log(m),
});
await fleet.start();
console.log(`模拟器已上线: ${sns.join(", ")} → ${url.replace(/\/\/[^@/]*@/, "//***@")}`);
if (v["control-port"]) {
  await startControl(fleet, Number(v["control-port"]), v["control-host"] ?? "127.0.0.1", process.env.SIM_CONTROL_TOKEN);
  console.log(`控制面: http://${v["control-host"] ?? "127.0.0.1"}:${v["control-port"]}/sims`);
}
const bye = async () => {
  await fleet.stop();
  process.exit(0);
};
process.on("SIGINT", bye);
process.on("SIGTERM", bye);
