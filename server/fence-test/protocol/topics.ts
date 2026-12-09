// MQTT 主题与 QoS（S0 v1.0 §2）。
// SN：非空单一主题段，不含 / + # NUL（§2.1），另限 64 字符
export const SN_RE = /^[^/+#\u0000]{1,64}$/;

export const topics = {
  req: (sn: string) => `p2/${sn}/req`,
  resp: (sn: string) => `p2/${sn}/resp`,
  evt: (sn: string) => `p2/${sn}/evt`,
  online: (sn: string) => `p2/${sn}/online`,
  telemetry: (sn: string) => `p2/${sn}/telemetry`,
  legacyTelemetry: "v1/devices/me/telemetry",
  legacyWarning: (sn: string) => `v1/devices/${sn}`,
} as const;

/** 平台订阅集：所有设备的 resp/evt/online 与兼容遥测。 */
export const SERVER_SUBS: Array<{ topic: string; qos: 0 | 1 }> = [
  { topic: "p2/+/resp", qos: 1 },
  { topic: "p2/+/evt", qos: 1 },
  { topic: "p2/+/online", qos: 1 },
  { topic: "p2/+/telemetry", qos: 0 },
  { topic: topics.legacyTelemetry, qos: 0 },
];

export type TopicKind = "req" | "resp" | "evt" | "online" | "telemetry";
export function parseP2Topic(t: string): { sn: string; kind: TopicKind } | null {
  const m = /^p2\/([^/]+)\/(req|resp|evt|online|telemetry)$/.exec(t);
  return m && SN_RE.test(m[1]) ? { sn: m[1], kind: m[2] as TopicKind } : null;
}
