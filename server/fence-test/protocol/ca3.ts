// CA3 扩展协议工具：SHA-256、固定 768 B 分页切片、本地 X.509 PEM 链预检（对应固件 7 步校验）。
import { createHash, X509Certificate } from "node:crypto";
import { CA3_TARGETS, Code, PROTO, type Ca3Reason, type Ca3Target } from "./codes.js";
import { toBase64 } from "./record.js";

export type CaState = "none" | "valid" | "expired" | "time_unknown";

export interface CaMetadata {
  target: Ca3Target;
  state: CaState;
  sha256?: string;
  size?: number;
  not_after?: string;
  cn?: string;
  pending_sha256?: string | null;
}

export interface CaSetPageArgs {
  target: Ca3Target;
  sha256: string;
  size: number;
  page: number;
  pages: number;
  pem_b64: string;
}

export interface CaSetResult {
  target: Ca3Target;
  sha256: string;
  staged: boolean;
  applied: boolean;
}

export interface CaResetResult {
  target: Ca3Target;
}

export interface CaDevEvent {
  v: 1;
  evt: "dev.ca";
  target: "mqtt";
  sha256: string;
  applied: boolean;
  reason?: Ca3Reason;
}

export interface CaSplitResult {
  raw: Uint8Array;
  sha256: string;
  size: number;
  pages: CaSetPageArgs[];
}

export interface CaInspectResult {
  ok: boolean;
  code: number;
  reason?: string;
  size: number;
  sha256: string;
  pages: number;
  cert_count: number;
  cn?: string;
  not_after?: string;
  not_before?: string;
  expired?: boolean;
  state?: CaState;
}

const BEGIN_CERT = "-----BEGIN CERTIFICATE-----";
const END_CERT = "-----END CERTIFICATE-----";
const MAX_CERTS = 4;

export function isCaTarget(v: unknown): v is Ca3Target {
  return typeof v === "string" && (CA3_TARGETS as readonly string[]).includes(v);
}

export function toPemBytes(pem: Uint8Array | string): Uint8Array {
  return typeof pem === "string" ? new TextEncoder().encode(pem) : pem;
}

export function sha256Hex(raw: Uint8Array): string {
  return createHash("sha256").update(raw).digest("hex");
}

export function caPageCount(size: number): number {
  return Math.ceil(size / PROTO.CA_CHUNK_BYTES);
}

/** 按 CA3 协议固定 768 B 原文切页（尾页为剩余字节，最多 6 页）。 */
export function splitCaPem(pem: Uint8Array | string, target: Ca3Target): CaSplitResult {
  const raw = toPemBytes(pem);
  if (raw.length < 1 || raw.length > PROTO.CA_MAX_PEM_BYTES) {
    throw new RangeError(`PEM 长度 ${raw.length} 超出 1..${PROTO.CA_MAX_PEM_BYTES} B`);
  }
  const sha256 = sha256Hex(raw);
  const pages = caPageCount(raw.length);
  const list: CaSetPageArgs[] = [];
  for (let page = 0; page < pages; page++) {
    const start = page * PROTO.CA_CHUNK_BYTES;
    const end = Math.min(raw.length, start + PROTO.CA_CHUNK_BYTES);
    list.push({
      target,
      sha256,
      size: raw.length,
      page,
      pages,
      pem_b64: toBase64(raw.subarray(start, end)),
    });
  }
  return { raw, sha256, size: raw.length, pages: list };
}

function formatUtcDate(d: Date): string {
  const y = String(d.getUTCFullYear()).padStart(4, "0");
  const m = String(d.getUTCMonth() + 1).padStart(2, "0");
  const day = String(d.getUTCDate()).padStart(2, "0");
  return `${y}-${m}-${day}`;
}

function extractCn(subject: string): string {
  for (const line of subject.split(/\r?\n/)) {
    const trimmed = line.trim();
    if (trimmed.startsWith("CN=")) return trimmed.slice(3).slice(0, 64);
  }
  return "";
}

/** 提取并严格校验 PEM 证书块：仅允许 1–4 个 CERTIFICATE 块，块外不得有非空白字符。 */
function extractPemBlocks(text: string): string[] | null {
  if (text.includes("\u0000")) return null;
  const blocks: string[] = [];
  let pos = 0;
  while (pos < text.length) {
    while (pos < text.length && /\s/.test(text[pos])) pos++;
    if (pos >= text.length) break;
    if (!text.startsWith(BEGIN_CERT, pos)) return null;
    const endIdx = text.indexOf(END_CERT, pos + BEGIN_CERT.length);
    if (endIdx < 0) return null;
    const blockEnd = endIdx + END_CERT.length;
    blocks.push(text.slice(pos, blockEnd));
    pos = blockEnd;
    if (blocks.length > MAX_CERTS) return null;
  }
  return blocks.length > 0 ? blocks : null;
}

/**
 * 本地预检 CA PEM 链（与固件 CA1/CA3 校验语义对齐）：
 * 1) 1..4096 B（OUT_OF_RANGE=3）
 * 2) 仅含 1–4 个 X.509 CERTIFICATE 块且可解析（CA_PARSE_FAIL=64）
 * 3) 每张证书须含 basicConstraints CA:TRUE（CA_NOT_CA=65）
 * 4) 提供 now 时校验每张证书 notBefore <= now <= notAfter（CA_EXPIRED=66）；now=null 时视为 time_unknown。
 */
export function inspectCaPem(pem: Uint8Array | string, now: Date | null = new Date()): CaInspectResult {
  const raw = toPemBytes(pem);
  const sha256 = sha256Hex(raw);
  const size = raw.length;
  const pages = size > 0 ? caPageCount(size) : 0;
  if (size < 1 || size > PROTO.CA_MAX_PEM_BYTES) {
    return { ok: false, code: Code.OUT_OF_RANGE, reason: `PEM 长度须在 1..${PROTO.CA_MAX_PEM_BYTES} B 之间（当前 ${size} B）`, size, sha256, pages, cert_count: 0 };
  }
  const text = new TextDecoder("utf-8", { fatal: false }).decode(raw);
  const blocks = extractPemBlocks(text);
  if (!blocks) {
    return { ok: false, code: Code.CA_PARSE_FAIL, reason: "不是有效的 1–4 张 PEM 证书块", size, sha256, pages, cert_count: 0 };
  }
  const certs: X509Certificate[] = [];
  for (const b of blocks) {
    try {
      certs.push(new X509Certificate(b));
    } catch {
      return { ok: false, code: Code.CA_PARSE_FAIL, reason: "X.509 证书解析失败", size, sha256, pages, cert_count: certs.length };
    }
  }
  for (const c of certs) {
    if (!c.ca) {
      return { ok: false, code: Code.CA_NOT_CA, reason: "证书缺少 basicConstraints CA:TRUE", size, sha256, pages, cert_count: certs.length, cn: extractCn(certs[0].subject) };
    }
  }
  let earliestTo = new Date(certs[0].validTo);
  let latestFrom = new Date(certs[0].validFrom);
  let outOfWindow = false;
  for (const c of certs) {
    const from = new Date(c.validFrom);
    const to = new Date(c.validTo);
    if (to.getTime() < earliestTo.getTime()) earliestTo = to;
    if (from.getTime() > latestFrom.getTime()) latestFrom = from;
    if (now !== null && (now.getTime() < from.getTime() || now.getTime() > to.getTime())) outOfWindow = true;
  }
  const cn = extractCn(certs[0].subject);
  const not_after = formatUtcDate(earliestTo);
  const not_before = formatUtcDate(latestFrom);
  if (now === null) {
    return { ok: true, code: Code.OK, size, sha256, pages, cert_count: certs.length, cn, not_after, not_before, expired: false, state: "time_unknown" };
  }
  if (outOfWindow) {
    return { ok: false, code: Code.CA_EXPIRED, reason: `证书已过期或尚未生效（最早到期 ${not_after}）`, size, sha256, pages, cert_count: certs.length, cn, not_after, not_before, expired: true, state: "expired" };
  }
  return { ok: true, code: Code.OK, size, sha256, pages, cert_count: certs.length, cn, not_after, not_before, expired: false, state: "valid" };
}
