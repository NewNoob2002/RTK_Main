// 一致性测试报告：JSON（机器可读）+ 文本（人读）。
export type Status = "pass" | "fail" | "skip";

export interface CaseResult {
  id: string;
  title: string;
  /** 规范出处，如 "S0 §3.2" */
  ref: string;
  status: Status;
  detail: string;
  durationMs: number;
}

export interface Report {
  tool: "fence-conformance";
  spec: "S0 v1.0";
  mode: "device" | "server";
  target: Record<string, unknown>;
  startedAt: string;
  durationMs: number;
  summary: { total: number; passed: number; fail: number; skip: number };
  results: CaseResult[];
}

export function buildReport(mode: Report["mode"], target: Record<string, unknown>, startedAt: number, results: CaseResult[]): Report {
  const count = (s: Status): number => results.filter((r) => r.status === s).length;
  return {
    tool: "fence-conformance",
    spec: "S0 v1.0",
    mode,
    target,
    startedAt: new Date(startedAt).toISOString(),
    durationMs: Date.now() - startedAt,
    summary: { total: results.length, passed: count("pass"), fail: count("fail"), skip: count("skip") },
    results,
  };
}

const MARK: Record<Status, string> = { pass: "PASS", fail: "FAIL", skip: "SKIP" };

export function toText(r: Report): string {
  const lines: string[] = [];
  lines.push(`MQTT v1 一致性测试报告（S0 / CA3 / v1.1） — 模式：${r.mode === "device" ? "测设备 (test-device)" : "测服务器 (test-server)"}`);
  lines.push(`开始：${r.startedAt}  耗时：${(r.durationMs / 1000).toFixed(1)} s`);
  lines.push(`目标：${JSON.stringify(r.target)}`);
  lines.push("-".repeat(78));
  for (const c of r.results) {
    lines.push(`[${MARK[c.status]}] ${c.id.padEnd(22)} ${c.title}  (${c.ref}, ${c.durationMs} ms)`);
    if (c.detail && (c.status !== "pass" || c.detail.length < 120)) for (const l of c.detail.split("\n")) lines.push(`        ${l}`);
  }
  lines.push("-".repeat(78));
  lines.push(`合计 ${r.summary.total}：通过 ${r.summary.passed}，失败 ${r.summary.fail}，跳过 ${r.summary.skip}  →  ${r.summary.fail === 0 ? "一致" : "不一致"}`);
  return lines.join("\n") + "\n";
}
