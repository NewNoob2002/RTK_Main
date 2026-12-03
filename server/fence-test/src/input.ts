// REST 输入校验：把 JSON 请求体转换为 RecordView / 档案 / 整套，非法即抛 InputError（HTTP 400）。
import { RecordError, type RecordView } from "../protocol/record.js";

export class InputError extends Error {}

const isObj = (v: unknown): v is Record<string, unknown> => typeof v === "object" && v !== null && !Array.isArray(v);
export function int(v: unknown, name: string, min: number, max: number): number {
  if (typeof v !== "number" || !Number.isInteger(v) || v < min || v > max) throw new InputError(`${name} 必须是 ${min}..${max} 的整数`);
  return v;
}
function flag(v: unknown, name: string, dflt: number): number {
  return v === undefined ? dflt : int(v, name, 0, 1);
}

/** 围栏 JSON → RecordView。未给出的标志位取默认；字段类型严格。 */
export function parseView(o: unknown): RecordView {
  if (!isObj(o)) throw new InputError("围栏必须是对象");
  if (typeof o.name !== "string") throw new InputError("name 必须是字符串");
  if (!Array.isArray(o.points)) throw new InputError("points 必须是数组");
  if (o.points.length > 255) throw new InputError("points 过多");
  const points = o.points.map((p, i) => {
    if (!isObj(p) || typeof p.lat !== "number" || typeof p.lon !== "number" || !Number.isFinite(p.lat) || !Number.isFinite(p.lon)) throw new InputError(`points[${i}] 必须是 {lat,lon} 有限数`);
    return { lat: p.lat, lon: p.lon };
  });
  const warn = o.warn_type === undefined ? 1 : int(o.warn_type, "warn_type", 1, 2);
  return {
    name: o.name,
    enable: flag(o.enable, "enable", 1),
    led_warn: flag(o.led_warn, "led_warn", 1),
    beep_warn: flag(o.beep_warn, "beep_warn", 1),
    motor_warn: flag(o.motor_warn, "motor_warn", 1),
    warn_type: warn,
    type: o.type === undefined ? 0 : int(o.type, "type", 0, 255),
    points,
  };
}

export function parseSlot(v: unknown): number {
  return int(v, "slot", 0, 255);
}
export function optU32(v: unknown, name: string): number | undefined {
  return v === undefined ? undefined : int(v, name, 0, 4294967295);
}

export interface ProfileInput {
  mode: number;
  sound: number;
  blink_ms: number | null;
  motor: number;
}
export function parseProfile(o: unknown): ProfileInput {
  if (!isObj(o)) throw new InputError("档案必须是对象");
  const blink = o.blink_ms;
  if (blink !== null && !(typeof blink === "number" && Number.isInteger(blink) && (blink === 0 || (blink >= 100 && blink <= 2000)))) throw new InputError("blink_ms 必须为 null、0 或 100..2000");
  return { mode: int(o.mode, "mode", 0, 3), sound: int(o.sound, "sound", 0, 255), blink_ms: blink as number | null, motor: int(o.motor, "motor", 0, 1) };
}

export function inputMessage(e: unknown): string | undefined {
  if (e instanceof InputError) return e.message;
  if (e instanceof RecordError) return `记录非法（code ${e.code}）：${e.message}`;
  return undefined;
}
