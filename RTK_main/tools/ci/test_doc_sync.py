#!/usr/bin/env python3
"""doc_sync.py 单元测试：glob、映射表解析、豁免 trailer 与判定逻辑（不访问 git）。"""
from __future__ import annotations

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import doc_sync  # noqa: E402

MAP = """# x
## 映射表
| ID | 代码路径 | 必须同步（任一） | 需复核 |
| --- | --- | --- | --- |
| `ota` | `RTK_main/main/modules/ota/**` | `RTK_main/docs/adr/ADR-0019-web-ota.md` | `a.md` |
| `boot` | `RTK_main/main/app/Boot*` | `RTK_main/docs/adr/ADR-0011-x.md`、`RTK_main/docs/adr/ADR-0014-y.md` | — |
## 其他
| `ignored` | `x` | `y` | |
"""


class GlobTest(unittest.TestCase):
    def test_double_star(self) -> None:
        rx = doc_sync.glob_to_regex("RTK_main/main/modules/ota/**")
        self.assertTrue(rx.match("RTK_main/main/modules/ota/OtaRuntime.cpp"))
        self.assertTrue(rx.match("RTK_main/main/modules/ota/sub/A.hpp"))
        self.assertFalse(rx.match("RTK_main/main/modules/otax/A.hpp"))

    def test_single_star_stays_in_dir(self) -> None:
        rx = doc_sync.glob_to_regex("RTK_main/main/app/Boot*")
        self.assertTrue(rx.match("RTK_main/main/app/BootFlow.cpp"))
        self.assertFalse(rx.match("RTK_main/main/app/sub/BootFlow.cpp"))

    def test_middle_double_star(self) -> None:
        rx = doc_sync.glob_to_regex("server/**/protocol/*.ts")
        self.assertTrue(rx.match("server/protocol/a.ts"))
        self.assertTrue(rx.match("server/fence-test/protocol/a.ts"))


class ParseTest(unittest.TestCase):
    def test_parse_section_only(self) -> None:
        rows = doc_sync.parse_map(MAP)
        self.assertEqual([r.row_id for r in rows], ["ota", "boot"])
        self.assertEqual(len(rows[1].docs), 2)

    def test_duplicate_id(self) -> None:
        bad = MAP.replace("`boot`", "`ota`")
        with self.assertRaises(ValueError):
            doc_sync.parse_map(bad)

    def test_missing_section(self) -> None:
        with self.assertRaises(ValueError):
            doc_sync.parse_map("# nothing")


class WaiverTest(unittest.TestCase):
    def test_trailer(self) -> None:
        msg = "fix(x): y\n\nDoc-Impact: none [ota, boot] — 只改日志文字\n"
        self.assertEqual(doc_sync.waived_ids(msg), {"ota", "boot"})

    def test_ascii_dash(self) -> None:
        self.assertEqual(doc_sync.waived_ids("Doc-Impact: none [ota] - typo\n"), {"ota"})

    def test_reason_required(self) -> None:
        self.assertEqual(doc_sync.waived_ids("Doc-Impact: none [ota]\n"), set())


class CheckTest(unittest.TestCase):
    def setUp(self) -> None:
        self.rows = doc_sync.parse_map(MAP)

    def test_code_without_doc_fails(self) -> None:
        probs = doc_sync.check(self.rows, {"RTK_main/main/modules/ota/OtaRuntime.cpp"}, set())
        self.assertEqual(len(probs), 1)
        self.assertIn("[ota]", probs[0])

    def test_code_with_doc_passes(self) -> None:
        changed = {"RTK_main/main/modules/ota/OtaRuntime.cpp", "RTK_main/docs/adr/ADR-0019-web-ota.md"}
        self.assertEqual(doc_sync.check(self.rows, changed, set()), [])

    def test_any_doc_suffices(self) -> None:
        changed = {"RTK_main/main/app/BootFlow.cpp", "RTK_main/docs/adr/ADR-0014-y.md"}
        self.assertEqual(doc_sync.check(self.rows, changed, set()), [])

    def test_waiver(self) -> None:
        probs = doc_sync.check(self.rows, {"RTK_main/main/modules/ota/OtaRuntime.cpp"}, {"ota"})
        self.assertEqual(probs, [])

    def test_unrelated_change(self) -> None:
        self.assertEqual(doc_sync.check(self.rows, {"README.md"}, set()), [])

    def test_self_check(self) -> None:
        files = {"RTK_main/main/modules/ota/A.cpp", "RTK_main/docs/adr/ADR-0019-web-ota.md"}
        probs = doc_sync.self_check(self.rows, files)
        self.assertTrue(any("[boot]" in p for p in probs))
        self.assertFalse(any("[ota]" in p for p in probs))


if __name__ == "__main__":
    unittest.main()
