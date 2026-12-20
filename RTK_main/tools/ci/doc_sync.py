#!/usr/bin/env python3
"""文档同步门禁（G6i）：改了映射表登记的代码路径，就必须在同一改动范围内同步对应文档。

映射表唯一来源是 docs/dev/doc-map.md 的“映射表”一节（代理与本脚本读同一张表）。
判定规则：
- 改动范围 = base 与工作树的差异（含已暂存、未暂存与未跟踪的新文件），路径相对仓库根。
- 某行的任一“代码路径”命中改动文件，而该行“必须同步”列的文档一个都没改，即为违规。
- 豁免：base..HEAD 的提交说明里有一行
  `Doc-Impact: none [<ID>, <ID>] — <理由>`，列出的行 ID 视为已确认“无文档影响”；理由不能为空。
- 自检：每行的代码路径与文档路径都必须至少匹配一个仓库内现有文件，防止映射表过期。
“需复核”列只给人看（评审清单），本脚本不检查。

用法：
  python3 -I tools/ci/doc_sync.py --base <git-rev>         # 门禁
  python3 -I tools/ci/doc_sync.py --self-check             # 只校验映射表本身
退出码：0 PASS；1 违规；2 工具或输入错误。
"""
from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys
from dataclasses import dataclass

MAP_REL = "RTK_main/docs/dev/doc-map.md"
MAP_SECTION = "## 映射表"
TRAILER_RE = re.compile(r"(?m)^Doc-Impact:\s*none\s*\[([^\]]*)\]\s*(?:—|--|-|:)\s*(\S.*)$")
TOKEN_RE = re.compile(r"`([^`]+)`")
ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]*$")


@dataclass(frozen=True)
class Row:
    """映射表一行。"""

    row_id: str
    code: tuple[str, ...]
    docs: tuple[str, ...]


def glob_to_regex(pattern: str) -> re.Pattern[str]:
    """把仓库相对 glob（支持 **、*、?）转换为整串匹配的正则。"""
    out = []
    i = 0
    while i < len(pattern):
        if pattern.startswith("**/", i):
            out.append("(?:.*/)?")
            i += 3
        elif pattern.startswith("**", i):
            out.append(".*")
            i += 2
        elif pattern[i] == "*":
            out.append("[^/]*")
            i += 1
        elif pattern[i] == "?":
            out.append("[^/]")
            i += 1
        else:
            out.append(re.escape(pattern[i]))
            i += 1
    return re.compile("".join(out) + r"\Z")


def matches_any(path: str, patterns: tuple[str, ...]) -> bool:
    """path 是否命中任一 glob。"""
    return any(glob_to_regex(p).match(path) for p in patterns)


def parse_map(text: str) -> list[Row]:
    """解析映射表：表头之后每行 `| ID | 代码路径 | 必须同步 | 需复核 |`，单元格里的路径用反引号包裹。"""
    start = text.find(MAP_SECTION)
    if start < 0:
        raise ValueError(f"映射表缺少章节：{MAP_SECTION}")
    rows: list[Row] = []
    seen: set[str] = set()
    for line in text[start:].splitlines()[1:]:
        if line.startswith("## "):
            break
        if not line.startswith("|"):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) < 3:
            continue
        ids = TOKEN_RE.findall(cells[0])
        if len(ids) != 1 or not ID_RE.match(ids[0]):
            continue  # 表头与分隔行
        row_id = ids[0]
        if row_id in seen:
            raise ValueError(f"映射表 ID 重复：{row_id}")
        seen.add(row_id)
        code = tuple(TOKEN_RE.findall(cells[1]))
        docs = tuple(TOKEN_RE.findall(cells[2]))
        if not code or not docs:
            raise ValueError(f"映射表行 {row_id} 缺少代码路径或必须同步文档")
        rows.append(Row(row_id, code, docs))
    if not rows:
        raise ValueError("映射表为空")
    return rows


def waived_ids(messages: str) -> set[str]:
    """从提交说明中收集 Doc-Impact 豁免的行 ID（理由为空的行不计）。"""
    ids: set[str] = set()
    for m in TRAILER_RE.finditer(messages):
        if not m.group(2).strip():
            continue
        ids.update(t.strip() for t in m.group(1).split(",") if t.strip())
    return ids


def check(rows: list[Row], changed: set[str], waived: set[str]) -> list[str]:
    """返回违规描述列表。"""
    problems = []
    for row in rows:
        hits = sorted(p for p in changed if matches_any(p, row.code))
        if not hits:
            continue
        if any(matches_any(p, row.docs) for p in changed):
            continue
        if row.row_id in waived:
            continue
        problems.append(
            f"[{row.row_id}] 改了 {', '.join(hits[:3])}{' …' if len(hits) > 3 else ''}，"
            f"但未同步任一文档：{', '.join(row.docs)}"
        )
    return problems


def self_check(rows: list[Row], files: set[str]) -> list[str]:
    """映射表里每个路径都必须匹配至少一个现有文件。"""
    problems = []
    for row in rows:
        for pat in row.code + row.docs:
            if not any(glob_to_regex(pat).match(f) for f in files):
                problems.append(f"[{row.row_id}] 路径不匹配任何现有文件：{pat}")
    return problems


def git(top: pathlib.Path, *args: str) -> str:
    """在仓库根运行 git 并返回标准输出。"""
    return subprocess.run(
        ["git", "-C", str(top), *args], check=True, capture_output=True, text=True
    ).stdout


def main() -> int:
    """命令行入口。"""
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--base", help="基线提交（缺省 main 与 HEAD 的 merge-base）")
    ap.add_argument("--self-check", action="store_true", help="只校验映射表")
    args = ap.parse_args()
    try:
        top = pathlib.Path(git(pathlib.Path.cwd(), "rev-parse", "--show-toplevel").strip())
        rows = parse_map((top / MAP_REL).read_text(encoding="utf-8"))
        tracked = set(git(top, "ls-files").splitlines())
        tracked |= set(git(top, "ls-files", "--others", "--exclude-standard").splitlines())
        files = {f for f in tracked if (top / f).exists()}
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        print(f"doc_sync: {exc}", file=sys.stderr)
        return 2
    problems = self_check(rows, files)
    if not args.self_check:
        try:
            base = args.base or git(top, "merge-base", "main", "HEAD").strip()
            changed = set(git(top, "diff", "--name-only", base, "--").splitlines())
            changed |= set(git(top, "ls-files", "--others", "--exclude-standard").splitlines())
            messages = git(top, "log", "--format=%B", f"{base}..HEAD")
        except subprocess.CalledProcessError as exc:
            print(f"doc_sync: git 失败：{exc.stderr.strip()}", file=sys.stderr)
            return 2
        problems += check(rows, changed, waived_ids(messages))
    for p in problems:
        print(f"doc_sync: {p}")
    if problems:
        print(
            f"doc_sync: 同步上述文档；确无文档影响时在提交说明加一行 "
            f"`Doc-Impact: none [<ID>] — <理由>`（映射表见 {MAP_REL}）"
        )
        return 1
    print(f"doc_sync: PASS（{len(rows)} 行映射）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
