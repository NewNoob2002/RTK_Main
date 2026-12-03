// fence.get 分页算术（S0 v1.0 §6.1）。
import { PROTO } from "./codes.js";
import { toBase64 } from "./record.js";

/** 页原始字节容量 = 3 × floor((max_up_bytes − 152) / 4)；非正表示设备无法分页（回 10）。 */
export function pageCapacity(maxUpBytes: number): number {
  return 3 * Math.floor((maxUpBytes - PROTO.PAGE_OVERHEAD) / 4);
}

export function pageCount(recordLen: number, capacity: number): number {
  return Math.ceil(recordLen / capacity);
}

/** 取第 page 页的 base64（越界返回 undefined）。 */
export function sliceRecord(raw: Uint8Array, capacity: number, page: number): string | undefined {
  const start = page * capacity;
  if (page < 0 || start >= raw.length) return undefined;
  return toBase64(raw.subarray(start, Math.min(raw.length, start + capacity)));
}

/** 将已按页序收齐的原始分片拼成完整记录。 */
export function joinPages(parts: Uint8Array[]): Uint8Array {
  const total = parts.reduce((n, p) => n + p.length, 0);
  const out = new Uint8Array(total);
  let off = 0;
  for (const p of parts) {
    out.set(p, off);
    off += p.length;
  }
  return out;
}
