// 极简日志：所有输出经 redactText，避免凭证入日志。
import { redactText } from "./redact.js";

type Level = "debug" | "info" | "warn" | "error";
const order: Record<Level, number> = { debug: 0, info: 1, warn: 2, error: 3 };

export class Logger {
  constructor(
    private level: Level = "info",
    private secrets: string[] = [],
    private sink: (line: string) => void = (l) => console.log(l),
  ) {}
  setSecrets(s: string[]): void {
    this.secrets = s;
  }
  private emit(l: Level, msg: string): void {
    if (order[l] < order[this.level]) return;
    this.sink(`${new Date().toISOString()} ${l.toUpperCase().padEnd(5)} ${redactText(msg, this.secrets)}`);
  }
  debug(m: string): void { this.emit("debug", m); }
  info(m: string): void { this.emit("info", m); }
  warn(m: string): void { this.emit("warn", m); }
  error(m: string, e?: unknown): void {
    this.emit("error", e instanceof Error ? `${m}: ${e.message}` : m);
  }
}
