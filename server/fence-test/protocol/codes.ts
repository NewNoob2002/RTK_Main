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
  CA_PARSE_FAIL: 64,
  CA_NOT_CA: 65,
  CA_EXPIRED: 66,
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

/** CA3 扩展操作名（docs/protocol/mqtt/ca3/README.md，修订版为 1）。 */
export const CA3_OPS = ["cfg.ca.get", "cfg.ca.set", "cfg.ca.reset"] as const;
export type Ca3OpName = (typeof CA3_OPS)[number];

export const CA3_TARGETS = ["mqtt", "ntrip", "http"] as const;
export type Ca3Target = (typeof CA3_TARGETS)[number];

export const CA3_REASONS = ["tls", "mqtt", "timeout", "storage", "aborted"] as const;
export type Ca3Reason = (typeof CA3_REASONS)[number];

/** CA3 操作允许返回的错误码（对应 check_spec.py / ca3/README.md）。 */
export const CA3_ALLOWED_ERRORS: Record<Ca3OpName, readonly number[]> = {
  "cfg.ca.get": [1, 2, 6, 7, 10],
  "cfg.ca.set": [1, 2, 3, 4, 5, 6, 7, 8, 10, 32, 64, 65, 66],
  "cfg.ca.reset": [1, 2, 5, 6, 7, 10, 32],
};

export const V11_OPS = ["alarm.profile.list", "alarm.remote"] as const;
export const V11_ALLOWED_ERRORS: Record<(typeof V11_OPS)[number], readonly number[]> = {
  "alarm.profile.list": [1, 2, 6, 7, 10],
  "alarm.remote": [1, 2, 3, 5, 7, 10],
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
  /** CA3 PEM 最大字节数 */
  CA_MAX_PEM_BYTES: 4096,
  /** CA3 固定原文切页大小（尾页为剩余字节） */
  CA_CHUNK_BYTES: 768,
  /** CA3 最大分片页数 */
  CA_MAX_PAGES: 6,
  /** CA3 未完成上传 60 s 空闲作废窗口 */
  CA_IDLE_MS: 60_000,
  /** CA3 MQTT 候选试连 60 s 窗口 */
  CA_TRIAL_MS: 60_000,
} as const;
