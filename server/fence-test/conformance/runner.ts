// 极简用例运行器：顺序执行，单例超时，Skip / 断言失败 / 异常分别归类。
import type { CaseResult } from "./report.js";

export class Skip extends Error {}
export class Fail extends Error {}

export function assert(cond: unknown, msg: string): asserts cond {
  if (!cond) throw new Fail(msg);
}
export function eq<T>(actual: T, expected: T, what: string): void {
  if (!Object.is(actual, expected) && JSON.stringify(actual) !== JSON.stringify(expected)) {
    throw new Fail(`${what}：期望 ${JSON.stringify(expected)}，实际 ${JSON.stringify(actual)}`);
  }
}

export interface CaseDef {
  id: string;
  title: string;
  ref: string;
  /** 仅 --slow 时运行 */
  slow?: boolean;
  /** 会改变被测对象状态 */
  mutates?: boolean;
  run(): Promise<string | void>;
}

export interface RunOptions {
  slow: boolean;
  write: boolean;
  only?: RegExp;
  timeoutMs?: number;
  onResult?: (r: CaseResult) => void;
}

export async function runCases(cases: CaseDef[], opt: RunOptions): Promise<CaseResult[]> {
  const out: CaseResult[] = [];
  for (const c of cases) {
    const t0 = Date.now();
    const finish = (status: CaseResult["status"], detail: string): void => {
      const r: CaseResult = { id: c.id, title: c.title, ref: c.ref, status, detail, durationMs: Date.now() - t0 };
      out.push(r);
      opt.onResult?.(r);
    };
    if (opt.only && !opt.only.test(c.id)) continue;
    if (c.slow && !opt.slow) {
      finish("skip", "慢速用例，加 --slow 运行");
      continue;
    }
    if (c.mutates && !opt.write) {
      finish("skip", "会修改设备状态，加 --write 运行");
      continue;
    }
    let timer: NodeJS.Timeout | undefined;
    try {
      const d = await Promise.race([
        c.run(),
        new Promise<never>((_, rej) => {
          timer = setTimeout(() => rej(new Fail(`用例超时（${opt.timeoutMs ?? 90000} ms）`)), opt.timeoutMs ?? 90000);
        }),
      ]);
      finish("pass", d ?? "");
    } catch (e) {
      if (e instanceof Skip) finish("skip", e.message);
      else if (e instanceof Fail) finish("fail", e.message);
      else finish("fail", `异常：${e instanceof Error ? (e.stack ?? e.message).split("\n").slice(0, 3).join(" | ") : String(e)}`);
    } finally {
      if (timer) clearTimeout(timer);
    }
  }
  return out;
}
