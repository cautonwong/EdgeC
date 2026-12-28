#!/usr/bin/env python3
"""Unit tests for gen_point_table validation and generation.

Run: python3 -m pytest tools/point_table/test_gen_point_table.py
 or: python3 tools/point_table/test_gen_point_table.py
"""

import copy
import json
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_point_table as g  # noqa: E402

BASE = {
    "table": "demo",
    "version": 1,
    "points": [
        {"name": "voltage_a", "type": "f32", "unit": "V", "range": [0, 300],
         "protocols": {"modbus": {"register": 0x2000, "quantity": 2},
                       "dlt698": {"oad": "20010200"}, "iec104": {"ioa": 1001}}},
        {"name": "relay_state", "type": "bool", "unit": "1", "access": "rw",
         "protocols": {"modbus": {"register": 0x2100, "quantity": 1}}},
    ],
}


def mutated(fn):
    doc = copy.deepcopy(BASE)
    fn(doc)
    return doc


class ValidateTest(unittest.TestCase):
    def assert_bad(self, doc, needle):
        with self.assertRaises(g.PointTableError) as ctx:
            g.validate(doc)
        self.assertIn(needle, str(ctx.exception))

    def test_valid(self):
        table, version, points = g.validate(copy.deepcopy(BASE))
        self.assertEqual((table, version, len(points)), ("demo", 1, 2))
        self.assertEqual(points[1]["range"], [0, 1])  # bool default range

    def test_duplicate_name(self):
        self.assert_bad(mutated(lambda d: d["points"].append(
            dict(d["points"][1], name="voltage_a"))), "duplicate point name")

    def test_illegal_type(self):
        self.assert_bad(mutated(lambda d: d["points"][0].update(type="f16")),
                        "illegal type")

    def test_range_inverted_and_out_of_bounds(self):
        self.assert_bad(mutated(lambda d: d["points"][0].update(range=[300, 0])),
                        "lo must be < hi")
        self.assert_bad(mutated(lambda d: d["points"][1].update(
            type="u8", range=[0, 300])), "outside u8 bounds")

    def test_unknown_key_and_protocol(self):
        self.assert_bad(mutated(lambda d: d["points"][0].update(comment="x")),
                        "unknown keys")
        self.assert_bad(mutated(lambda d: d["points"][0]["protocols"].update(
            bacnet={"instance": 1})), "unknown protocol")

    def test_modbus_quantity_and_overlap(self):
        self.assert_bad(mutated(lambda d: d["points"][0]["protocols"]["modbus"]
                                .update(quantity=1)), "quantity")
        self.assert_bad(mutated(lambda d: d["points"][1]["protocols"]["modbus"]
                                .update(register=0x2001)), "overlap")

    def test_duplicate_protocol_address(self):
        self.assert_bad(mutated(lambda d: d["points"][1]["protocols"].update(
            dlt698={"oad": "2001 0200"})), "duplicate dlt698 oad")
        self.assert_bad(mutated(lambda d: d["points"][1]["protocols"].update(
            iec104={"ioa": 1001})), "duplicate iec104 ioa")

    def test_bad_hex_and_scale(self):
        self.assert_bad(mutated(lambda d: d["points"][0]["protocols"]["dlt698"]
                                .update(oad="2001")), "4 hex bytes")
        self.assert_bad(mutated(lambda d: d["points"][0].update(scale=0)),
                        "scale must be a positive")


class GenerateTest(unittest.TestCase):
    def test_three_artefacts_agree(self):
        table, version, points = g.validate(copy.deepcopy(BASE))
        edgec = json.loads(g.gen_edgec_json(table, version, points, "x.yaml", "0" * 64))
        vectors = json.loads(
            g.gen_acceptance_vectors(table, version, points, "x.yaml", "0" * 64))
        header = g.gen_firmware_header(table, version, points, "x.yaml", "0" * 64)
        self.assertEqual(edgec["point_count"], 2)
        self.assertEqual([p["name"] for p in edgec["points"]],
                         [v["point"] for v in vectors["vectors"]])
        self.assertIn("POINT_COUNT = 2", header)
        self.assertIn('"voltage_a"', header)
        self.assertNotIn("malloc(", header)
        kinds = [c["kind"] for c in vectors["vectors"][0]["cases"]]
        self.assertEqual(kinds, ["min", "mid", "max", "below_range", "above_range"])


if __name__ == "__main__":
    unittest.main()
