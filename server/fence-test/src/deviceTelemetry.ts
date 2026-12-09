// 校验 v1.1 遥测并整理设备健康快照。围栏/档案修订号的对账仍由 DeviceManager 调度。
import type { DeviceHealth, TelemetryV11 } from "../protocol/envelope.js";
import { parseObject } from "../protocol/envelope.js";
import type { Schemas } from "../protocol/schemas.js";
import type { DeviceRow } from "./db.js";
import { FIX_NAME, parseGga } from "./gga.js";

export interface DeviceTelemetryState {
  fix?: string;
  alarm?: number;
  lat?: number;
  lon?: number;
  gga?: string;
  telemetry?: TelemetryV11;
  health: DeviceHealth;
}

export function decodeTelemetry(payload: Buffer, retained: boolean, schemas: Schemas): TelemetryV11 | string {
  if (retained) return "忽略保留的周期遥测";
  if (payload.length > 1024) return "遥测超过 1024 B";
  const parsed = parseObject(payload);
  if (!parsed.ok) return parsed.reason ?? "遥测载荷非法";
  const errors = schemas.check("v1_1", "telemetry", parsed.payload);
  if (errors.length) return errors[0].message;
  const { v, fix, alarm, set_ver, profile_rev, net_rtk, lat, lon, alt_m, sats, soc, charging, csq, gga } = parsed.payload as unknown as TelemetryV11;
  return { v, fix, alarm, set_ver, profile_rev, net_rtk, lat, lon, alt_m, sats, soc, charging, csq, gga };
}

export function mergeHealth(health: DeviceHealth, { soc, charging, csq, uptime_s, net_rtk, remote_alarm }: DeviceHealth): void {
  if (soc !== undefined) health.soc = soc;
  if (charging !== undefined) health.charging = charging;
  if (csq !== undefined) health.csq = csq;
  if (uptime_s !== undefined) health.uptime_s = uptime_s;
  if (net_rtk !== undefined) health.net_rtk = net_rtk;
  if (remote_alarm !== undefined) health.remote_alarm = remote_alarm;
}

export function applyTelemetry(d: DeviceTelemetryState, t: TelemetryV11): void {
  d.telemetry = t;
  d.fix = t.fix;
  d.alarm = t.alarm;
  const located = t.fix !== "none" && t.lat !== undefined && t.lon !== undefined;
  d.lat = located ? t.lat : undefined;
  d.lon = located ? t.lon : undefined;
  d.gga = t.gga;
  mergeHealth(d.health, t);
}

export function applyLegacyTelemetry(d: DeviceTelemetryState, payload: Record<string, unknown>): void {
  d.telemetry = undefined;
  d.alarm = Number(payload.warn_status);
  if (payload.net_rtk === 0 || payload.net_rtk === 1) mergeHealth(d.health, { net_rtk: payload.net_rtk });
  if (d.alarm === 2) {
    d.fix = "none";
    d.lat = d.lon = d.gga = undefined;
    return;
  }
  if (typeof payload.gga !== "string") return;
  const g = parseGga(payload.gga);
  if (!g) return;
  d.lat = g.lat;
  d.lon = g.lon;
  d.gga = payload.gga;
  d.fix = FIX_NAME[g.quality] ?? String(g.quality);
}

export function telemetryColumns(d: DeviceTelemetryState): Partial<DeviceRow> {
  return {
    alarm: d.alarm, lat: d.lat, lon: d.lon, gga: d.gga, fix: d.fix,
    telemetry_json: d.telemetry ? JSON.stringify(d.telemetry) : null,
    health_json: JSON.stringify(d.health),
  };
}
