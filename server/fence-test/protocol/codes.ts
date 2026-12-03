// 结果码与操作名常量（S0 v1.0 §3、§5）。
export const Code = {
  OK: 0,
  BAD_REQUEST: 1,
  UNSUPPORTED: 2,
  OUT_OF_RANGE: 3,
  CRC_MISMATCH: 4,
  BUSY: 5,
  STORAGE_FAIL: 6,
  NOT_AUTHORIZED: 7,
  TXN_INVALID: 8,
  VERSION_CONFLICT: 9,
  PAYLOAD_TOO_LARGE: 10,
  NOT_FOUND: 32,
  DUPLICATE_NAME: 33,
  REVISION_EXHAUSTED: 34,
  TXN_COUNT_MISMATCH: 35,
} as const;

export type CodeName = keyof typeof Code;

const NAMES = new Map<number, string>(Object.entries(Code).map(([k, v]) => [v, k]));

/** 结果码的名字；未知码返回 `CODE_<n>`（程序只看数字，名字仅供显示）。 */
export function codeName(code: number): string {
  return NAMES.get(code) ?? `CODE_${code}`;
}

/** 已注册的操作名（v1.0 全部修订版为 1）。 */
export const OPS = [
  "dev.caps",
  "dev.status",
  "fence.list",
  "fence.get",
  "fence.put",
  "fence.patch",
  "fence.del",
  "fence.sync.begin",
  "fence.sync.commit",
  "fence.sync.abort",
  "alarm.profile.get",
  "alarm.profile.set",
] as const;
export type OpName = (typeof OPS)[number];

/** 每个操作在 Schema 之外允许返回的错误码（来自 check_spec.py ALLOWED_ERRORS，用于一致性检查）。 */
export const ALLOWED_ERRORS: Record<OpName, readonly number[]> = {
  "dev.caps": [1, 2, 7, 10],
  "dev.status": [1, 2, 7, 10],
  "fence.list": [1, 2, 6, 7, 10],
  "fence.get": [1, 2, 3, 6, 7, 9, 10, 32],
  "fence.put": [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 33, 34, 35],
  "fence.patch": [1, 2, 3, 5, 6, 7, 9, 10, 32, 33, 34],
  "fence.del": [1, 2, 3, 5, 6, 7, 9, 10, 32, 34],
  "fence.sync.begin": [1, 2, 3, 5, 7, 8, 9, 10],
  "fence.sync.commit": [1, 2, 5, 6, 7, 8, 9, 10, 33, 34, 35],
  "fence.sync.abort": [1, 2, 7, 8, 10],
  "alarm.profile.get": [1, 2, 3, 6, 7, 10],
  "alarm.profile.set": [1, 2, 3, 5, 6, 7, 9, 10, 34],
};

/** 协议常量。 */
export const PROTO = {
  /** 应答超时（§3）：10 s 后同 ID 重发 */
  RESP_TIMEOUT_MS: 10_000,
  /** 最多重发 3 次（原发送加重发共 4 次） */
  MAX_RETRIES: 3,
  /** 设备最近终态应答缓存条数 */
  ID_CACHE: 8,
  /** 批量事务 60 s 无进展超时 */
  TXN_IDLE_MS: 60_000,
  /** 离线排队默认 TTL（§6.3） */
  OFFLINE_TTL_MS: 300_000,
  /** 分页信封开销（§6.1） */
  PAGE_OVERHEAD: 152,
  RECORD_HEAD: 24,
  POINT_BYTES: 16,
  MAX_WIRE_POINTS: 255,
  MAX_RECORD_BYTES: 24 + 255 * 16,
  MAX_PAGES: Math.floor((24 + 255 * 16 + 2) / 3),
} as const;
