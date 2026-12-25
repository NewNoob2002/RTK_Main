#!/usr/bin/env python3
# 静态架构与编码规则门禁：把 AGENTS.md 与原 CODING-STYLE.md / acceptance.md 中可机械检查的条款转为可执行检查。
# 由 run_gates.sh 或开发者本地调用，只读扫描仓库源码，不联网、不改文件。
"""RTK_main 架构与编码规则机械门禁（把原 CODING-STYLE.md / G6 / G7 中的纯文字约束转为可执行检查）。

检查项：
  A1  组件 CMake REQUIRES / PRIV_REQUIRES 必须符合允许依赖表（防越层依赖）
  A2  纯组件不得包含 IDF / FreeRTOS / 硬件平台头文件（G6）
  A3  C/C++ 语言边界：.c 不得包含 .hpp；C 公共头须带 extern "C" 保护（G6）
  A4  禁用特性：禁用 STL 容器/RTTI/异常/std::function/shared_ptr、C 中 malloc/free/goto、
      ESP_ERROR_CHECK、(void)esp_* 丢弃返回值、未白名单的 volatile（G7）
  A5  日志通道统一：自有固件代码禁止调用 ESP_LOG*（应使用 FW_LOG* / FW_CLOG*）
  A6  头文件与命名空间卫生：自有头须带 #pragma once；头文件禁 using namespace（字面量除外）；
      禁止顶层 namespace alarm/link/sync
  A7  自有 C/C++ 文件名必须为 PascalCase
  A8  严格告警不可绕过：每个自有组件与 main 的 CMakeLists 必须调用 rtk_strict_warnings()、
      不得使用 -Wno-error，源文件不得使用 #pragma GCC/clang diagnostic
  A9  源文件头不得写 Generated-by:（来源记录在 git commit trailer）
  A10 每个纯组件都必须在 tools/ci/run_gates.sh 中登记对应的主机测试目录
  A11 增量检查（--base）：新增/修改行中的窄化 static_cast<uint8_t|uint16_t|int8_t|int16_t> 须在同行或上一行附安全范围注释
  A12 现行文字（各级 AGENTS.md、README、PROGRESS、docs/dev、交接/任务卡、tools、CI）引用的 docs/*.md 路径与 AGENTS.md §N 章节必须存在
  A13 多态只限 Transport / demux::Sink / gnss::Receiver 层次：virtual 只能出现在登记文件中，且禁止虚析构
  A14 任务必须显式绑核：禁止 xTaskCreate / xTaskCreateStatic；动态 xTaskCreatePinnedToCore 只限登记的临时任务
  A15 控制台输出只经 cli：printf/puts/putchar/vprintf 只允许出现在 components/cli
  A16 不得依赖 PSRAM：自有代码禁止 MALLOC_CAP_SPIRAM / EXT_RAM_* 属性（只读 CONFIG_SPIRAM 诊断不算依赖）
  A17 多态层次形状：Transport / Sink / Receiver 的派生链 ≤ 2 层，且没有子类的派生类（即可实例化的叶子）必须 final
  A18 增量检查（--base）：新增/修改行中命名空间作用域的 s_/g_ 全局对象须带 constinit（或 constexpr/const）
  A19 构建目录只放 builds/<名称>/：除仓库根 idf.py 默认的 build/ 外，根、main/、components/*、test/* 下不得出现 build* 目录
  A20 第三方依赖须登记：components/third_party/<库>/ 必须有 README.md 写明 Upstream、Commit/Version、License 且附 LICENSE；
      main/ 与 components/ 下不得出现 idf_component.yml（组件管理器依赖须先授权并改本规则登记）
  A21 自旋锁常量初始化：禁用 portMUX_INITIALIZE() 及未用 portMUX_INITIALIZER_UNLOCKED 初始化的 portMUX_TYPE 定义
  A22 禁止函数局部栈上的 StaticSemaphore_t / StaticQueue_t（防双核 SMP 销毁竞态；改用任务通知或静态/成员存储）
  A23 EC600U TLS 安全配置：含 QSSLCFG="seclevel" 或 "cacert" 的文件必须显式关闭 session_cache（,0）
  A24 UART 安装护栏：main/ 下禁止直接调用 uart_driver_install（须经 UartIsrCore.hpp），且 UART 安装文件须配置 ESP_INTR_FLAG_IRAM
  A25 控制台命令三方对齐：main/ 中全部 cli::Cmd 命令名须与 ConsoleRegistration.hpp 及 ConsoleSetup.cpp 双向一致
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import sys
from dataclasses import dataclass

ROOT = pathlib.Path(__file__).resolve().parents[2]

# 纯组件：不得依赖任何 IDF/FreeRTOS/平台头，必须有主机测试。
PURE_COMPONENTS = frozenset({
    "app_fw",
    "bt_reconnect",
    "cellular",
    "device_proto",
    "gnss",
    "link_core",
    "n2k",
    "settings",
    "stream_demux",
    "web_proto",
})

# 组件允许的 REQUIRES 与 PRIV_REQUIRES（app_fw 为框架基座，可被任何自有组件依赖）。
ALLOWED_COMPONENT_DEPS: dict[str, tuple[frozenset[str], frozenset[str]]] = {
    "app_fw": (frozenset(), frozenset()),
    "bt_reconnect": (frozenset(), frozenset()),
    "cellular": (frozenset(), frozenset()),
    "cli": (
        frozenset({"console", "esp_system", "esp_driver_uart", "app_fw"}),
        frozenset({"log", "freertos", "pthread"}),
    ),
    "device_proto": (frozenset({"stream_demux", "app_fw"}), frozenset()),
    "gnss": (frozenset({"stream_demux", "app_fw"}), frozenset()),
    "link_core": (frozenset({"device_proto", "app_fw"}), frozenset()),
    "n2k": (frozenset({"app_fw", "gnss"}), frozenset({"third_party"})),
    "nvs_store": (frozenset({"nvs_flash", "log", "app_fw"}), frozenset()),
    "rtos": (
        frozenset({"device_proto", "app_fw", "freertos", "esp_timer", "log", "esp_system"}),
        frozenset({"nvs_flash", "heap"}),
    ),
    "settings": (frozenset({"app_fw"}), frozenset()),
    "spp_server": (frozenset({"link_core", "rtos", "app_fw", "bt"}), frozenset()),
    "stream_demux": (frozenset(), frozenset()),
    "web_proto": (frozenset({"app_fw"}), frozenset()),
}

# 纯组件对应的主机测试目录（须出现在 tools/ci/run_gates.sh 的 HOST_DIRS 中）。
PURE_HOST_TEST_MAP: dict[str, str] = {
    "app_fw": "test/app_fw",
    "bt_reconnect": "test/bt_reconnect",
    "cellular": "test/cellular",
    "device_proto": "test/host",
    "gnss": "test/gnss",
    "link_core": "test/host",
    "n2k": "test/n2k",
    "settings": "test/settings",
    "stream_demux": "test/stream_demux",
    "web_proto": "test/web_proto",
}

# 允许使用 volatile 的精确文件白名单（仅 RTC_NOINIT / MMIO，不可用于任务同步）。
VOLATILE_ALLOWLIST = frozenset({
    "main/app/BootConfig.cpp",  # 启动保底 RTC_NOINIT 双字记录。
    "main/app/RadioMode.hpp",
    "main/app/RadioMode.cpp",
    "main/modules/power/PowerModule.cpp",  # 电量估算跨软件复位 RTC_NOINIT 双字记录。
    "main/support/RtcNoinitRecord.hpp",  # 统一 RTC_NOINIT 魔数与校验读写原语。
})

# 允许在 #else (!ESP_PLATFORM) 主机分支包含 <mutex> 的精确文件白名单。
HOST_MUTEX_ALLOWLIST = frozenset({
    "components/cli/src/Out.cpp",
})

# 允许出现 virtual 的文件（ADR 指定的三个扩展点层次）。
VIRTUAL_ALLOWLIST = frozenset({
    "components/link_core/include/core/Transport.hpp",
    "components/stream_demux/include/demux/Demux.hpp",
    "components/gnss/include/gnss/Receiver.hpp",
})
VIRTUAL_ALLOWED_DIRS = ("components/gnss/include/gnss/drivers/",)

# 允许动态创建（xTaskCreatePinnedToCore）的临时任务所在文件：任务完成后自删除，栈与 TCB 由 Idle 回收。
DYNAMIC_TASK_ALLOWLIST = frozenset({
    "main/app/BootFlow.cpp",
    "main/modules/ca/CaPhone.cpp",
    "main/modules/ca/CaMqtt.cpp",
    "main/modules/system/UartIsrCore.hpp",
})

# A12 扫描的现行文字（相对 RTK_main；"../" 开头为仓库根）。ADR 与 reports 是历史记录，不扫描。
LIVE_TEXT_GLOBS = (
    "AGENTS.md",
    "docs/PROGRESS.md",
    "docs/handoff/**/*.md",
    "docs/requirements/*.md",
    "docs/tasks/*.md",
    "tools/**/*.py",
    "tools/**/*.sh",
    "tools/**/*.txt",
    "tools/**/*.md",
    "../README.md",
    "../.github/workflows/*.yml",
    "docs/dev/*.md",
    "../AGENTS.md",
    "../ExternalSpeak/AGENTS.md",
    "../server/fence-test/AGENTS.md",
)

CMAKE_KEYWORDS = frozenset({
    "SRCS",
    "SRC_DIRS",
    "EXCLUDE_SRCS",
    "INCLUDE_DIRS",
    "PRIV_INCLUDE_DIRS",
    "LDFRAGMENTS",
    "REQUIRES",
    "PRIV_REQUIRES",
    "REQUIRED_IDF_TARGETS",
    "EMBED_FILES",
    "EMBED_TXTFILES",
    "KCONFIG",
    "KCONFIG_PROJBUILD",
    "WHOLE_ARCHIVE",
})

PURE_FORBIDDEN_INC_RE = re.compile(
    r'#\s*include\s*["<](?:esp_|freertos/|sdkconfig|nvs|driver/|soc/|hal/)'
)
CPP_FORBIDDEN_INC_RE = re.compile(
    r'#\s*include\s*<(map|list|deque|unordered_map|unordered_set|vector|string|set|queue|stack'
    r'|sstream|fstream|memory|iostream|thread|mutex|future|condition_variable)>'
)
CPP_FORBIDDEN_TOK_RE = re.compile(
    r'\b(?:std::function|std::shared_ptr|std::make_shared|std::unique_ptr'
    r'|dynamic_cast|typeid|try|catch|throw|goto)\b'
)
C_FORBIDDEN_TOK_RE = re.compile(r'\b(?:malloc|calloc|realloc|free)\s*\(|\bgoto\b')
ESP_LOG_RE = re.compile(r'\bESP_LOG[EWIDV]\s*\(')
ESP_ERROR_CHECK_RE = re.compile(r'\bESP_ERROR_CHECK\s*\(')
VOID_ESP_DISCARD_RE = re.compile(r'(?:\(\s*void\s*\)|static_cast\s*<\s*void\s*>)\s*\(?\s*esp_')
PORTMUX_INIT_RE = re.compile(r'\bportMUX_INITIALIZE\s*\(')
PORTMUX_DECL_RE = re.compile(
    r'(?m)(?:^|[;{])\s*(?:(?:static|inline|mutable|constinit)\s+)*portMUX_TYPE\s+([A-Za-z_]\w*)\b([^;\n]*);'
)
STACK_SYNC_OBJ_RE = re.compile(r'\b(?:StaticSemaphore_t|StaticQueue_t)\s+[A-Za-z_]\w*\b')
QSSLCFG_SEC_RE = re.compile(r'QSSLCFG\s*=\s*\\"(?:seclevel|cacert)\\"')
QSSLCFG_NO_CACHE_RE = re.compile(r'QSSLCFG\s*=\s*\\"session_cache\\"\s*,\s*\d+\s*,\s*0')
UART_DRIVER_INSTALL_RE = re.compile(r'\buart_driver_install\s*\(')
UART_CORE_INSTALL_RE = re.compile(r'\binstallOnCore1\s*\(')
USING_NS_RE = re.compile(r'\busing\s+namespace\s+([A-Za-z0-9_:]+)\s*;')
FORBIDDEN_TOP_NS_RE = re.compile(r'(?m)^\s*namespace\s+(alarm|link|sync)\s*\{')
PASCAL_FILENAME_RE = re.compile(r'^[A-Z][A-Za-z0-9]*\.(?:c|cpp|h|hpp)$')
PRAGMA_DIAG_RE = re.compile(r'#\s*pragma\s+(?:GCC|clang)\s+diagnostic')
VOLATILE_RE = re.compile(r'\bvolatile\b')
VIRTUAL_RE = re.compile(r'\bvirtual\b')
VIRTUAL_DTOR_RE = re.compile(r'\bvirtual\s+~')
UNPINNED_TASK_RE = re.compile(r'\bxTaskCreate(?:Static)?\s*\(')
DYNAMIC_PINNED_TASK_RE = re.compile(r'\bxTaskCreatePinnedToCore\s*\(')
STDIO_OUT_RE = re.compile(r'(?<![\w.>:])(?:std::)?(?:printf|puts|putchar|vprintf)\s*\(')
SPIRAM_RE = re.compile(r'\b(?:MALLOC_CAP_SPIRAM|EXT_RAM_BSS_ATTR|EXT_RAM_NOINIT_ATTR)\b')
AGENTS_SECTION_REF_RE = re.compile(r'AGENTS\.md`?\s*((?:§\d+[、，,和与 ]*)+)')
SECTION_NUM_RE = re.compile(r'§(\d+)')
DOC_REF_RE = re.compile(r'(?<![\w/.-])((?:RTK_main/)?docs/[\w./-]+?\.md)\b')
# A17：多态层次根（ADR 指定的三个扩展点），按类名末段匹配。
POLY_ROOTS = frozenset({"Transport", "Sink", "Receiver"})
POLY_MAX_DEPTH = 2
CLASS_BASE_RE = re.compile(
    r'\b(?:class|struct)\s+(\w+)\s*(final\s*)?:\s*(?:public|protected|private)?\s*(?:virtual\s+)?([\w:]+)')
# A18：行首（命名空间作用域，项目格式化后命名空间内不缩进）的 s_/g_ 全局变量定义。
GLOBAL_DECL_RE = re.compile(
    r'^(?:static\s+|inline\s+)*(?!(?:constinit|constexpr|const|extern|thread_local|return|using|typedef)\b)'
    r'[A-Za-z_][\w:]*(?:<[^;()]*>)?\s*[*&]?\s+[sg]_\w+\s*(?:\[[^\]]*\]\s*)?(?:\{|=|;)')
NARROW_CAST_RE = re.compile(r'\bstatic_cast<\s*(?:u?int8_t|u?int16_t)\s*>')


def check_narrow_cast_lines(rel: str, lines: list[str], target_line_nos: set[int]) -> list[Violation]:
    """A11: 检查指定行号（1-based）中的窄化 static_cast 是否在同行或上一行带有注释说明。"""
    viols: list[Violation] = []
    for ln in sorted(target_line_nos):
        if ln < 1 or ln > len(lines):
            continue
        cur = lines[ln - 1]
        code_part = re.sub(r"//.*", "", cur)
        if not NARROW_CAST_RE.search(code_part):
            continue
        has_inline_cmt = ("//" in cur) or ("/*" in cur)
        prev = lines[ln - 2] if ln >= 2 else ""
        has_prev_cmt = ("//" in prev) or ("*/" in prev) or ("/*" in prev)
        if not (has_inline_cmt or has_prev_cmt):
            viols.append(
                Violation("A11", f"{rel}:{ln}", "窄化 static_cast 缺少同行或上一行安全范围注释")
            )
    return viols


def check_doc_refs(root: pathlib.Path) -> list[Violation]:
    """A12: 现行文字中引用的 docs/*.md 路径必须存在（防止删文档后留下失效指针）。"""
    viols: list[Violation] = []
    agents = root / "AGENTS.md"
    sections: set[str] = set()
    if agents.is_file():
        sections = set(re.findall(r'(?m)^##\s+(\d+)\.', agents.read_text(encoding="utf-8")))
    files: set[pathlib.Path] = set()
    for pattern in LIVE_TEXT_GLOBS:
        files.update(p for p in root.glob(pattern) if p.is_file())
    for fp in sorted(files):
        # 单元测试的夹具故意包含失效引用。
        if fp.name.startswith("test_"):
            continue
        try:
            text = fp.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue
        rel = os.path.relpath(fp, root)
        for ln, line in enumerate(text.splitlines(), 1):
            for m_sec in AGENTS_SECTION_REF_RE.finditer(line):
                for num in SECTION_NUM_RE.findall(m_sec.group(1)):
                    if num not in sections:
                        viols.append(Violation("A12", f"{rel}:{ln}", f"引用的 AGENTS.md §{num} 不存在"))
            for m in DOC_REF_RE.finditer(line):
                ref = m.group(1)
                if ref.startswith("RTK_main/"):
                    ref = ref[len("RTK_main/") :]
                # 通配占位符与 git log/show 取回历史文件的命令不算现行引用。
                prefix = line[: m.start()]
                if "<" in ref or "*" in ref or "git log" in prefix or "git show" in prefix:
                    continue
                if not (root / ref).is_file():
                    viols.append(Violation("A12", f"{rel}:{ln}", f"引用的文档不存在：{m.group(1)}"))
    return viols


def git_changed_lines(root: pathlib.Path, base: str) -> dict[str, set[int]]:
    """收集相对 base 提交在 main/ 与 components/ 下新增或修改的 C++ 行号（1-based），含未跟踪新文件。"""
    proc = subprocess.run(
        ["git", "diff", "--unified=0", base, "--", "main", "components"],
        cwd=root,
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"git diff {base} 失败：{proc.stderr.strip() or proc.returncode}")
    changed: dict[str, set[int]] = {}
    cur_file: str | None = None
    for line in proc.stdout.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:]
            if rel.startswith("RTK_main/"):
                rel = rel[len("RTK_main/") :]
            cur_file = rel if rel.endswith((".cpp", ".hpp")) else None
        elif cur_file and line.startswith("@@ "):
            m = re.search(r"\+(\d+)(?:,(\d+))?", line)
            if m:
                start = int(m.group(1))
                count = int(m.group(2)) if m.group(2) is not None else 1
                if count > 0:
                    changed.setdefault(cur_file, set()).update(range(start, start + count))
    untracked = subprocess.run(
        ["git", "ls-files", "--others", "--exclude-standard", "--", "main", "components"],
        cwd=root,
        capture_output=True,
        text=True,
        check=False,
    )
    if untracked.returncode == 0:
        for rel in untracked.stdout.splitlines():
            if rel.startswith("RTK_main/"):
                rel = rel[len("RTK_main/") :]
            if rel.endswith((".cpp", ".hpp")) and "third_party/" not in rel:
                fp = root / rel
                if fp.is_file():
                    line_count = len(fp.read_text(encoding="utf-8", errors="replace").splitlines())
                    if line_count > 0:
                        changed.setdefault(rel, set()).update(range(1, line_count + 1))
    return changed


@dataclass(frozen=True)
class Violation:
    rule: str
    path: str
    message: str


def _strip_cpp(text: str, *, blank_strings: bool) -> str:
    """词法移除 C/C++ 注释（保留行号），正确跳过普通字符串、原始字符串与字符字面量。"""
    out: list[str] = []
    i = 0
    n = len(text)
    line_start = True
    in_include_line = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if line_start and ch not in (" ", "\t", "\r", "\n"):
            in_include_line = text[i : i + 16].lstrip().startswith("#") and bool(
                re.match(r"#\s*include\b", text[i : i + 24])
            )
            line_start = False
        if ch == "\n":
            out.append("\n")
            line_start = True
            in_include_line = False
            i += 1
        elif ch == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        elif ch == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif ch == "R" and nxt == '"' and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            # C++ 原始字符串字面量 R"delim(...)delim"
            lp = text.find("(", i + 2)
            delim = text[i + 2 : lp] if lp != -1 else ""
            if lp != -1 and "\n" not in delim and len(delim) <= 16:
                end_tok = f"){delim}\""
                end_pos = text.find(end_tok, lp + 1)
                if end_pos != -1:
                    seg = text[i : end_pos + len(end_tok)]
                    if blank_strings and not in_include_line:
                        out.append('""' + "\n" * seg.count("\n"))
                    else:
                        out.append(seg)
                    i = end_pos + len(end_tok)
                    continue
            out.append(ch)
            i += 1
        elif ch == '"' or (ch == "'" and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_"))):
            q = ch
            start = i
            i += 1
            while i < n and text[i] != q:
                if text[i] == "\\" and i + 1 < n:
                    i += 2
                    continue
                if text[i] == "\n":
                    break
                i += 1
            if i < n and text[i] == q:
                i += 1
            seg = text[start:i]
            if blank_strings and not in_include_line:
                out.append(q + q + "\n" * seg.count("\n"))
            else:
                out.append(seg)
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def strip_comments(text: str) -> str:
    """移除 C/C++ 注释但保留字符串内容（用于 #include / AT 命令串 / 命令名提取）。"""
    return _strip_cpp(text, blank_strings=False)


def strip_comments_and_strings(text: str) -> str:
    """移除 C/C++ 注释并置空非 #include 字符串内容（保留行号），避免字面量截断代码或误触发规则。"""
    return _strip_cpp(text, blank_strings=True)


def parse_cmake_requires(cmake_text: str) -> tuple[set[str], set[str]]:
    """解析全部 idf_component_register 中的 REQUIRES 与 PRIV_REQUIRES（覆盖条件分支中的多处注册）。"""
    no_cmt = re.sub(r"#.*", "", cmake_text)
    reqs: set[str] = set()
    priv: set[str] = set()
    for m in re.finditer(r"idf_component_register\s*\((.*?)\)", no_cmt, re.S):
        mode: str | None = None
        for tok in m.group(1).split():
            if tok in CMAKE_KEYWORDS:
                mode = tok
            elif mode == "REQUIRES":
                reqs.add(tok)
            elif mode == "PRIV_REQUIRES":
                priv.add(tok)
    return reqs, priv


def iter_own_sources(root: pathlib.Path) -> list[tuple[pathlib.Path, str]]:
    """列举 main/ 与 components/ 下的自有 C/C++ 源与头文件（排除 third_party 与 web 产物）。"""
    result: list[tuple[pathlib.Path, str]] = []
    for base_name in ("main", "components"):
        base = root / base_name
        if not base.is_dir():
            continue
        for p in sorted(base.rglob("*")):
            if not p.is_file() or p.suffix not in {".c", ".cpp", ".h", ".hpp"}:
                continue
            rel = p.relative_to(root).as_posix()
            if "third_party/" in rel or "/web/app/" in rel or "/web/ui/" in rel:
                continue
            result.append((p, rel))
    return result


def check_repo(root: pathlib.Path) -> list[Violation]:
    """对给定仓库根目录执行 A1–A10、A12–A17、A19–A20 架构与编码规则检查（A11/A18 为 --base 增量检查）。"""
    violations: list[Violation] = []

    # A1 & A8 (CMake): 检查所有自有组件与 main 的依赖边界和严格告警
    comp_root = root / "components"
    if comp_root.is_dir():
        for comp_dir in sorted(comp_root.iterdir()):
            if not comp_dir.is_dir() or comp_dir.name == "third_party":
                continue
            cm = comp_dir / "CMakeLists.txt"
            if not cm.is_file():
                continue
            rel = cm.relative_to(root).as_posix()
            txt = cm.read_text(encoding="utf-8")
            no_cmt = re.sub(r"#.*", "", txt)
            comp = comp_dir.name
            if comp not in ALLOWED_COMPONENT_DEPS:
                violations.append(
                    Violation("A1", rel, f"未在 arch_lint.py 登记依赖白名单的自有组件：{comp}")
                )
            else:
                reqs, priv = parse_cmake_requires(txt)
                allow_req, allow_priv = ALLOWED_COMPONENT_DEPS[comp]
                extra_req = sorted(reqs - allow_req)
                extra_priv = sorted(priv - allow_priv)
                if extra_req:
                    violations.append(
                        Violation("A1", rel, f"REQUIRES 超出允许依赖表：{extra_req}")
                    )
                if extra_priv:
                    violations.append(
                        Violation("A1", rel, f"PRIV_REQUIRES 超出允许依赖表：{extra_priv}")
                    )
            if "rtk_strict_warnings(" not in no_cmt:
                violations.append(Violation("A8", rel, "缺少 rtk_strict_warnings() 调用"))
            if "-Wno-error" in no_cmt:
                violations.append(Violation("A8", rel, "禁止使用 -Wno-error 绕过告警"))

    main_cm = root / "main" / "CMakeLists.txt"
    if main_cm.is_file():
        rel = main_cm.relative_to(root).as_posix()
        no_cmt = re.sub(r"#.*", "", main_cm.read_text(encoding="utf-8"))
        if "rtk_strict_warnings(" not in no_cmt:
            violations.append(Violation("A8", rel, "缺少 rtk_strict_warnings() 调用"))
        if "-Wno-error" in no_cmt:
            violations.append(Violation("A8", rel, "禁止使用 -Wno-error 绕过告警"))

    # A2–A9, A13–A16, A21–A24: 逐文件扫描自有源码
    for p, rel in iter_own_sources(root):
        raw = p.read_text(encoding="utf-8", errors="replace")
        code = strip_comments_and_strings(raw)
        code_with_str = strip_comments(raw)
        parts = rel.split("/")

        # A7: PascalCase 文件名
        if not PASCAL_FILENAME_RE.match(p.name):
            violations.append(Violation("A7", rel, f"自有 C/C++ 文件名必须为 PascalCase：{p.name}"))

        # A6: #pragma once
        if p.suffix in {".h", ".hpp"} and "#pragma once" not in raw:
            violations.append(Violation("A6", rel, "头文件缺少 #pragma once"))

        # A9: 禁止文件头写 Generated-by:
        if "Generated-by:" in raw:
            violations.append(Violation("A9", rel, "源文件不得包含 Generated-by:（应写在 git trailer）"))

        # A8: 禁止 #pragma GCC/clang diagnostic
        if PRAGMA_DIAG_RE.search(raw):
            violations.append(Violation("A8", rel, "禁止使用 #pragma GCC/clang diagnostic 屏蔽告警"))

        # A5: 禁止 ESP_LOG*
        if ESP_LOG_RE.search(code):
            violations.append(Violation("A5", rel, "自有固件代码禁止调用 ESP_LOG*（请用 FW_LOG* / FW_CLOG*）"))

        # A4: 通用禁用项
        if ESP_ERROR_CHECK_RE.search(code):
            violations.append(Violation("A4", rel, "禁止使用 ESP_ERROR_CHECK（可恢复错误须显式处理）"))
        if VOID_ESP_DISCARD_RE.search(code):
            violations.append(Violation("A4", rel, "禁止用 (void) 丢弃 esp_err_t 返回值"))
        if rel not in VOLATILE_ALLOWLIST and VOLATILE_RE.search(code):
            violations.append(Violation("A4", rel, "禁止未登记白名单的 volatile（不得用于同步）"))

        # A13: 多态只限登记层次，且禁止虚析构
        if VIRTUAL_RE.search(code):
            if rel not in VIRTUAL_ALLOWLIST and not rel.startswith(VIRTUAL_ALLOWED_DIRS):
                violations.append(Violation("A13", rel, "virtual 只允许用于 Transport/Sink/Receiver 层次"))
            if VIRTUAL_DTOR_RE.search(code):
                violations.append(Violation("A13", rel, "禁止虚析构（非叶子类用 protected 非虚析构）"))

        # A14: 任务显式绑核；动态创建只限登记的临时任务
        if UNPINNED_TASK_RE.search(code):
            violations.append(Violation("A14", rel, "任务须用 xTaskCreateStaticPinnedToCore 显式绑核"))
        if rel not in DYNAMIC_TASK_ALLOWLIST and DYNAMIC_PINNED_TASK_RE.search(code):
            violations.append(Violation("A14", rel, "动态创建任务未登记 DYNAMIC_TASK_ALLOWLIST（常驻任务须静态创建）"))

        # A15: 控制台输出只经 cli
        if parts[:2] != ["components", "cli"] and STDIO_OUT_RE.search(code):
            violations.append(Violation("A15", rel, "直接 printf/puts 输出：请用 cli::outPrintf 或 FW_LOG*"))

        # A16: 不得依赖 PSRAM
        m_sp = SPIRAM_RE.search(code)
        if m_sp:
            violations.append(Violation("A16", rel, f"不得依赖 PSRAM：{m_sp.group(0)}"))

        # A21: 自旋锁必须使用 portMUX_INITIALIZER_UNLOCKED 常量初始化
        if PORTMUX_INIT_RE.search(code):
            violations.append(
                Violation("A21", rel, "禁止运行期 portMUX_INITIALIZE()（请改用常量 portMUX_INITIALIZER_UNLOCKED）")
            )
        for m_mux in PORTMUX_DECL_RE.finditer(code):
            init_part = m_mux.group(2)
            if "portMUX_INITIALIZER_UNLOCKED" not in init_part:
                violations.append(
                    Violation("A21", rel, f"portMUX_TYPE {m_mux.group(1)} 须用 portMUX_INITIALIZER_UNLOCKED 初始化")
                )

        # A22: 禁止函数局部栈上的 StaticSemaphore_t / StaticQueue_t
        violations.extend(check_stack_sync_objects(rel, code))

        # A23: EC600U TLS 配置含 seclevel/cacert 时必须关闭 session_cache
        if QSSLCFG_SEC_RE.search(code_with_str) and not QSSLCFG_NO_CACHE_RE.search(code_with_str):
            violations.append(
                Violation("A23", rel, '含 QSSLCFG="seclevel"/"cacert" 必须显式配置 QSSLCFG="session_cache",<ctx>,0')
            )

        # A24: UART 安装必须经 UartIsrCore.hpp（main/）且配置 ESP_INTR_FLAG_IRAM
        if parts[0] == "main" and rel != "main/modules/system/UartIsrCore.hpp":
            if UART_DRIVER_INSTALL_RE.search(code):
                violations.append(
                    Violation("A24", rel, "main/ 禁止直接调用 uart_driver_install（须经 UartIsrCore::installOnCore1）")
                )
        if rel != "main/modules/system/UartIsrCore.hpp" and (
            UART_DRIVER_INSTALL_RE.search(code) or UART_CORE_INSTALL_RE.search(code)
        ):
            if "ESP_INTR_FLAG_IRAM" not in code:
                violations.append(
                    Violation("A24", rel, "UART 驱动安装文件须在 CONFIG_UART_ISR_IN_IRAM 下显式传 ESP_INTR_FLAG_IRAM")
                )

        # A2: 纯组件隔离
        if parts[0] == "components" and parts[1] in PURE_COMPONENTS:
            m_inc = PURE_FORBIDDEN_INC_RE.search(code)
            if m_inc:
                violations.append(Violation("A2", rel, f"纯组件禁止包含平台头：{m_inc.group(0)}"))

        # A3 & A4 (C)
        if p.suffix == ".c":
            if re.search(r'#\s*include\s*["<][^>"]+\.hpp[">]', code):
                violations.append(Violation("A3", rel, "C 源文件不得包含 .hpp 头文件"))
            m_c = C_FORBIDDEN_TOK_RE.search(code)
            if m_c:
                violations.append(Violation("A4", rel, f"C 文件禁止使用动态内存或 goto：{m_c.group(0)}"))

        if p.suffix == ".h" and parts[0] == "components" and "include" in parts:
            if 'extern "C"' not in raw:
                violations.append(Violation("A3", rel, 'C 公共头文件缺少 extern "C" 保护'))

        # A4 & A6 (C++)
        if p.suffix in {".cpp", ".hpp"}:
            for m_inc in CPP_FORBIDDEN_INC_RE.finditer(code):
                hdr = m_inc.group(1)
                if hdr == "mutex" and rel in HOST_MUTEX_ALLOWLIST:
                    continue
                violations.append(Violation("A4", rel, f"禁止包含重量级/分配 STL 头：<{hdr}>"))
            m_tok = CPP_FORBIDDEN_TOK_RE.search(code)
            if m_tok:
                violations.append(Violation("A4", rel, f"禁止使用的 C++ 特性：{m_tok.group(0)}"))
            if p.suffix == ".hpp":
                for m_un in USING_NS_RE.finditer(code):
                    ns = m_un.group(1)
                    if not ns.endswith("literals"):
                        violations.append(Violation("A6", rel, f"头文件禁止 using namespace {ns}"))
            m_ns = FORBIDDEN_TOP_NS_RE.search(code)
            if m_ns:
                violations.append(
                    Violation("A6", rel, f"禁止引入顶层命名空间 {m_ns.group(1)}（与 POSIX 冲突）")
                )

    # A10: 纯组件必须登记在 run_gates.sh 的 HOST_DIRS 中
    gates = root / "tools" / "ci" / "run_gates.sh"
    if gates.is_file():
        gates_txt = gates.read_text(encoding="utf-8")
        for comp in sorted(PURE_COMPONENTS):
            expected_dir = PURE_HOST_TEST_MAP.get(comp)
            if not expected_dir or expected_dir not in gates_txt:
                violations.append(
                    Violation("A10", "tools/ci/run_gates.sh", f"纯组件 {comp} 缺少主机测试登记：{expected_dir}")
                )

    violations.extend(check_doc_refs(root))
    violations.extend(check_poly_hierarchy(root))
    violations.extend(check_build_dirs(root))
    violations.extend(check_third_party(root))
    violations.extend(check_console_commands(root))
    return violations


def check_stack_sync_objects(rel: str, code: str) -> list[Violation]:
    """A22: 检测函数体内部的局部 StaticSemaphore_t / StaticQueue_t（允许类/结构体成员与文件级静态）。"""
    viols: list[Violation] = []
    if "StaticSemaphore_t" not in code and "StaticQueue_t" not in code:
        return viols
    lines = code.splitlines()
    # 逐行追踪花括号栈，标记每层块是 "class"、"namespace" 还是 "func"。
    scope_stack: list[str] = []
    for ln, line in enumerate(lines, 1):
        if STACK_SYNC_OBJ_RE.search(line) and "func" in scope_stack:
            stripped = line.strip()
            if not re.match(r"^(?:static|constinit|extern)\b", stripped):
                viols.append(
                    Violation(
                        "A22",
                        f"{rel}:{ln}",
                        "禁止函数局部栈上的 StaticSemaphore_t/StaticQueue_t（请用任务通知或静态存储）",
                    )
                )
        for idx, ch in enumerate(line):
            if ch == "{":
                prefix = " ".join(lines[max(0, ln - 3) : ln - 1] + [line[:idx]]).split(";")[-1]
                if re.search(r"\b(?:class|struct|union)\b", prefix) and "(" not in prefix.split("{")[-1]:
                    scope_stack.append("class")
                elif re.search(r"\bnamespace\b", prefix) and "(" not in prefix:
                    scope_stack.append("namespace")
                elif "func" in scope_stack or ")" in prefix:
                    scope_stack.append("func")
                else:
                    scope_stack.append("other")
            elif ch == "}" and scope_stack:
                scope_stack.pop()
    return viols


def _extract_braced_block(text: str, open_idx: int) -> str | None:
    """从 open_idx 处的 '{' 起提取配对的完整花括号块内容（不含外层花括号）。"""
    depth = 0
    for i in range(open_idx, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[open_idx + 1 : i]
    return None


def _extract_cli_cmd_names(code_with_str: str) -> set[str]:
    """从单个源码文件中提取全部 cli::Cmd 顶层命令名。"""
    names: set[str] = set()
    for m in re.finditer(r'\bcli::Cmd\s*\{\s*"([^"]+)"', code_with_str):
        names.add(m.group(1))
    for m in re.finditer(r'\barray\s*<\s*cli::Cmd\b[^>]*>\s+\w+\s*\{\s*\{', code_with_str):
        inner = _extract_braced_block(code_with_str, m.end() - 1)
        if not inner:
            continue
        i = 0
        while i < len(inner):
            if inner[i] == "{":
                entry = _extract_braced_block(inner, i)
                if entry is not None:
                    m_name = re.match(r'\s*(?:\.name\s*=\s*)?"([^"]+)"', entry)
                    if m_name:
                        names.add(m_name.group(1))
                    i += len(entry) + 2
                    continue
            i += 1
    return names


def check_console_commands(root: pathlib.Path) -> list[Violation]:
    """A25: 校验 main/ 下全部 cli::Cmd 命令名与 ConsoleRegistration.hpp、ConsoleSetup.cpp 双向一致。"""
    reg_file = root / "main" / "app" / "ConsoleRegistration.hpp"
    setup_file = root / "main" / "app" / "ConsoleSetup.cpp"
    if not reg_file.is_file() or not setup_file.is_file():
        return []

    defined: set[str] = set()
    for p, rel in iter_own_sources(root):
        if not rel.startswith("main/") or "/_template/" in rel or p.suffix != ".cpp":
            continue
        defined.update(_extract_cli_cmd_names(strip_comments(p.read_text(encoding="utf-8", errors="replace"))))

    reg_code = strip_comments(reg_file.read_text(encoding="utf-8", errors="replace"))
    m_fn = re.search(r"\bcommandNames\s*\([^)]*\)[^{]*\{", reg_code)
    registered: set[str] = set()
    if m_fn:
        body = _extract_braced_block(reg_code, m_fn.end() - 1) or ""
        registered = set(re.findall(r'"([a-z0-9_-]+)"sv', body))

    setup_code = strip_comments(setup_file.read_text(encoding="utf-8", errors="replace"))
    m_setup = re.search(r"\bregisterCommandTables\s*\([^)]*\)[^{]*\{", setup_code)
    wired: set[str] = set()
    if m_setup:
        body = _extract_braced_block(setup_code, m_setup.end() - 1) or ""
        wired = set(re.findall(r'\bkEnabled\s*\(\s*"([^"]+)"\s*\)', body))

    viols: list[Violation] = []
    for name in sorted(defined - registered):
        viols.append(
            Violation("A25", "main/app/ConsoleRegistration.hpp", f"已定义命令未登记在 commandNames()：{name}")
        )
    for name in sorted(registered - defined):
        viols.append(
            Violation("A25", "main/app/ConsoleRegistration.hpp", f"commandNames() 登记的命令无 cli::Cmd 定义：{name}")
        )
    for name in sorted(registered - wired):
        viols.append(
            Violation("A25", "main/app/ConsoleSetup.cpp", f"commandNames() 命令未接入 registerCommandTables()：{name}")
        )
    for name in sorted(wired - registered):
        viols.append(
            Violation("A25", "main/app/ConsoleSetup.cpp", f"registerCommandTables() 引用未登记命令：{name}")
        )
    return viols


def check_constinit_lines(rel: str, lines: list[str], target_line_nos: set[int]) -> list[Violation]:
    """A18: 指定行号中新增的命名空间作用域 s_/g_ 全局对象须带 constinit，保证常量初始化、无静态初始化顺序问题。"""
    viols: list[Violation] = []
    if not rel.endswith((".cpp", ".hpp")):
        return viols
    for ln in sorted(target_line_nos):
        if 1 <= ln <= len(lines) and GLOBAL_DECL_RE.match(re.sub(r"//.*", "", lines[ln - 1])):
            viols.append(Violation("A18", f"{rel}:{ln}", "命名空间作用域全局对象须声明为 constinit（或 constexpr/const）"))
    return viols


def check_poly_hierarchy(root: pathlib.Path) -> list[Violation]:
    """A17: 收集自有代码中的单继承声明，检查多态层次深度与叶子 final。"""
    decls: list[tuple[str, bool, str, str]] = []
    for p, rel in iter_own_sources(root):
        if p.suffix not in {".cpp", ".hpp"}:
            continue
        code = strip_comments_and_strings(p.read_text(encoding="utf-8", errors="replace"))
        for m in CLASS_BASE_RE.finditer(code):
            decls.append((m.group(1), bool(m.group(2)), m.group(3).split("::")[-1], rel))
    base_of = {name: base for name, _, base, _ in decls}
    has_child = {base for _, _, base, _ in decls}

    def depth(name: str) -> int | None:
        d, cur, seen = 0, name, set()
        while cur not in POLY_ROOTS:
            if cur in seen or cur not in base_of:
                return None
            seen.add(cur)
            cur, d = base_of[cur], d + 1
        return d

    viols: list[Violation] = []
    for name, is_final, _, rel in decls:
        d = depth(name)
        if d is None:
            continue
        if d > POLY_MAX_DEPTH:
            viols.append(Violation("A17", rel, f"{name} 距多态根 {d} 层，超过 {POLY_MAX_DEPTH} 层"))
        if not is_final and name not in has_child:
            viols.append(Violation("A17", rel, f"{name} 是可实例化的叶子类，须声明 final"))
    return viols


def check_build_dirs(root: pathlib.Path) -> list[Violation]:
    """A19: 构建产物只允许放 builds/<名称>/（与 .gitignore 约定一致，仓库根 idf.py 默认 build/ 例外）。"""
    parents = [root, root / "main"] + sorted(d for g in ("components/*", "test/*") for d in root.glob(g) if d.is_dir())
    viols: list[Violation] = []
    for parent in parents:
        if not parent.is_dir():
            continue
        for d in sorted(parent.iterdir()):
            if d.is_dir() and d.name.startswith("build") and not (parent == root and d.name in {"builds", "build"}):
                viols.append(Violation("A19", d.relative_to(root).as_posix(), "构建目录须放 builds/<名称>/"))
    return viols


# 已授权的组件管理器清单（相对 RTK_main 的路径）；新增须经用户授权后登记在此。
IDF_COMPONENT_ALLOWLIST: frozenset[str] = frozenset()
THIRD_PARTY_FIELDS = (("Upstream",), ("Commit", "Version"), ("License",))


def check_third_party(root: pathlib.Path) -> list[Violation]:
    """A20: 第三方库必须登记来源、版本与许可证；未授权的 idf_component.yml 依赖一律拒绝。"""
    viols: list[Violation] = []
    tp = root / "components" / "third_party"
    if tp.is_dir():
        for lib in sorted(d for d in tp.iterdir() if d.is_dir()):
            rel = lib.relative_to(root).as_posix()
            readme = lib / "README.md"
            if not readme.is_file():
                viols.append(Violation("A20", rel, "缺少 README.md（来源/版本/许可证）"))
            else:
                text = readme.read_text(encoding="utf-8", errors="replace")
                for alts in THIRD_PARTY_FIELDS:
                    if not any(re.search(rf"(?im)^\W*{a}\W", text) for a in alts):
                        viols.append(Violation("A20", f"{rel}/README.md", f"缺少字段：{'/'.join(alts)}"))
            if not any((lib / n).is_file() for n in ("LICENSE", "LICENSE.txt", "LICENSE.md", "COPYING")):
                viols.append(Violation("A20", rel, "缺少 LICENSE 文件"))
    for base in (root / "main", root / "components"):
        if base.is_dir():
            for f in sorted(base.rglob("idf_component.yml")):
                rel = f.relative_to(root).as_posix()
                if rel not in IDF_COMPONENT_ALLOWLIST:
                    viols.append(Violation("A20", rel, "组件管理器依赖未授权登记（IDF_COMPONENT_ALLOWLIST）"))
    return viols


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", type=pathlib.Path, default=ROOT, help="RTK_main 根目录")
    ap.add_argument("--base", default=None, help="可选 git 基线提交：启用 A11/A18 增量检查")
    args = ap.parse_args(argv)
    root = args.root.resolve()
    violations = check_repo(root)
    if args.base:
        try:
            changed = git_changed_lines(root, args.base)
        except RuntimeError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 2
        for rel, line_nos in sorted(changed.items()):
            fp = root / rel
            if fp.is_file():
                lines = fp.read_text(encoding="utf-8", errors="replace").splitlines()
                violations.extend(check_narrow_cast_lines(rel, lines, line_nos))
                violations.extend(check_constinit_lines(rel, lines, line_nos))
    if violations:
        for v in violations:
            print(f"FAIL [{v.rule}] {v.path}: {v.message}")
        print(f"arch_lint: {len(violations)} violation(s)")
        return 1
    suffix = "A1-A25" if args.base else "A1-A10,A12-A17,A19-A25"
    print(f"arch_lint PASS ({suffix})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
