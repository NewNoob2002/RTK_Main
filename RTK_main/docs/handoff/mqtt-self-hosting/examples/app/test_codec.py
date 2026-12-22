"""Check the fence codec against the published vectors: python3 -m unittest"""

import base64
import json
import unittest
import zlib
from pathlib import Path

import p2mqtt

VECTORS = Path(__file__).resolve().parents[2] / "schemas/vectors/records.json"


class RecordVectors(unittest.TestCase):
    def setUp(self):
        self.vectors = json.loads(VECTORS.read_text(encoding="utf-8"))

    def test_valid(self):
        for case in self.vectors["valid"]:
            with self.subTest(case["case"]):
                raw = p2mqtt.decode_base64(case["rec"])
                self.assertEqual(p2mqtt.decode_record(raw, case["crc"]), case["view"])
                encoded = p2mqtt.encode_record(case["view"])
                self.assertEqual(base64.b64encode(encoded).decode(), case["rec"])
                self.assertEqual(zlib.crc32(encoded), case["crc"])

    def test_invalid(self):
        for case in self.vectors["invalid"]:
            with self.subTest(case["case"]):
                with self.assertRaises(p2mqtt.RecordError) as caught:
                    p2mqtt.decode_record(p2mqtt.decode_base64(case["rec"]), case["crc"])
                self.assertEqual(caught.exception.code, case["code"])


if __name__ == "__main__":
    unittest.main()
