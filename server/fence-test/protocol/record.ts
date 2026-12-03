// 围栏二进制记录 ↔ JSON 视图编解码（S0 v1.0 附录 A）。
// 布局：name[16] | enable led beep motor | warn_type | count | type | reserved(0) | count×(lat f64LE, lon f64LE)。
// 解码顺序与错误码严格对应规范：base64(1) → 长度(1) → CRC(4) → 点数(3) → 名称(1) → 保留(1) → 标记(3) → 坐标(3) → 重复闭合点(3)。
import { Code, PROTO } from "./codes.js";
import { crc32 } from "./crc32.js";

export const FLAG_KEYS = ["enable", "led_warn", "beep_warn", "motor_warn"] as const;
export const HEAD = PROTO.RECORD_HEAD;

export interface PointView {
  lat: number;
  lon: number;
}
export interface RecordView {
  name: string;
  enable: number;
  led_warn: number;
  beep_warn: number;
  motor_warn: number;
  warn_type: number;
  type: number;
  points: PointView[];
}

/** 记录解码/编码失败，携带规范规定的应答码。 */
export class RecordError extends Error {
  constructor(
    readonly code: number,
    reason: string,
  ) {
    super(reason);
    this.name = "RecordError";
  }
}

function need(cond: boolean, code: number, reason: string): void {
  if (!cond) throw new RecordError(code, reason);
}

const B64_RE = /^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/][AQgw]==|[A-Za-z0-9+/]{2}[AEIMQUYcgkosw048]=)?$/;

/** 规范形式 base64 → 字节（含填充、字母表、尾位均须规范）；失败 code=1。 */
export function fromBase64(s: string): Uint8Array {
  need(typeof s === "string" && B64_RE.test(s), Code.BAD_REQUEST, "base64");
  const buf = Buffer.from(s, "base64");
  need(buf.toString("base64") === s, Code.BAD_REQUEST, "base64 规范形式");
  return new Uint8Array(buf.buffer, buf.byteOffset, buf.length);
}

export function toBase64(raw: Uint8Array): string {
  return Buffer.from(raw.buffer, raw.byteOffset, raw.length).toString("base64");
}

/** 与 FenceGeo::quantize 一致：1e-7 度量化，用于识别重复闭合点。 */
export function quantize(v: number): number {
  return Math.trunc(v * 1e7 + (v < 0 ? -0.5 : 0.5));
}

const utf8Strict = new TextDecoder("utf-8", { fatal: true, ignoreBOM: true });

/** 解码并校验一条完整记录；`crc` 为随记录给出的 CRC32。 */
export function decodeRecord(raw: Uint8Array, crc: number): RecordView {
  need(raw.length >= HEAD, Code.BAD_REQUEST, "记录头不完整");
  const count = raw[21];
  need(raw.length === HEAD + count * PROTO.POINT_BYTES, Code.BAD_REQUEST, "点数与长度不符");
  need(crc32(raw) === crc, Code.CRC_MISMATCH, "CRC32 不符");
  need(count >= 3 && count <= PROTO.MAX_WIRE_POINTS, Code.OUT_OF_RANGE, "点数越界");

  let end = 16;
  while (end > 0 && raw[end - 1] === 0) end--;
  const nameBytes = raw.subarray(0, end);
  need(end > 0 && !nameBytes.includes(0), Code.BAD_REQUEST, "名称为空或填充非法");
  let name: string;
  try {
    name = utf8Strict.decode(nameBytes);
  } catch {
    throw new RecordError(Code.BAD_REQUEST, "名称 UTF-8 非法");
  }
  need(raw[23] === 0, Code.BAD_REQUEST, "保留字节非零");
  need(Math.max(raw[16], raw[17], raw[18], raw[19]) <= 1 && (raw[20] === 1 || raw[20] === 2), Code.OUT_OF_RANGE, "标记越界");
  const dv = new DataView(raw.buffer, raw.byteOffset, raw.length);
  const points: PointView[] = [];
  for (let i = 0; i < count; i++) {
    const lat = dv.getFloat64(HEAD + i * 16, true);
    const lon = dv.getFloat64(HEAD + i * 16 + 8, true);
    need(Number.isFinite(lat) && Number.isFinite(lon) && Math.abs(lat) <= 90 && Math.abs(lon) <= 180, Code.OUT_OF_RANGE, "坐标越界或非有限");
    points.push({ lat, lon });
  }
  const f = points[0];
  const l = points[points.length - 1];
  need(quantize(f.lat) !== quantize(l.lat) || quantize(f.lon) !== quantize(l.lon), Code.OUT_OF_RANGE, "重复闭合点");
  return {
    name,
    enable: raw[16],
    led_warn: raw[17],
    beep_warn: raw[18],
    motor_warn: raw[19],
    warn_type: raw[20],
    type: raw[22],
    points,
  };
}

/** base64 + CRC 一步解码。 */
export function decodeRecordB64(rec: string, crc: number): RecordView {
  return decodeRecord(fromBase64(rec), crc);
}

/** JSON 视图 → 记录字节（并按解码规则复核）。名称按 UTF-8 字节计 1..16。 */
export function encodeRecord(view: RecordView): Uint8Array {
  const name = Buffer.from(view.name, "utf8");
  need(name.length >= 1 && name.length <= 16 && !name.includes(0), Code.BAD_REQUEST, "名称长度或 NUL");
  need(view.points.length <= PROTO.MAX_WIRE_POINTS, Code.OUT_OF_RANGE, "点数越界");
  const raw = new Uint8Array(HEAD + view.points.length * PROTO.POINT_BYTES);
  raw.set(name, 0);
  FLAG_KEYS.forEach((k, i) => (raw[16 + i] = view[k]));
  raw[20] = view.warn_type;
  raw[21] = view.points.length;
  raw[22] = view.type;
  raw[23] = 0;
  const dv = new DataView(raw.buffer);
  view.points.forEach((p, i) => {
    dv.setFloat64(HEAD + i * 16, p.lat, true);
    dv.setFloat64(HEAD + i * 16 + 8, p.lon, true);
  });
  decodeRecord(raw, crc32(raw));
  return raw;
}

/** 名称的原始 UTF-8 字节串（唯一性按字节比较，规范 §重名）。 */
export function nameKey(raw: Uint8Array): string {
  let end = 16;
  while (end > 0 && raw[end - 1] === 0) end--;
  return Buffer.from(raw.subarray(0, end)).toString("hex");
}

/** Nav 0x61 帧 CRC（附录向量使用，仅用于向量一致性验证）。 */
export function navFrameCrc(payload: Uint8Array, sender: number, kind: number): number {
  const h = new Uint8Array(20);
  h.set([0xaa, 0x44, 0x18, 0x14], 0);
  const dv = new DataView(h.buffer);
  dv.setUint16(4, 0x61, true);
  dv.setUint16(12, payload.length, true);
  h[16] = sender;
  h[17] = kind;
  const all = new Uint8Array(h.length + payload.length);
  all.set(h, 0);
  all.set(payload, h.length);
  return crc32(all);
}

/** Nav 0x61 读回载荷：raw[:22] + 0000 + raw[24:] + raw[24:40]。 */
export function navDetailPayload(raw: Uint8Array): Uint8Array {
  const out = new Uint8Array(raw.length - 2 + 16 + 2);
  out.set(raw.subarray(0, 22), 0);
  out.set([0, 0], 22);
  out.set(raw.subarray(24), 24);
  out.set(raw.subarray(24, 40), raw.length);
  return out;
}
