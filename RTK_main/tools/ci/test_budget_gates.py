#!/usr/bin/env python3
"""G3d（体积预算）与 G7d（栈帧与静态调用链预算）门禁单元测试。"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

CI_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(CI_DIR))

import check_size_budget as size_gate
import check_stack_budget as stack_gate


class SizeBudgetTests(unittest.TestCase):
    def test_parse_app_slot_bytes_picks_smallest_app_slot(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            part = Path(tmp) / "partitions.csv"
            part.write_text(
                "# Name, Type, SubType, Offset, Size, Flags\n"
                "nvs, data, nvs, 0x9000, 0x5000,\n"
                "ota_0, app, ota_0, 0x10000, 0x1E0000,\n"
                "ota_1, app, ota_1, 0x1F0000, 1920K,\n"
                "factory, app, factory, , 2M,\n",
                encoding="utf-8",
            )
            self.assertEqual(size_gate.parse_app_slot_bytes(part), 1920 * 1024)

    def test_parse_app_slot_bytes_missing_raises(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            part = Path(tmp) / "partitions.csv"
            part.write_text("nvs, data, nvs, 0x9000, 0x5000,\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                size_gate.parse_app_slot_bytes(part)

    def test_check_budgets_pass_and_redlines(self) -> None:
        regions = {
            "IRAM": {"total": 131072, "used": 112000, "free": 19072},
            "DRAM": {"total": 124580, "used": 104000, "free": 20580},
        }
        summary, failures = size_gate.check_budgets(
            bin_bytes=1_750_000,
            slot_bytes=1_966_080,
            regions=regions,
            min_flash_free=131072,
            min_iram_free=8192,
            min_dram_free=12288,
        )
        self.assertEqual(failures, [])
        self.assertEqual(len(summary), 3)

        _, failures = size_gate.check_budgets(
            bin_bytes=1_900_000,
            slot_bytes=1_966_080,
            regions={
                "IRAM": {"total": 131072, "used": 125000, "free": 6072},
                "DRAM": {"total": 124580, "used": 115000, "free": 9580},
            },
            min_flash_free=131072,
            min_iram_free=8192,
            min_dram_free=12288,
        )
        self.assertEqual(len(failures), 3)
        self.assertTrue(any("Flash" in f for f in failures))
        self.assertTrue(any("IRAM" in f for f in failures))
        self.assertTrue(any("DRAM" in f for f in failures))

    def test_check_budgets_missing_region_fails(self) -> None:
        _, failures = size_gate.check_budgets(
            bin_bytes=1_000_000,
            slot_bytes=1_966_080,
            regions={"IRAM": {"total": 131072, "used": 100000, "free": 31072}},
            min_flash_free=131072,
            min_iram_free=8192,
            min_dram_free=12288,
        )
        self.assertEqual(len(failures), 1)
        self.assertIn("DRAM", failures[0])

    def test_check_symbol_placement_bss_passes(self) -> None:
        placement = size_gate.SymbolPlacement(
            name=size_gate.APP_CONTEXT_SYMBOL,
            section=".dram0.bss",
            size=30096,
        )
        summary, failure = size_gate.check_symbol_placement(placement)
        self.assertIsNone(failure)
        self.assertIn(".dram0.bss", summary)
        self.assertIn("30,096", summary)

    def test_check_symbol_placement_data_fails_with_nonzero_offsets(self) -> None:
        raw = bytearray(16)
        raw[2] = 0xFF
        raw[7] = 0x01
        samples, total = size_gate.sample_nonzero_bytes(raw, limit=8)
        self.assertEqual(samples, ((2, 0xFF), (7, 0x01)))
        self.assertEqual(total, 2)

        placement = size_gate.SymbolPlacement(
            name=size_gate.APP_CONTEXT_SYMBOL,
            section=".dram0.data",
            size=30096,
            nonzero_bytes=((22388, 0xFF), (22630, 0x01)),
            total_nonzero=2,
        )
        summary, failure = size_gate.check_symbol_placement(placement)
        self.assertIsNotNone(failure)
        assert failure is not None
        self.assertIn(".dram0.data", summary)
        self.assertIn(".dram0.data", failure)
        self.assertIn("30,096", failure)
        self.assertIn("+22388=0xFF", failure)
        self.assertIn("+22630=0x01", failure)

        # 非零字节超过采样上限时，输出应携带总计数提示。
        dense = bytes(range(1, 13))
        dense_samples, dense_total = size_gate.sample_nonzero_bytes(dense, limit=4)
        self.assertEqual(len(dense_samples), 4)
        self.assertEqual(dense_total, 12)
        _, dense_failure = size_gate.check_symbol_placement(
            size_gate.SymbolPlacement(
                name=size_gate.APP_CONTEXT_SYMBOL,
                section=".dram0.data",
                size=12,
                nonzero_bytes=dense_samples,
                total_nonzero=dense_total,
            )
        )
        self.assertIsNotNone(dense_failure)
        assert dense_failure is not None
        self.assertIn("共 12 个非零字节", dense_failure)

    def test_check_symbol_placement_missing_fails(self) -> None:
        for missing in (
            size_gate.SymbolPlacement(name=size_gate.APP_CONTEXT_SYMBOL, section=None),
            None,
        ):
            summary, failure = size_gate.check_symbol_placement(missing)
            self.assertIn("MISSING", summary)
            self.assertIsNotNone(failure)
            assert failure is not None
            self.assertIn("缺少符号", failure)
            self.assertIn(size_gate.APP_CONTEXT_SYMBOL, failure)


class StackBudgetTests(unittest.TestCase):
    def _make_fake_repo_and_build(
        self, root: Path, su_text: str, ci_text: str, allow_text: str = ""
    ) -> tuple[Path, Path, Path]:
        repo = root / "repo"
        (repo / "main").mkdir(parents=True)
        (repo / "components" / "rtos").mkdir(parents=True)
        (repo / "components" / "third_party").mkdir(parents=True)

        build = root / "build"
        main_obj = build / "esp-idf" / "main" / "CMakeFiles" / "__idf_main.dir"
        main_obj.mkdir(parents=True)
        (main_obj / "Foo.cpp.su").write_text(su_text, encoding="utf-8")
        (main_obj / "Foo.cpp.ci").write_text(ci_text, encoding="utf-8")

        # third_party 目录内即使有超大/动态帧也应被排除。
        tp_obj = build / "esp-idf" / "third_party"
        tp_obj.mkdir(parents=True)
        (tp_obj / "Vendor.c.su").write_text(
            "/abs/Vendor.c:1:1:vendorBig()\t4096\tdynamic\n", encoding="utf-8"
        )

        allow = root / "allow.txt"
        allow.write_text(allow_text, encoding="utf-8")
        return repo, build, allow

    def test_su_frame_limits_allowlist_and_dynamic_rejection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            repo = root / "repo"
            su_text = (
                f"{repo}/main/Foo.cpp:10:6:void okFn()\t256\tstatic\n"
                f"{repo}/main/Foo.cpp:20:6:void allowFn()\t640\tstatic\n"
                f"{repo}/main/Foo.cpp:30:6:void overFn()\t700\tstatic\n"
                f"{repo}/main/Foo.cpp:40:6:void vlaFn()\t128\tdynamic\n"
            )
            ci_text = (
                'graph: { title: "Foo.cpp"\n'
                'node: { title: "okFn" label: "void okFn()\\nFoo.cpp:10:6\\n256 bytes (static)" }\n'
                "}\n"
            )
            allow_text = (
                "main/Foo.cpp allowFn 672 # 历史帧\n"
                "main/Foo.cpp staleFn 600 # 已删除函数\n"
            )
            repo, build, allow = self._make_fake_repo_and_build(root, su_text, ci_text, allow_text)
            own = stack_gate.discover_own_dirs(build, repo)
            self.assertEqual([d.name for d in own], ["main"])
            frames, count = stack_gate.parse_su_files(own, build / "esp-idf", repo)
            self.assertEqual(count, 1)
            self.assertEqual(len(frames), 4)

            rules = stack_gate.load_allowlist(allow)
            failures = stack_gate.check_frames(frames, 512, rules, check_unused=True)
            self.assertTrue(any("vlaFn" in f and "非静态" in f for f in failures))
            self.assertTrue(any("overFn" in f and "未在白名单" in f for f in failures))
            self.assertTrue(any("staleFn" in f and "过期" in f for f in failures))
            self.assertFalse(any("allowFn" in f for f in failures))
            self.assertFalse(any("vendorBig" in f for f in failures))

            # 关闭 unused 检查时不报 staleFn；缩小 allowFn 上限则报膨胀。
            rules2 = stack_gate.load_allowlist(allow)
            rules2[0].max_bytes = 600
            failures2 = stack_gate.check_frames(frames, 512, rules2, check_unused=False)
            self.assertTrue(any("allowFn" in f and "膨胀" in f for f in failures2))
            self.assertFalse(any("staleFn" in f for f in failures2))

    def test_ci_callgraph_chain_root_budget_and_cycle(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            repo = root / "repo"
            su_text = f"{repo}/main/Foo.cpp:1:6:void taskEntry()\t128\tstatic\n"
            ci_text = (
                'graph: { title: "Foo.cpp"\n'
                'node: { title: "taskEntry" label: "void taskEntry()\\nFoo.cpp:1:6\\n128 bytes (static)" }\n'
                'node: { title: "mid" label: "void mid()\\nFoo.cpp:10:6\\n400 bytes (static)" }\n'
                'node: { title: "leaf" label: "void leaf()\\nFoo.cpp:20:6\\n300 bytes (static)" }\n'
                'edge: { sourcename: "taskEntry" targetname: "Foo.cpp:mid" }\n'
                'edge: { sourcename: "mid" targetname: "leaf" }\n'
                'edge: { sourcename: "mid" targetname: "__indirect_call" }\n'
                "}\n"
            )
            repo, build, allow = self._make_fake_repo_and_build(root, su_text, ci_text, "")
            own = stack_gate.discover_own_dirs(build, repo)
            nodes, edges, ci_count = stack_gate.parse_ci_graph(own, build / "esp-idf")
            self.assertEqual(ci_count, 1)
            chains, cycles = stack_gate.compute_max_chains(nodes, edges)
            self.assertEqual(cycles, [])
            self.assertEqual(chains["taskEntry"][0], 828)

            _, fail_ok = stack_gate.check_callgraph(
                nodes, chains, cycles, max_chain=1000, root_budgets=[("taskEntry", 900)], strict_roots=True
            )
            self.assertEqual(fail_ok, [])

            _, fail_over = stack_gate.check_callgraph(
                nodes, chains, cycles, max_chain=800, root_budgets=[("taskEntry", 700), ("missingRoot", 500)], strict_roots=True
            )
            self.assertEqual(len(fail_over), 3)

            # 注入递归环应被安全截断；forbid_cycles=True 时报错，默认记录摘要不阻断。
            edges.setdefault("leaf", set()).add("mid")
            chains_cyc, cyc = stack_gate.compute_max_chains(nodes, edges)
            self.assertTrue(any("leaf" in c and "mid" in c for c in cyc))
            summary_cyc, fail_default = stack_gate.check_callgraph(
                nodes, chains_cyc, cyc, max_chain=1000, root_budgets=[], strict_roots=False
            )
            self.assertEqual(fail_default, [])
            self.assertTrue(any("cycle:" in s for s in summary_cyc))
            _, fail_forbid = stack_gate.check_callgraph(
                nodes,
                chains_cyc,
                cyc,
                max_chain=1000,
                root_budgets=[],
                strict_roots=False,
                forbid_cycles=True,
            )
            self.assertGreaterEqual(len(fail_forbid), 1)

    def test_cli_end_to_end_pass(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            repo = root / "repo"
            su_text = f"{repo}/main/Foo.cpp:1:6:void app::OledModule::taskEntry(void*)\t256\tstatic\n"
            ci_text = (
                'graph: { title: "Foo.cpp"\n'
                'node: { title: "oled" label: "void app::OledModule::taskEntry(void*)\\nFoo.cpp:1:6\\n256 bytes (static)" }\n'
                "}\n"
            )
            repo, build, allow = self._make_fake_repo_and_build(root, su_text, ci_text, "")
            rc = stack_gate.main(
                [
                    "--build",
                    str(build),
                    "--repo-root",
                    str(repo),
                    "--allowlist",
                    str(allow),
                    "--root-budget",
                    "app::OledModule::taskEntry=512",
                    "--strict-roots",
                ]
            )
            self.assertEqual(rc, 0)


if __name__ == "__main__":
    unittest.main()
