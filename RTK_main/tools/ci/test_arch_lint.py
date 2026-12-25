#!/usr/bin/env python3
# arch_lint.py 单元测试：验证 A1–A16 每条规则对合法代码放行、对违规代码拦截。
# 由 run_gates.sh 或开发者在主机调用，仅在临时目录创建测试样本，不修改仓库文件。
"""Unit tests for tools/ci/arch_lint.py."""

from __future__ import annotations

import pathlib
import tempfile
import unittest

import arch_lint


def _write(root: pathlib.Path, rel: str, content: str) -> None:
    p = root / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(content, encoding="utf-8")


def _make_clean_repo(root: pathlib.Path) -> None:
    _write(
        root,
        "components/app_fw/CMakeLists.txt",
        "idf_component_register(SRCS Foo.cpp INCLUDE_DIRS include)\nrtk_strict_warnings(${COMPONENT_LIB})\n",
    )
    _write(
        root,
        "components/app_fw/include/fw/Foo.hpp",
        "#pragma once\nnamespace fw { int ok(); }\n",
    )
    _write(
        root,
        "components/nvs_store/CMakeLists.txt",
        "idf_component_register(SRCS Bar.c INCLUDE_DIRS include REQUIRES nvs_flash log app_fw)\n"
        "rtk_strict_warnings(${COMPONENT_LIB})\n",
    )
    _write(
        root,
        "components/nvs_store/include/Bar.h",
        '#pragma once\n#ifdef __cplusplus\nextern "C" {\n#endif\nint bar(void);\n#ifdef __cplusplus\n}\n#endif\n',
    )
    _write(
        root,
        "components/nvs_store/Bar.c",
        '#include "Bar.h"\nint bar(void) { return 0; }\n',
    )
    _write(
        root,
        "main/CMakeLists.txt",
        "idf_component_register(SRCS AppMain.cpp)\nrtk_strict_warnings(${COMPONENT_LIB})\n",
    )
    _write(root, "main/AppMain.cpp", "int app_main() { return 0; }\n")
    _write(
        root,
        "tools/ci/run_gates.sh",
        "HOST_DIRS=(test/host test/app_fw test/stream_demux test/bt_reconnect "
        "test/gnss test/n2k test/web_proto test/settings test/cellular)\n",
    )


class ArchLintTests(unittest.TestCase):
    def test_clean_repo_passes(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            self.assertEqual(arch_lint.check_repo(root), [])

    def test_a1_disallowed_requires(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(
                root,
                "components/app_fw/CMakeLists.txt",
                "idf_component_register(SRCS Foo.cpp REQUIRES freertos)\nrtk_strict_warnings(${COMPONENT_LIB})\n",
            )
            rules = {v.rule for v in arch_lint.check_repo(root)}
            self.assertIn("A1", rules)

    def test_a2_pure_includes_idf_header(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(
                root,
                "components/app_fw/src/Bad.cpp",
                '#include "freertos/FreeRTOS.h"\n',
            )
            rules = {v.rule for v in arch_lint.check_repo(root)}
            self.assertIn("A2", rules)

    def test_a3_c_boundary(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "components/nvs_store/Bar.c", '#include "fw/Foo.hpp"\n')
            _write(root, "components/nvs_store/include/Bar.h", "#pragma once\nint bar(void);\n")
            viols = [v for v in arch_lint.check_repo(root) if v.rule == "A3"]
            self.assertEqual(len(viols), 2)

    def test_a4_forbidden_constructs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(
                root,
                "main/BadCpp.cpp",
                "#include <map>\nvolatile int x;\nvoid f() { ESP_ERROR_CHECK(0); (void)esp_restart(); }\n",
            )
            _write(root, "components/nvs_store/BadC.c", "void f(void) { void *p = malloc(4); free(p); }\n")
            viols = [v for v in arch_lint.check_repo(root) if v.rule == "A4"]
            self.assertGreaterEqual(len(viols), 5)

    def test_a5_esp_log_forbidden(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "main/LogBad.cpp", 'void f() { ESP_LOGI("tag", "hi"); }\n')
            rules = {v.rule for v in arch_lint.check_repo(root)}
            self.assertIn("A5", rules)

    def test_a6_header_and_namespace(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "main/BadHdr.hpp", "using namespace std;\nnamespace link { int x; }\n")
            viols = [v for v in arch_lint.check_repo(root) if v.rule == "A6"]
            self.assertEqual(len(viols), 3)

    def test_a7_pascal_case_filename(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "main/bad_name.cpp", "int x = 0;\n")
            rules = {v.rule for v in arch_lint.check_repo(root)}
            self.assertIn("A7", rules)

    def test_a8_strict_warnings_and_pragma(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "main/CMakeLists.txt", "idf_component_register(SRCS AppMain.cpp)\n")
            _write(root, "main/AppMain.cpp", '#pragma GCC diagnostic ignored "-Wall"\n')
            viols = [v for v in arch_lint.check_repo(root) if v.rule == "A8"]
            self.assertEqual(len(viols), 2)

    def test_a9_generated_by_header(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "main/AppMain.cpp", "// Generated-by: test\nint app_main() { return 0; }\n")
            rules = {v.rule for v in arch_lint.check_repo(root)}
            self.assertIn("A9", rules)

    def test_a10_missing_host_test(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "tools/ci/run_gates.sh", "HOST_DIRS=(test/host)\n")
            rules = {v.rule for v in arch_lint.check_repo(root)}
            self.assertIn("A10", rules)

    def test_a11_narrow_cast_comment(self) -> None:
        lines = [
            "void f(uint32_t x) {",
            "    uint16_t a = static_cast<uint16_t>(x);",
            "    // x <= 100，窄化安全",
            "    uint16_t b = static_cast<uint16_t>(x);",
            "    uint8_t c = static_cast<uint8_t>(x); // 范围 0..255",
            "}",
        ]
        viols = arch_lint.check_narrow_cast_lines("main/Foo.cpp", lines, {2, 4, 5})
        self.assertEqual(len(viols), 1)
        self.assertEqual(viols[0].rule, "A11")
        self.assertEqual(viols[0].path, "main/Foo.cpp:2")

    def _rules_with(self, rel: str, content: str) -> set[str]:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, rel, content)
            return {v.rule for v in arch_lint.check_repo(root)}

    def test_a12_dangling_doc_and_section_refs(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(root, "AGENTS.md", "# A\n## 1. 硬件\n## 2. 判断\n")
            _write(root, "docs/adr/ADR-0001.md", "x\n")
            _write(root, "docs/PROGRESS.md",
                   "见 `docs/adr/ADR-0001.md` 与 `AGENTS.md` §1、§2。\n"
                   "取回：`git show abc:RTK_main/docs/tasks/OLD.md`\n")
            self.assertEqual(arch_lint.check_repo(root), [])
            _write(root, "docs/PROGRESS.md", "见 `docs/CODING-STYLE.md` 与 `AGENTS.md` §7。\n")
            msgs = [v.message for v in arch_lint.check_repo(root) if v.rule == "A12"]
            self.assertEqual(len(msgs), 2)

    def test_a13_virtual_outside_hierarchy(self) -> None:
        self.assertIn("A13", self._rules_with("main/Foo.hpp", "#pragma once\nstruct F { virtual void f(); };\n"))
        self.assertIn("A13", self._rules_with(
            "components/link_core/include/core/Transport.hpp",
            "#pragma once\nstruct T { virtual ~T(); };\n"))
        self.assertNotIn("A13", self._rules_with(
            "components/link_core/include/core/Transport.hpp",
            "#pragma once\nstruct T { virtual void send(); protected: ~T() = default; };\n"))

    def test_a14_task_creation(self) -> None:
        self.assertIn("A14", self._rules_with("main/Foo.cpp", "void f() { xTaskCreate(g, \"t\", 1, 0, 1, 0); }\n"))
        self.assertIn("A14", self._rules_with("main/Foo.cpp", "void f() { xTaskCreatePinnedToCore(g, \"t\", 1, 0, 1, 0, 0); }\n"))
        self.assertNotIn("A14", self._rules_with(
            "main/Foo.cpp", "void f() { xTaskCreateStaticPinnedToCore(g, \"t\", 1, 0, 1, s, b, 0); }\n"))

    def test_a15_stdio_output_only_in_cli(self) -> None:
        self.assertIn("A15", self._rules_with("main/Foo.cpp", "void f() { printf(\"x\"); }\n"))
        self.assertNotIn("A15", self._rules_with("main/Foo.cpp", "void f() { snprintf(b, 1, \"x\"); cli::outPrintf(\"x\"); }\n"))
        self.assertNotIn("A15", self._rules_with("components/cli/src/Out.cpp", "void f() { printf(\"x\"); }\n"))

    def test_a16_no_psram_dependency(self) -> None:
        self.assertIn("A16", self._rules_with("main/Foo.cpp", "void *p = heap_caps_malloc(8, MALLOC_CAP_SPIRAM);\n"))
        self.assertNotIn("A16", self._rules_with("main/Foo.cpp", "#if defined(CONFIG_SPIRAM)\nint x;\n#endif\n"))

    def test_a17_poly_leaf_final_and_depth(self) -> None:
        ok = ("class Mid : public Receiver {};\nclass Leaf final : public Mid {};\n"
              "class Other : public Unrelated {};\n")
        self.assertNotIn("A17", self._rules_with("main/Poly.hpp", "#pragma once\n" + ok))
        self.assertIn("A17", self._rules_with("main/Poly.hpp", "#pragma once\nclass Leaf : public core::Transport {};\n"))
        deep = "#pragma once\nclass A : public Sink {};\nclass B : public A {};\nclass C final : public B {};\n"
        self.assertIn("A17", self._rules_with("main/Poly.hpp", deep))

    def test_a18_new_globals_need_constinit(self) -> None:
        lines = ["namespace {", "bool s_flag = false;", "constinit bool s_ok = false;",
                 "static constexpr int s_k = 1;", "    int s_local = 0;", "Foo Bar::s_member{};"]
        viols = arch_lint.check_constinit_lines("main/Foo.cpp", lines, set(range(1, len(lines) + 1)))
        self.assertEqual([v.path for v in viols], ["main/Foo.cpp:2"])
        self.assertEqual(arch_lint.check_constinit_lines("main/Foo.c", lines, {2}), [])

    def test_a20_third_party_registered(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            lib = root / "components" / "third_party" / "foo"
            lib.mkdir(parents=True)
            (lib / "README.md").write_text("- **Upstream**: x\n- **Commit**: `abc`\n- **License**: MIT\n", encoding="utf-8")
            (lib / "LICENSE").write_text("MIT\n", encoding="utf-8")
            self.assertNotIn("A20", {v.rule for v in arch_lint.check_repo(root)})
            (lib / "README.md").write_text("- Upstream: x\n", encoding="utf-8")
            self.assertIn("A20", {v.rule for v in arch_lint.check_repo(root)})
            (lib / "README.md").write_text("- Upstream: x\n- Version: 1.0\n- License: MIT\n", encoding="utf-8")
            self.assertNotIn("A20", {v.rule for v in arch_lint.check_repo(root)})
            (root / "main" / "idf_component.yml").write_text("dependencies: {}\n", encoding="utf-8")
            self.assertIn("A20", {v.rule for v in arch_lint.check_repo(root)})

    def test_a19_build_dirs_only_under_builds(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            for d in ("builds/x", "build"):
                (root / d).mkdir(parents=True)
            self.assertNotIn("A19", {v.rule for v in arch_lint.check_repo(root)})
            (root / "main" / "build-host").mkdir(parents=True)
            self.assertIn("A19", {v.rule for v in arch_lint.check_repo(root)})

    def test_strip_comments_and_strings_handles_urls_and_block_markers(self) -> None:
        src = (
            'const char *u = "http://192.168.10.12/*not-a-comment*/";\n'
            'void f() { ESP_ERROR_CHECK(0); }\n'
            'const char *ok = "ESP_ERROR_CHECK(0)";\n'
        )
        stripped = arch_lint.strip_comments_and_strings(src)
        self.assertIn("ESP_ERROR_CHECK(0)", stripped.splitlines()[1])
        self.assertNotIn("ESP_ERROR_CHECK", stripped.splitlines()[2])

    def test_a1_multi_register_checks_all_branches(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(
                root,
                "components/app_fw/CMakeLists.txt",
                "if(FOO)\n  idf_component_register(SRCS Foo.cpp)\nelse()\n"
                "  idf_component_register(SRCS Foo.cpp REQUIRES freertos)\nendif()\n"
                "rtk_strict_warnings(${COMPONENT_LIB})\n",
            )
            self.assertIn("A1", {v.rule for v in arch_lint.check_repo(root)})

    def test_a4_extra_stl_and_static_cast_esp_discard(self) -> None:
        self.assertIn("A4", self._rules_with("main/BadVec.cpp", "#include <vector>\n"))
        self.assertIn("A4", self._rules_with("main/BadTry.cpp", "void f() { try {} catch (...) {} }\n"))
        self.assertIn("A4", self._rules_with("main/BadCast.cpp", "void f() { static_cast<void>(esp_restart()); }\n"))

    def test_a21_portmux_constinit_only(self) -> None:
        self.assertIn("A21", self._rules_with("main/BadMux.hpp", "#pragma once\nstruct S { portMUX_TYPE m{}; };\n"))
        self.assertIn("A21", self._rules_with("main/BadMuxInit.cpp", "void f(portMUX_TYPE *m) { portMUX_INITIALIZE(m); }\n"))
        self.assertNotIn(
            "A21",
            self._rules_with("main/GoodMux.cpp", "constinit portMUX_TYPE s_m = portMUX_INITIALIZER_UNLOCKED;\n"),
        )

    def test_a22_no_stack_static_sync_object(self) -> None:
        self.assertIn("A22", self._rules_with("main/BadSem.cpp", "void f() {\n    StaticSemaphore_t sem{};\n}\n"))
        self.assertNotIn(
            "A22",
            self._rules_with("main/GoodSem.hpp", "#pragma once\nstruct Box {\n    StaticSemaphore_t sem{};\n};\n"),
        )

    def test_a23_qsslcfg_requires_session_cache_disabled(self) -> None:
        self.assertIn("A23", self._rules_with("main/BadTls.cpp", 'const char *c = "AT+QSSLCFG=\\"seclevel\\",2,1";\n'))
        self.assertNotIn(
            "A23",
            self._rules_with(
                "main/GoodTls.cpp",
                'const char *a = "AT+QSSLCFG=\\"seclevel\\",2,1";\n'
                'const char *b = "AT+QSSLCFG=\\"session_cache\\",2,0";\n',
            ),
        )

    def test_a24_uart_driver_install_guard(self) -> None:
        self.assertIn("A24", self._rules_with("main/BadUart.cpp", "void f() { uart_driver_install(0, 1, 1, 0, 0, 0); }\n"))
        self.assertIn("A24", self._rules_with("main/NoIram.cpp", "void f() { uart_core::installOnCore1(0, 1, 1, 0, 0, 0); }\n"))
        self.assertNotIn(
            "A24",
            self._rules_with(
                "main/GoodUart.cpp",
                "void f() { uart_core::installOnCore1(0, 1, 1, 0, 0, ESP_INTR_FLAG_IRAM); }\n",
            ),
        )

    def test_a25_console_command_sync(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            _make_clean_repo(root)
            _write(
                root,
                "main/app/ConsoleRegistration.hpp",
                '#pragma once\nconstexpr auto commandNames() { return std::array{"foo"sv}; }\n',
            )
            _write(
                root,
                "main/app/ConsoleSetup.cpp",
                'bool registerCommandTables() { return kEnabled("foo"); }\n',
            )
            _write(
                root,
                "main/modules/foo/FooCmds.cpp",
                'constexpr std::array<cli::Cmd, 1U> kFooCmds{{{"foo", "h", "", nullptr, nullptr}}};\n',
            )
            self.assertNotIn("A25", {v.rule for v in arch_lint.check_repo(root)})
            _write(
                root,
                "main/modules/bar/BarCmds.cpp",
                'auto barCmds() { return std::array{cli::Cmd{"bar", "h", "", nullptr, nullptr}}; }\n',
            )
            self.assertIn("A25", {v.rule for v in arch_lint.check_repo(root)})


if __name__ == "__main__":
    unittest.main()
