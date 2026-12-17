#!/usr/bin/env python3
"""内联 HTML、CSS、JS 和 logo，校验入口标签并生成不超过 96 KiB 的 gzip。

F3a（ADR-0026 §7）：ui 目录若带 npm `build:ui` 用 zopfli 预压缩的 index.html.gz，
先把它解压后与本脚本打包出的规范 HTML 逐字节比较，一致才直接采用；不一致（手改 ui/ 或
忘记重跑 build:ui）则告警并回退到标准库 gzip -9，绝不静默打包过期页面。仅用 Python 标准库。
"""

import argparse
import base64
import gzip
import pathlib
import re
import sys
import zlib

MAX_GZIP_BYTES = 96 * 1024
MAX_LOGIN_GZIP_BYTES = 8192
PRECOMPRESSED_NAME = "index.html.gz"


def pack_ui(ui_dir: pathlib.Path) -> bytes:
    """读取资源并返回 UTF-8 HTML，CSS 和 JS 的入口标签各须恰好出现一次。"""
    logo = ui_dir / "logo.png"
    if not logo.is_file():
        raise ValueError(f"missing logo.png in UI directory: {ui_dir}")
    html = (ui_dir / "index.html").read_text(encoding="utf-8")
    css = (ui_dir / "app.css").read_text(encoding="utf-8").strip()
    js = (ui_dir / "app.js").read_text(encoding="utf-8").strip()
    logo_b64 = base64.b64encode(logo.read_bytes()).decode("ascii")

    html, css_count = re.subn(
        r'<link\s+rel="stylesheet"\s+href="app\.css"\s*/?>',
        lambda _m: f"<style>\n{css}\n</style>",
        html,
    )
    if css_count != 1:
        raise ValueError(f"index.html must contain exactly one app.css link (found {css_count})")
    html, js_count = re.subn(
        r'<script\s+src="app\.js"\s*></script>',
        lambda _m: f"<script>\n{js}\n</script>",
        html,
    )
    if js_count != 1:
        raise ValueError(f"index.html must contain exactly one app.js script (found {js_count})")
    html = html.replace('src="logo.png"', f'src="data:image/png;base64,{logo_b64}"', 1)
    return html.encode("utf-8")


def choose_gzip(raw: bytes, ui_dir: pathlib.Path, use_precompressed: bool) -> tuple[bytes, str]:
    """返回 (gzip 字节, 来源说明)；预压缩件校验不过时告警并回退标准库 gzip -9。"""
    fallback = gzip.compress(raw, compresslevel=9, mtime=0)
    pre_path = ui_dir / PRECOMPRESSED_NAME
    if not use_precompressed:
        return fallback, "source=stdlib (precompressed ignored)"
    if not pre_path.is_file():
        return fallback, "source=stdlib (no precompressed)"
    try:
        pre_gz = pre_path.read_bytes()
    except OSError as exc:
        print(f"WARNING: cannot read {pre_path}: {exc}; falling back to stdlib gzip -9", file=sys.stderr)
        return fallback, "source=stdlib (fallback)"
    try:
        # gzip.decompress 对损坏或截断数据抛 OSError/EOFError/zlib.error。
        inflated = gzip.decompress(pre_gz)
    except (OSError, EOFError, zlib.error) as exc:
        print(
            f"WARNING: {pre_path} is not a valid gzip stream ({exc}); "
            "falling back to stdlib gzip -9. Re-run `npm run build:ui` in main/web/app.",
            file=sys.stderr,
        )
        return fallback, "source=stdlib (fallback)"
    if inflated != raw:
        print(
            f"WARNING: {pre_path} does not match the packed HTML "
            f"(precompressed {len(inflated)} B vs packed {len(raw)} B); stale ui/ files? "
            "Falling back to stdlib gzip -9. Re-run `npm run build:ui` in main/web/app.",
            file=sys.stderr,
        )
        return fallback, "source=stdlib (fallback)"
    if len(pre_gz) > MAX_GZIP_BYTES:
        print(
            f"WARNING: {pre_path} is {len(pre_gz)} B (> {MAX_GZIP_BYTES} B); "
            "falling back to stdlib gzip -9.",
            file=sys.stderr,
        )
        return fallback, "source=stdlib (fallback)"
    return pre_gz, "source=precompressed"


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Pack and gzip web UI.")
    parser.add_argument(
        "--ui-dir",
        type=pathlib.Path,
        default=repo_root / "main" / "web" / "ui",
        help="Path to web UI source directory",
    )
    parser.add_argument("--login", action="store_true", help="Pack the independent login page (8 KiB cap)")
    parser.add_argument(
        "--out",
        type=pathlib.Path,
        default=None,
        help="Output .html.gz path",
    )
    parser.add_argument(
        "--out-html",
        type=pathlib.Path,
        default=None,
        help="Optional output path for unpacked inlined HTML",
    )
    parser.add_argument(
        "--no-precompressed",
        action="store_true",
        help=f"Ignore {PRECOMPRESSED_NAME} in --ui-dir (used by build-post.mjs to obtain the canonical HTML)",
    )
    parser.add_argument(
        "--no-size-check",
        action="store_true",
        help="Skip the 96 KiB cap on the stdlib fallback; only valid with --no-precompressed "
        "(build-post.mjs uses it to obtain the canonical HTML, the shipped zopfli gzip is capped separately)",
    )
    args = parser.parse_args()
    if args.login and (args.no_size_check or args.no_precompressed):
        parser.error("--login always uses stdlib gzip and enforces the 8 KiB cap")
    if args.no_size_check and not args.no_precompressed:
        parser.error("--no-size-check requires --no-precompressed")

    filename = "login.html.gz" if args.login else PRECOMPRESSED_NAME
    output = args.out or repo_root / "builds" / "w4-pack" / filename
    limit = MAX_LOGIN_GZIP_BYTES if args.login else MAX_GZIP_BYTES
    try:
        if args.login:
            raw = (args.ui_dir / "login.html").read_bytes()
            gz, source = gzip.compress(raw, compresslevel=9, mtime=0), "source=stdlib"
        else:
            raw = pack_ui(args.ui_dir)
            gz, source = choose_gzip(raw, args.ui_dir, not args.no_precompressed)
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    print(f"raw={len(raw)} B, gzip={len(gz)} B / {limit} B ({len(gz) * 100.0 / limit:.1f}%), {source}")
    if len(gz) > limit and not args.no_size_check:
        print(f"ERROR: gzip size {len(gz)} exceeds {limit} B", file=sys.stderr)
        return 1

    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(gz)
    if args.out_html is not None:
        args.out_html.parent.mkdir(parents=True, exist_ok=True)
        args.out_html.write_bytes(raw)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
