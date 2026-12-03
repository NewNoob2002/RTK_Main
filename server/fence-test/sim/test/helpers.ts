// 测试辅助：无 I/O 回环（SimDevice ⇄ DeviceSession/FenceClient），ManualClock 控时。
import { readFileSync } from "node:fs";
import path from "node:path";
import { ManualClock } from "../../protocol/clock.js";
import { DeviceSession, type TraceEntry } from "../../protocol/session.js";
import { FenceClient } from "../../protocol/client.js";
import { parseStrict } from "../../protocol/json.js";
import { Schemas, resolveSpecDir } from "../../protocol/schemas.js";
import { decodeRecordB64, encodeRecord, type RecordView } from "../../protocol/record.js";
import { SimDevice, type Out, type SimOptions } from "../device.js";

export const spec = resolveSpecDir();
export const schemas = new Schemas(spec);
export const loadVectors = (n: string) => parseStrict(readFileSync(path.join(spec, "vectors", n), "utf8")).value as any;

export function tri(name: string, o: Partial<RecordView> = {}): RecordView {
  return {
    name,
    enable: 1,
    led_warn: 1,
    beep_warn: 1,
    motor_warn: 0,
    warn_type: 1,
    type: 0,
    points: [
      { lat: 0, lon: 0 },
      { lat: 0, lon: 1 },
      { lat: 1, lon: 0 },
    ],
    ...o,
  };
}
export const rawOf = (v: RecordView) => encodeRecord(v);

export interface Loop {
  clock: ManualClock;
  dev: SimDevice;
  session: DeviceSession;
  client: FenceClient;
  events: any[];
  resps: string[];
  trace: TraceEntry[];
  /** 丢弃设备 → 服务器方向的应答（故障注入，仅影响回环） */
  drop: { resp: number; req: number };
}

export function makeLoop(opts: Partial<SimOptions> = {}, sessionOpts: { respTimeoutMs?: number } = {}): Loop {
  const clock = new ManualClock();
  const events: any[] = [];
  const resps: string[] = [];
  const trace: TraceEntry[] = [];
  let session!: DeviceSession;
  const dev = new SimDevice({ sn: "T1", clock, ...opts }, (o: Out) => {
    if (o.channel === "evt") events.push(JSON.parse(o.payload));
    else {
      resps.push(o.payload);
      session.handleResponse(o.payload);
    }
  });
  session = new DeviceSession({
    sn: "T1",
    clock,
    schemas,
    trace: (e) => trace.push(e),
    publisher: { publish: (_t, payload) => dev.receive(payload) },
    ...sessionOpts,
  });
  const client = new FenceClient(session);
  return { clock, dev, session, client, events, resps, trace, drop: { resp: 0, req: 0 } };
}

/** 直接对设备发请求文本并取回应答对象。 */
export function callRaw(dev: SimDevice, text: string): any | undefined {
  let got: any;
  const real = (dev as any).out as (o: Out) => void;
  (dev as any).out = (o: Out) => {
    if (o.channel === "resp") got = JSON.parse(o.payload);
    real(o);
  };
  dev.receive(text);
  (dev as any).out = real;
  return got;
}

export { decodeRecordB64 };
