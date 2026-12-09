import type { DeviceHealth, TelemetryV11 } from "../../../protocol/envelope.js";
import { badge, h } from "../dom.js";

export interface DeviceSummary {
  sn: string;
  alias: string;
  enabled: boolean;
  online: boolean;
  fw: string | null;
  last_seen: number;
  sync_state: string;
  sync_note: string;
  set_ver: number | null;
  profile_rev: number | null;
  fix: string | null;
  alarm: number | null;
  position: { lat: number; lon: number } | null;
  gga: string | null;
  health: DeviceHealth;
  telemetry: TelemetryV11 | null;
  capabilities: { supportsProfileList: boolean; supportsRemoteAlarm: boolean; supportsCa3: boolean };
  conflicts_open: number;
  queue_pending: number;
}

export function capabilityBadges(d: DeviceSummary): HTMLElement[] {
  const { supportsProfileList, supportsRemoteAlarm, supportsCa3 } = d.capabilities;
  return [
    badge(supportsProfileList || supportsRemoteAlarm || d.telemetry ? "v1.1" : "v1.0", "pri"),
    ...(supportsCa3 ? [badge("CA3", "pri")] : []),
  ];
}

export function fixBadge(fix: string | null): HTMLElement {
  return badge(fix ?? "—", fix === "fixed" ? "ok" : fix === "float" || fix === "dgps" ? "pri" : "mut");
}

export function hasFenceAlarm(d: DeviceSummary): boolean {
  return d.alarm === 1;
}

export function alarmBadges(d: DeviceSummary): HTMLElement[] {
  const fenceAlarm = hasFenceAlarm(d);
  const fenceText = fenceAlarm ? "围栏报警" : d.alarm === 2 ? "无定位" : d.alarm === 0 ? "围栏正常" : "—";
  return [
    badge(fenceText, fenceAlarm ? "err" : "mut"),
    ...(d.health.remote_alarm === 1 ? [badge("远程报警", "err")] : []),
  ];
}

export function battery(health: DeviceHealth): HTMLElement {
  const { soc, charging } = health;
  return h("span", { class: "battery-reading" },
    h("span", { class: "battery-icon", "aria-hidden": "true" }, h("i", { style: `width:${soc ?? 0}%` })),
    soc === undefined ? "—" : `${soc}%`,
    charging === 1 ? h("span", { class: "charge", title: "充电中", "aria-label": "充电中", text: "⚡" }) : null);
}

export function signal(csq?: number): HTMLElement {
  const bars = csq === undefined || csq === 0 ? 0 : Math.ceil(csq / 8);
  return h("span", { class: "signal-reading", title: "4G 信号 CSQ（0–31）" },
    h("span", { class: "signal-bars", "aria-hidden": "true" }, ...Array.from({ length: 4 }, (_, i) => h("i", { class: i < bars ? "on" : "" }))),
    csq ?? "—");
}
