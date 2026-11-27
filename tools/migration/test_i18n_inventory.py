#!/usr/bin/env python3
"""Self-test for the i18n inventory.

Expected values come from the P6-05a report and the two input trees, not from
the inventory's own output: 616 po entries / 615 messages, 472/2/48/93
classification, 19 reverse gaps, mo headers 526/426, alarminfo 16/15 and
3821/3705 with 149/33 single-language records, and exactly 7 msgstr containment
hits at the seven source lines named in the P6-05b ticket.
"""

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOL_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOL_DIR))

import i18n_inventory as inv  # noqa: E402

EXPECTED_CLASSIFICATION = {
    "C_SOURCE": 472,
    "OTHER_TEXT": 2,
    "BINARY_ONLY": 48,
    "MISSING": 93,
}

EXPECTED_MATCH_POSITIONS = {
    ("web/products/iems/product.yaml", 97),
    ("web/permissions/catalog.yaml", 117),
    ("web/permissions/catalog.yaml", 126),
    ("web/openapi/core.yaml", 381),
    ("web/openapi/core.yaml", 590),
    ("web/openapi/core.yaml", 652),
    ("web/core/src/modules/dcu/PowerQuality.vue", 278),
}


def _copy(entries):
    return [dict(entry) for entry in entries]


class InventorySelfTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.entries = inv.parse_po(inv.PO_PATH.read_text(encoding="utf-8"))
        cls.messages = inv.messages_of(cls.entries)
        cls.key_rows, cls.class_counts = inv.classify_messages(cls.messages, inv.IEMS_ROOT)
        cls.ui_rows = inv.extract_ui_strings(inv.REPO_ROOT)
        cls.matches = inv.match_ui(cls.ui_rows, cls.messages)

    def test_po_structure_matches_p6_05a(self):
        stats = inv.validate_po(self.entries)
        self.assertEqual(len(self.entries), 616, "616 entries including the header")
        self.assertEqual(len(self.messages), 615, "615 translatable messages")
        self.assertEqual(stats["empty_msgstr"], 0)
        self.assertEqual(stats["c_format"], 6)
        self.assertEqual(stats["multiline"], 2)
        self.assertEqual(stats["msgid_eq_msgstr"], 2)

    def test_deleted_key_is_rejected(self):
        # 616 entries but 614 messages: only the 615-message check can catch it.
        broken = self.entries[:-1] + [self.entries[0]]
        self.assertEqual(len(broken), 616)
        with self.assertRaises(inv.ValidationError):
            inv.validate_po(broken)

    def test_duplicate_key_is_rejected(self):
        with self.assertRaises(inv.ValidationError):
            inv.validate_po(self.entries + [self.entries[1]])

    def test_empty_msgstr_is_rejected(self):
        broken = _copy(self.entries)
        broken[1]["msgstr"] = ""
        with self.assertRaises(inv.ValidationError):
            inv.validate_po(broken)

    def test_placeholder_mismatch_is_rejected(self):
        broken = _copy(self.entries)
        for entry in broken:
            if "c-format" in entry["flags"] and "%d" in entry["msgstr"]:
                entry["msgstr"] = entry["msgstr"].replace("%d", "%s")
                break
        with self.assertRaises(inv.ValidationError):
            inv.validate_po(broken)

    def _main_rc(self, argv):
        with contextlib.redirect_stderr(io.StringIO()):
            return inv.main(argv)

    def test_deleted_key_exits_2(self):
        broken = self.entries[:-1] + [self.entries[0]]
        with mock.patch.object(inv, "parse_po", return_value=broken):
            with tempfile.TemporaryDirectory() as out:
                self.assertEqual(self._main_rc(["--check", "--out", out]), 2)

    def test_duplicate_key_exits_2(self):
        with mock.patch.object(inv, "parse_po", return_value=self.entries + [self.entries[1]]):
            with tempfile.TemporaryDirectory() as out:
                self.assertEqual(self._main_rc(["--check", "--out", out]), 2)

    def test_misclassified_key_exits_2(self):
        rows = _copy(self.key_rows)
        next(row for row in rows if row["classification"] == "MISSING")[
            "classification"
        ] = "C_SOURCE"
        with mock.patch.object(inv, "classify_messages", return_value=(rows, self.class_counts)):
            with tempfile.TemporaryDirectory() as out:
                self.assertEqual(self._main_rc(["--check", "--out", out]), 2)

    def test_missing_input_exits_2(self):
        with mock.patch.object(inv, "IEMS_ROOT", Path("/nonexistent-iems-v3")):
            with tempfile.TemporaryDirectory() as out:
                self.assertEqual(self._main_rc(["--check", "--out", out]), 2)

    def test_wrong_classification_count_is_rejected(self):
        counts = dict(self.class_counts)
        counts["C_SOURCE"] -= 1
        with self.assertRaises(inv.ValidationError):
            inv.validate_classification_counts(counts)

    def test_misclassified_row_is_rejected(self):
        rows = _copy(self.key_rows)
        missing = next(row for row in rows if row["classification"] == "MISSING")
        missing["classification"] = "C_SOURCE"
        with self.assertRaises(inv.ValidationError):
            inv.validate_key_rows(rows, self.class_counts)

    def test_reverse_gaps_match_p6_05a(self):
        gaps = inv.find_reverse_gaps(self.messages, inv.IEMS_ROOT)
        self.assertEqual(len(gaps), 19)
        found = {(gap["file"], gap["line"], gap["text"]) for gap in gaps}
        self.assertIn(
            ("src/ems/deviceLayer.c", 2278, "Executed repower of the %d strategy"), found
        )
        self.assertIn(("src/opcua/ua-server.c", 1602, "Alarm"), found)

    def test_mo_headers_match_p6_05a(self):
        self.assertEqual(inv.read_mo_count(inv.IEMS_ROOT / inv.MO_FIRMWARE), 526)
        self.assertEqual(inv.read_mo_count(inv.IEMS_ROOT / inv.MO_PATCH), 426)

    def test_alarminfo_counts_match_p6_05a(self):
        counts = inv.alarminfo_counts(inv.IEMS_ROOT)
        self.assertEqual(
            counts,
            {
                "zh_vendor_models": 16,
                "en_vendor_models": 15,
                "zh_tags": 3821,
                "en_tags": 3705,
                "zh_only": 149,
                "en_only": 33,
            },
        )

    def test_classification_matches_p6_05a(self):
        self.assertEqual(len(self.key_rows), 615)
        self.assertEqual(self.class_counts, EXPECTED_CLASSIFICATION)
        self.assertEqual(len({row["msgid"] for row in self.key_rows}), 615)

    def test_every_ui_row_has_owner_category_and_location(self):
        self.assertTrue(self.ui_rows)
        for row in self.ui_rows:
            self.assertIn(row["owner"], inv.OWNERS)
            self.assertIn(row["category"], inv.UI_CATEGORIES)
            self.assertGreater(row["line"], 0)
            self.assertNotIn("/dist/", row["file"])
            self.assertNotIn("/generated/", row["file"])
            self.assertNotIn("/node_modules/", row["file"])

    def test_expected_containment_matches(self):
        msgstr_hits = [match for match in self.matches if match["side"] == "msgstr"]
        self.assertEqual(len(msgstr_hits), 7)
        positions = {(match["ui_file"], match["ui_line"]) for match in msgstr_hits}
        self.assertEqual(positions, EXPECTED_MATCH_POSITIONS)
        self.assertEqual([match for match in msgstr_hits if match["length"] >= 8], [])
        for match in self.matches:
            self.assertGreaterEqual(
                match["length"], 8 if match["side"] == "msgid" else 4
            )

    def test_exact_containment_not_approximate(self):
        self.assertTrue(inv.is_hit("总功率因数（cosφ）", "功率因数", 4))
        self.assertTrue(inv.is_hit("读取 配置分区", "读取配置", 4), "whitespace is stripped")
        self.assertFalse(inv.is_hit("重启设配", "重启设备", 4), "one-char near miss is not a hit")
        self.assertFalse(inv.is_hit("重启设", "重启设备", 4), "short haystack is not a hit")
        self.assertFalse(inv.is_hit("重启设备", "重启设备", 5), "threshold is on the needle")

    def test_tsv_renderers_are_deterministic(self):
        self.assertEqual(
            inv.render_keys_tsv(self.key_rows, []), inv.render_keys_tsv(self.key_rows, [])
        )
        self.assertEqual(
            inv.render_ui_tsv(self.ui_rows), inv.render_ui_tsv(self.ui_rows)
        )
        self.assertEqual(
            inv.render_matches_tsv(self.matches), inv.render_matches_tsv(self.matches)
        )
        self.assertEqual(
            json.dumps(inv.alarminfo_counts(inv.IEMS_ROOT), sort_keys=True, ensure_ascii=False),
            json.dumps(inv.alarminfo_counts(inv.IEMS_ROOT), sort_keys=True, ensure_ascii=False),
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
