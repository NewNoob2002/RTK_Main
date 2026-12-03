// 多 SN 模拟器集合 + 控制面（本地改写、报警/定位/故障注入、上下线）。
import { mkdirSync, readFileSync, writeFileSync, existsSync } from "node:fs";
import path from "node:path";
import { decodeRecord, type RecordView } from "../protocol/record.js";
import { MqttSim, type MqttSimOptions } from "./mqttSim.js";
import type { ProfileState, SimOptions, SimSnapshot, Source } from "./device.js";

export interface FleetOptions {
  url: string;
  username?: string;
  password?: string;
  sns: string[];
  telemetryMs?: number;
  device?: Partial<Omit<SimOptions, "sn" | "snapshot">>;
  /** 状态文件目录；存在则恢复，运行中周期保存 */
  stateDir?: string;
  /** 预置演示围栏（每台设备 2 个） */
  seed?: boolean;
  log?: (m: string) => void;
}

/** 以 (lat,lon) 为中心的演示三角形围栏。 */
export function demoView(name: string, lat: number, lon: number, d = 0.002, type = 0): RecordView {
  return {
    name,
    enable: 1,
    led_warn: 1,
    beep_warn: 1,
    motor_warn: 1,
    warn_type: 1,
    type,
    points: [
      { lat: lat + d, lon },
      { lat: lat - d, lon: lon - d },
      { lat: lat - d, lon: lon + d },
    ],
  };
}

export class SimFleet {
  readonly sims = new Map<string, MqttSim>();
  private saveTimer: NodeJS.Timeout | undefined;
  private lastSaved = new Map<string, string>();

  constructor(private readonly opts: FleetOptions) {
    opts.sns.forEach((sn, i) => {
      const snapshot = this.loadSnapshot(sn);
      const so: MqttSimOptions = {
        url: opts.url,
        username: opts.username,
        password: opts.password,
        telemetryMs: opts.telemetryMs,
        log: opts.log,
        device: { ...opts.device, sn, snapshot },
      };
      const sim = new MqttSim(so);
      if (!snapshot && opts.seed) {
        const lat = 31.2304 + i * 0.01;
        const lon = 121.4737;
        sim.device.position = { lat, lon };
        sim.device.localPut(0, demoView(`${sn}-A`, lat, lon), "console");
        sim.device.localPut(1, demoView(`${sn}-B`, lat + 0.01, lon + 0.01, 0.003, 1), "console");
      }
      this.sims.set(sn, sim);
    });
  }

  private statePath(sn: string): string | undefined {
    return this.opts.stateDir ? path.join(this.opts.stateDir, `${sn.replace(/[^A-Za-z0-9_.-]/g, "_")}.json`) : undefined;
  }
  private loadSnapshot(sn: string): SimSnapshot | undefined {
    const p = this.statePath(sn);
    if (!p || !existsSync(p)) return undefined;
    try {
      return JSON.parse(readFileSync(p, "utf8")) as SimSnapshot;
    } catch {
      return undefined;
    }
  }
  saveAll(): void {
    if (!this.opts.stateDir) return;
    mkdirSync(this.opts.stateDir, { recursive: true });
    for (const [sn, sim] of this.sims) {
      const s = JSON.stringify(sim.device.snapshot());
      if (this.lastSaved.get(sn) === s) continue;
      writeFileSync(this.statePath(sn)!, s);
      this.lastSaved.set(sn, s);
    }
  }

  async start(): Promise<void> {
    await Promise.all([...this.sims.values()].map((s) => s.start()));
    if (this.opts.stateDir) this.saveTimer = setInterval(() => this.saveAll(), 2000);
  }
  async stop(): Promise<void> {
    if (this.saveTimer) clearInterval(this.saveTimer);
    this.saveAll();
    await Promise.all([...this.sims.values()].map((s) => s.stop()));
  }

  get(sn: string): MqttSim {
    const s = this.sims.get(sn);
    if (!s) throw new Error(`未知 SN ${sn}`);
    return s;
  }

  summary(sn: string): Record<string, unknown> {
    const s = this.get(sn);
    const d = s.device;
    return {
      sn,
      connected: s.connected,
      set_ver: d.setVer,
      profile_rev: d.profileRev,
      fix: d.fix,
      alarm: d.alarm,
      position: d.position,
      stats: d.stats,
      faults: d.faults,
      limits: d.limits,
      ops: d.ops,
      slots: d.slots.map((x, slot) => ({ slot, ver: x.ver, crc: x.crc, view: x.raw ? decodeRecord(x.raw, x.crc!) : null })),
    };
  }

  // ---- 控制动作 ----
  localPut(sn: string, slot: number, view: RecordView, src: Exclude<Source, "mqtt"> = "web"): void {
    this.get(sn).device.localPut(slot, view, src);
  }
  localDelete(sn: string, slot: number, src: Exclude<Source, "mqtt"> = "web"): void {
    this.get(sn).device.localDelete(slot, src);
  }
  alarm(sn: string, a: { slot: number; state: "enter" | "exit"; position?: { lat: number; lon: number }; ts?: number }): void {
    this.get(sn).device.injectAlarm(a);
  }
  position(sn: string, lat: number, lon: number, fix?: "none" | "single" | "dgps" | "float" | "fixed"): void {
    const d = this.get(sn).device;
    d.position = { lat, lon };
    if (fix) d.fix = fix;
  }
  localProfile(sn: string, type: number, p: ProfileState): void {
    this.get(sn).device.localProfile(type, p);
  }
  faults(sn: string, f: { dropRequests?: number; dropResponses?: number }): void {
    const d = this.get(sn).device;
    if (f.dropRequests !== undefined) d.faults.dropRequests = f.dropRequests;
    if (f.dropResponses !== undefined) d.faults.dropResponses = f.dropResponses;
  }
  reboot(sn: string): void {
    this.get(sn).device.reboot(true);
  }
  offline(sn: string, abnormal = true): Promise<void> {
    return this.get(sn).goOffline(abnormal);
  }
  online(sn: string): Promise<void> {
    return this.get(sn).goOnline();
  }
}
