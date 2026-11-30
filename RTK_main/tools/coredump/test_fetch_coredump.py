"""用固定帧和模拟串口检查 coredump 传输，无硬件依赖。"""

import base64
import hashlib
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, Mock, patch

from fetch_coredump import main, receive_dump, serial_lines, write_dump


def make_frame(payload: bytes) -> list[bytes]:
    begin = f"===COREDUMP BEGIN size={len(payload)}===\r\n".encode()
    end = f"===COREDUMP END sha256={hashlib.sha256(payload).hexdigest()}===\r\n".encode()
    chunks = [base64.b64encode(payload[i:i + 192]) + b"\r\n"
              for i in range(0, len(payload), 192)]
    return [begin, *chunks, end]


class CoreDumpTest(unittest.TestCase):
    def test_known_frame_with_serial_fragments(self):
        port = Mock(in_waiting=4096)
        port.read.side_effect = [
            b"console> sys coredump dump\r\n",
            b"===COREDUMP BE",
            b"",
            b"GIN size=3===\r\n",
            b"YWJj\r",
            b"\n",
            b"===COREDUMP END sha256="
            b"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad===\r\n",
        ]
        self.assertEqual(receive_dump(serial_lines(port, 1.0)), b"abc")

    def test_chunk_boundaries_and_interleaved_logs(self):
        for size in (191, 192, 193, 194, 384, 65536):
            with self.subTest(size=size):
                payload = (bytes(range(256)) * 256)[:size]
                frame = make_frame(payload)
                frame.insert(2, b"[   1.000] [SYS] I: runtime message\r\n")
                frame.insert(3, b"\x1b[0;33mW (1200) idf: runtime message\x1b[0m\r\n")
                frame.insert(4, b"[report] periodic report\r\n")
                frame.insert(5, b"    0000: 00 01 02\r\n")
                self.assertEqual(receive_dump(frame), payload)

    def test_transfer_errors(self):
        begin, chunk, end = make_frame(b"abcd")
        cases = {
            "SHA-256 mismatch": [begin, b"YWJjZQ==\r\n", end],
            "size mismatch": [begin, end],
            "unexpected decoded chunk length": [begin, b"YWJjZAAB\r\n", end],
            "unexpected base64 line length": [begin, b"YQ==\r\n", end],
            "invalid base64 line": [begin, b"!!!!!!!!\r\n", end],
            "invalid coredump marker": [begin, chunk, b"===COREDUMP END sha256=x===\r\n"],
            "invalid coredump size": [b"===COREDUMP BEGIN size=65537===\r\n"],
            "ESP_ERR_NOT_FOUND": [b"ERR coredump image: ESP_ERR_NOT_FOUND\r\n"],
            "coredump read": [begin, b"ERR coredump read at 0: ESP_FAIL\r\n"],
        }
        for error, frame in cases.items():
            with self.subTest(error=error), self.assertRaisesRegex(ValueError, error):
                receive_dump(frame)
        with self.assertRaisesRegex(TimeoutError, "end marker"):
            receive_dump([begin, chunk])
        with self.assertRaisesRegex(TimeoutError, "start marker"):
            receive_dump([b"console>\n"])

    def test_write_verified_bytes(self):
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / "core.bin"
            output.write_bytes(b"old dump")
            write_dump(output, receive_dump(make_frame(b"complete dump")))
            self.assertEqual(output.read_bytes(), b"complete dump")
            self.assertEqual(list(Path(temp).iterdir()), [output])

    def test_cli_download_and_decode(self):
        calls = MagicMock()
        port = calls.serial.return_value.__enter__.return_value
        port.in_waiting = 4096
        port.read.return_value = b"".join(make_frame(b"raw image"))
        port.write.return_value = len(b"sys coredump dump\r")
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / "core.bin"
            elf = Path(temp) / "firmware.elf"
            args = ["fetch_coredump.py", "--port", "mock-uart", "--output", str(output),
                    "--elf", str(elf)]
            with (patch.object(sys, "argv", args),
                  patch.dict(sys.modules, {"serial": SimpleNamespace(Serial=calls.serial)}),
                  patch("fetch_coredump.subprocess.run") as decode,
                  patch("builtins.print")):
                self.assertEqual(main(), 0)
            port.write.assert_called_once_with(b"sys coredump dump\r")
            self.assertEqual(port.port, "mock-uart")
            self.assertFalse(port.dtr)
            self.assertFalse(port.rts)
            self.assertEqual(output.read_bytes(), b"raw image")
            decode.assert_called_once_with(
                ["espcoredump.py", "info_corefile", "--core", str(output),
                 "--core-format", "raw", str(elf)], check=True,
            )


if __name__ == "__main__":
    unittest.main()
