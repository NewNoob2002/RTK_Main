#!/usr/bin/env python3
# 固件单函数栈帧与静态调用链预算门禁（G7d）：基于 GCC -fstack-usage（.su）与 -fcallgraph-info=su（.ci）。
# 只读扫描 ESP-IDF 构建目录中的自研组件产物（排除 third_party），不修改代码或构建输出。
"""校验自研代码单函数栈帧与静态调用链深度是否满足预算（G7d）。

用法：
    python3 -I tools/ci/check_stack_budget.py --build builds/ci-idf \
        [--max-frame 512] [--allowlist tools/ci/stack_allowlist.txt] \
        [--max-chain 3072] [--no-check-unused] [--strict-roots]
退出码：0 PASS；1 超出预算或存在非静态栈帧；2 输入缺失或格式错误。
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

SU_LOC_RE = re.compile(r"^(.*?):(\d+)(?::(\d+))?:(.*)$")
CI_NODE_RE = re.compile(r'node:\s*\{\s*title:\s*"([^"]+)"\s+label:\s*"([^"]+)"')
CI_EDGE_RE = re.compile(r'edge:\s*\{\s*sourcename:\s*"([^"]+)"\s+targetname:\s*"([^"]+)"')
CI_SU_RE = re.compile(r"(\d+)\s+bytes\s+\(([^)]+)\)")

DEFAULT_ROOT_BUDGETS: tuple[tuple[str, int], ...] = (
    ("app::OledModule::taskEntry", 2688),
    ("app::DebugModule::taskEntry", 1600),
    ("loadCaTask", 2560),
    ("app::ca::{anonymous}::worker", 2560),
    ("app::mqtt::{anonymous}::worker", 2560),
    ("spp_server_worker", 1536),
)


@dataclass(frozen=True)
class FrameEntry:
    rel_path: str
    func: str
    size: int
    kind: str
    su_file: str


@dataclass
class AllowRule:
    rel_path: str
    patterns: tuple[str, ...]
    max_bytes: int
    reason: str
    line_no: int
    hits: int = 0

    def matches(self, frame: FrameEntry) -> bool:
        if frame.rel_path != self.rel_path:
            return False
        return any(pat in frame.func for pat in self.patterns)


@dataclass(frozen=True)
class CallNode:
    title: str
    func: str
    size: int
    kind: str
    ci_file: str


def discover_own_dirs(build_dir: Path, repo_root: Path) -> list[Path]:
    """返回 <build>/esp-idf 下对应自研 main 与 components/* 的目录（排除 third_party）。"""
    esp_idf = build_dir / "esp-idf"
    if not esp_idf.is_dir():
        return []
    comp_root = repo_root / "components"
    own: list[Path] = []
    for child in sorted(esp_idf.iterdir()):
        if not child.is_dir() or child.name == "third_party":
            continue
        if child.name == "main" or (comp_root / child.name).is_dir():
            own.append(child)
    return own


def normalize_source_path(raw_path: str, repo_root: Path, su_rel: str) -> str:
    """将 .su 中的源路径归一化为相对仓库根的 POSIX 路径；外部头回退到 .su 相对路径。"""
    try:
        resolved = Path(raw_path).resolve()
        rel = resolved.relative_to(repo_root.resolve())
        return rel.as_posix()
    except ValueError:
        pass
    # 也兼容容器内挂载路径后缀匹配（如 /__w/.../RTK_main/main/...）。
    posix = raw_path.replace("\\", "/")
    for marker in ("/main/", "/components/"):
        idx = posix.rfind(marker)
        if idx != -1:
            return posix[idx + 1 :]
    return su_rel


def parse_su_files(
    own_dirs: list[Path], build_esp_idf: Path, repo_root: Path
) -> tuple[list[FrameEntry], int]:
    """解析自研目录下所有 .su 文件（跳过 third_party），返回 (条目列表, .su 文件数)。"""
    frames: list[FrameEntry] = []
    su_count = 0
    for directory in own_dirs:
        for su_path in sorted(directory.rglob("*.su")):
            if "third_party" in su_path.parts:
                continue
            su_count += 1
            su_rel = su_path.relative_to(build_esp_idf).as_posix()
            for raw_line in su_path.read_text(encoding="utf-8", errors="replace").splitlines():
                line = raw_line.strip()
                if not line:
                    continue
                parts = line.split("\t")
                if len(parts) < 3:
                    continue
                loc, size_str, kind = parts[0], parts[1].strip(), parts[2].strip()
                try:
                    size = int(size_str)
                except ValueError:
                    continue
                m = SU_LOC_RE.match(loc)
                if m:
                    rel_path = normalize_source_path(m.group(1), repo_root, su_rel)
                    func = m.group(4).strip()
                else:
                    rel_path = su_rel
                    func = loc
                frames.append(
                    FrameEntry(
                        rel_path=rel_path,
                        func=func,
                        size=size,
                        kind=kind,
                        su_file=su_rel,
                    )
                )
    return frames, su_count


def load_allowlist(path: Path) -> list[AllowRule]:
    """解析栈帧白名单：`<rel_path> <pattern[|alt...]> <max_bytes> [# reason]`。"""
    rules: list[AllowRule] = []
    for idx, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        code, _, comment = raw.partition("#")
        code = code.strip()
        if not code:
            continue
        tokens = code.split()
        if len(tokens) != 3:
            raise ValueError(f"{path}:{idx}: 格式错误，需 3 列（path pattern max_bytes），实际为: {code!r}")
        rel_path, pat_expr, cap_str = tokens
        try:
            max_bytes = int(cap_str)
        except ValueError as exc:
            raise ValueError(f"{path}:{idx}: 非法字节上限 {cap_str!r}") from exc
        patterns = tuple(p for p in pat_expr.split("|") if p)
        if not patterns or max_bytes <= 0:
            raise ValueError(f"{path}:{idx}: 无效规则（pattern 为空或上限 <= 0）")
        rules.append(
            AllowRule(
                rel_path=rel_path,
                patterns=patterns,
                max_bytes=max_bytes,
                reason=comment.strip(),
                line_no=idx,
            )
        )
    return rules


def check_frames(
    frames: list[FrameEntry],
    max_frame: int,
    rules: list[AllowRule],
    check_unused: bool,
) -> list[str]:
    """检查非静态栈帧、单函数上限、白名单上限与过期白名单，返回违规列表。"""
    failures: list[str] = []
    for frame in frames:
        if frame.kind != "static":
            failures.append(
                f"禁止非静态栈帧（{frame.kind}, {frame.size} B）：{frame.rel_path} :: {frame.func}"
            )
            continue
        matched = [r for r in rules if r.matches(frame)]
        if frame.size <= max_frame:
            for r in matched:
                r.hits += 1
            continue
        if not matched:
            failures.append(
                f"单函数栈帧超限（{frame.size} B > {max_frame} B，未在白名单）：{frame.rel_path} :: {frame.func}"
            )
            continue
        for r in matched:
            r.hits += 1
        cap = max(r.max_bytes for r in matched)
        if frame.size > cap:
            failures.append(
                f"白名单函数栈帧膨胀（{frame.size} B > 上限 {cap} B）：{frame.rel_path} :: {frame.func}"
            )
    if check_unused:
        for r in rules:
            if r.hits == 0:
                failures.append(
                    f"白名单存在未命中的过期条目（第 {r.line_no} 行）：{r.rel_path} {'|'.join(r.patterns)} {r.max_bytes}"
                )
    return failures


def parse_ci_graph(
    own_dirs: list[Path], build_esp_idf: Path
) -> tuple[dict[str, CallNode], dict[str, set[str]], int]:
    """解析自研目录下所有 .ci 文件，返回 (节点表, 归一化邻接表, .ci 文件数)。"""
    nodes: dict[str, CallNode] = {}
    raw_edges: dict[str, set[str]] = {}
    ci_count = 0
    for directory in own_dirs:
        for ci_path in sorted(directory.rglob("*.ci")):
            if "third_party" in ci_path.parts:
                continue
            ci_count += 1
            ci_rel = ci_path.relative_to(build_esp_idf).as_posix()
            text = ci_path.read_text(encoding="utf-8", errors="replace")
            for m in CI_NODE_RE.finditer(text):
                title, label = m.group(1), m.group(2)
                lines = label.split("\\n")
                func = lines[0]
                size = 0
                kind = "external"
                for ln in lines[1:]:
                    sm = CI_SU_RE.search(ln)
                    if sm:
                        size = int(sm.group(1))
                        kind = sm.group(2)
                if title not in nodes or (nodes[title].kind == "external" and kind != "external"):
                    nodes[title] = CallNode(
                        title=title, func=func, size=size, kind=kind, ci_file=ci_rel
                    )
            for m in CI_EDGE_RE.finditer(text):
                src, dst = m.group(1), m.group(2)
                if dst != "__indirect_call":
                    raw_edges.setdefault(src, set()).add(dst)

    edges: dict[str, set[str]] = {}
    for src, dsts in raw_edges.items():
        resolved: set[str] = set()
        for dst in dsts:
            if dst in nodes:
                resolved.add(dst)
            elif ":" in dst:
                suffix = dst.rsplit(":", 1)[1]
                if suffix in nodes:
                    resolved.add(suffix)
        edges[src] = resolved
    return nodes, edges, ci_count


def compute_max_chains(
    nodes: dict[str, CallNode], edges: dict[str, set[str]]
) -> tuple[dict[str, tuple[int, list[tuple[str, int]]]], list[str]]:
    """计算每个自研定义节点的最坏静态调用链字节数，检测自研代码递归环。"""
    memo: dict[str, tuple[int, list[tuple[str, int]]]] = {}
    cycles: list[str] = []
    seen_cycles: set[tuple[str, str]] = set()

    def dfs(u: str, on_stack: set[str]) -> tuple[int, list[tuple[str, int]], bool]:
        if u in memo:
            tot, path = memo[u]
            return tot, path, False
        node = nodes.get(u)
        sz = node.size if node is not None else 0
        fn = node.func if node is not None else u
        on_stack.add(u)
        best_sz = 0
        best_path: list[tuple[str, int]] = []
        hit_cycle = False
        for v in sorted(edges.get(u, ())):
            if v in on_stack:
                hit_cycle = True
                if (u, v) not in seen_cycles:
                    seen_cycles.add((u, v))
                    v_fn = nodes[v].func if v in nodes else v
                    cycles.append(f"{fn} -> {v_fn}")
                continue
            csz, cpath, child_cycle = dfs(v, on_stack)
            if child_cycle:
                hit_cycle = True
            if csz > best_sz:
                best_sz = csz
                best_path = cpath
        on_stack.remove(u)
        res = (sz + best_sz, [(fn, sz)] + best_path)
        if not hit_cycle:
            memo[u] = res
        return res[0], res[1], hit_cycle

    chains: dict[str, tuple[int, list[tuple[str, int]]]] = {}
    for title, node in sorted(nodes.items()):
        if node.kind == "external":
            continue
        tot, path, _ = dfs(title, set())
        chains[title] = (tot, path)
    return chains, cycles


def parse_root_budgets(raw_items: list[str]) -> list[tuple[str, int]]:
    """解析 `--root-budget <pattern>=<max_bytes>` 列表。"""
    budgets: list[tuple[str, int]] = []
    for item in raw_items:
        if "=" not in item:
            raise ValueError(f"--root-budget 格式须为 pattern=bytes，实际: {item!r}")
        pat, val_s = item.rsplit("=", 1)
        pat = pat.strip()
        val = int(val_s.strip())
        if not pat or val <= 0:
            raise ValueError(f"--root-budget 无效: {item!r}")
        budgets.append((pat, val))
    return budgets


def check_callgraph(
    nodes: dict[str, CallNode],
    chains: dict[str, tuple[int, list[tuple[str, int]]]],
    cycles: list[str],
    max_chain: int,
    root_budgets: list[tuple[str, int]],
    strict_roots: bool,
    forbid_cycles: bool = False,
) -> tuple[list[str], list[str]]:
    """校验全局最坏调用链、指定任务根调用链与递归环，返回 (摘要行, 违规列表)。"""
    summary: list[str] = []
    failures: list[str] = []

    own_cycles = [c for c in cycles if "std::" not in c and "__gnu_cxx::" not in c]
    if own_cycles:
        summary.append(f"Static callgraph cycles (broken, own code): {len(own_cycles)}")
        for cyc in own_cycles:
            if forbid_cycles:
                failures.append(f"自研代码调用图存在静态递归环：{cyc}")
            else:
                summary.append(f"  cycle: {cyc}")

    ranked = sorted(
        ((tot, nodes[t].func, path) for t, (tot, path) in chains.items()),
        key=lambda x: x[0],
        reverse=True,
    )
    if ranked:
        worst_tot, worst_fn, worst_path = ranked[0]
        chain_preview = " -> ".join(f"{fn.split('(')[0]}({sz})" for fn, sz in worst_path[:6])
        summary.append(
            f"Worst static chain: {worst_tot} B (limit {max_chain} B): {chain_preview}"
        )
        if worst_tot > max_chain:
            failures.append(
                f"最坏静态调用链超限（{worst_tot} B > {max_chain} B）：{worst_fn} :: {chain_preview}"
            )

    for pat, cap in root_budgets:
        matches = [
            (tot, nodes[t].func, path)
            for t, (tot, path) in chains.items()
            if pat in nodes[t].func
        ]
        if not matches:
            if strict_roots:
                failures.append(f"未找到必检任务根入口：{pat}")
            continue
        matches.sort(key=lambda x: x[0], reverse=True)
        tot, fn, path = matches[0]
        summary.append(f"Root {pat}: {tot} B / {cap} B ({fn.split('(')[0]})")
        if tot > cap:
            chain_preview = " -> ".join(f"{pfn.split('(')[0]}({sz})" for pfn, sz in path[:6])
            failures.append(
                f"任务根 {pat} 静态调用链超限（{tot} B > {cap} B）：{chain_preview}"
            )

    return summary, failures


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--build", required=True, help="ESP-IDF 构建目录（含 esp-idf/*/*.su 与 *.ci）")
    ap.add_argument("--repo-root", type=Path, default=ROOT, help="RTK_main 仓库根目录")
    ap.add_argument("--max-frame", type=int, default=512, help="未入白名单的单函数最大栈帧字节数")
    ap.add_argument(
        "--allowlist",
        type=Path,
        default=ROOT / "tools/ci/stack_allowlist.txt",
        help="单函数栈帧白名单文件路径",
    )
    ap.add_argument(
        "--no-check-unused",
        action="store_true",
        help="不将未命中的白名单条目判为失败（适用于裁剪配置构建）",
    )
    ap.add_argument(
        "--max-chain", type=int, default=3072, help="全局最坏静态调用链上限字节数（默认 3072）"
    )
    ap.add_argument(
        "--root-budget",
        action="append",
        default=[],
        help="附加或覆盖任务根调用链预算（格式 pattern=bytes，可重复指定）",
    )
    ap.add_argument(
        "--strict-roots",
        action="store_true",
        help="若任一任务根入口未在 .ci 中出现则判为失败",
    )
    ap.add_argument(
        "--forbid-cycles",
        action="store_true",
        help="若自研代码静态调用图存在递归环则判为失败（默认记录摘要并在遍历时截断）",
    )
    ap.add_argument("--top", type=int, default=5, help="输出前 N 个最大栈帧摘要")
    args = ap.parse_args(argv)

    build_dir = Path(args.build)
    own_dirs = discover_own_dirs(build_dir, args.repo_root)
    if not own_dirs:
        print(f"ERROR: 在 {build_dir / 'esp-idf'} 下未找到自研组件构建目录", file=sys.stderr)
        return 2
    try:
        rules = load_allowlist(args.allowlist) if args.allowlist and args.allowlist.is_file() else []
        root_budgets = (
            parse_root_budgets(args.root_budget)
            if args.root_budget
            else list(DEFAULT_ROOT_BUDGETS)
        )
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    build_esp_idf = build_dir / "esp-idf"
    frames, su_count = parse_su_files(own_dirs, build_esp_idf, args.repo_root)
    if su_count == 0 or not frames:
        print(
            f"ERROR: 在 {build_esp_idf} 下未找到任何自研 .su 文件（请确认已启用 -fstack-usage）",
            file=sys.stderr,
        )
        return 2

    nodes, edges, ci_count = parse_ci_graph(own_dirs, build_esp_idf)
    if ci_count == 0 or not nodes:
        print(
            f"ERROR: 在 {build_esp_idf} 下未找到任何自研 .ci 文件（请确认已启用 -fcallgraph-info=su）",
            file=sys.stderr,
        )
        return 2

    frame_failures = check_frames(
        frames, args.max_frame, rules, check_unused=not args.no_check_unused
    )
    chains, cycles = compute_max_chains(nodes, edges)
    cg_summary, cg_failures = check_callgraph(
        nodes,
        chains,
        cycles,
        args.max_chain,
        root_budgets,
        strict_roots=args.strict_roots,
        forbid_cycles=args.forbid_cycles,
    )

    max_f = max(frames, key=lambda f: f.size)
    over_count = sum(1 for f in frames if f.size > args.max_frame)
    print(
        f"Scanned {su_count} .su ({len(frames)} funcs, {over_count} > {args.max_frame} B, max {max_f.size} B) "
        f"and {ci_count} .ci ({len(chains)} own nodes)"
    )
    for line in cg_summary:
        print(line)
    if args.top > 0:
        print(f"Top {args.top} frames:")
        for f in sorted(frames, key=lambda x: x.size, reverse=True)[: args.top]:
            print(f"  {f.size:5d} B ({f.kind}) {f.rel_path} :: {f.func.split('(')[0]}")

    failures = frame_failures + cg_failures
    if failures:
        for msg in failures:
            print(f"FAIL: {msg}")
        return 1
    print("G7d PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
