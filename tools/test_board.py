import contextlib
import io
import tempfile
import types
import unittest
from datetime import datetime
from pathlib import Path
from unittest import mock

import board
import flash


class FakePort:
    """Порт отдаёт куски по очереди; исключение в списке - плату отключили."""
    def __init__(self, chunks):
        self.chunks = chunks
        self.in_waiting = 0

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False

    def read(self, n):
        c = self.chunks.pop(0) if self.chunks else b""
        if isinstance(c, Exception):
            raise c
        return c


class BoardTest(unittest.TestCase):
    def test_every_firmware_has_a_check_and_fits_the_board(self):
        self.assertEqual(set(board.CHECKS), set(flash.VARIANTS))
        names = [n for n, _ in board.firmwares(flash.ESP8266)]
        self.assertEqual(names, ["node4-8266", "leaf6-8266", "leaf6-8266-sleep", "show-node4", "show-leaf6", "show-multi4", "far-multi4"])
        self.assertFalse(set(names) & {n for n, _ in board.firmwares(flash.S3)})

    def test_show_firmware_uses_a_copy_of_the_library(self):
        with tempfile.TemporaryDirectory() as d, mock.patch.object(flash, "WORK", Path(d)):
            copy = flash.library("show-leaf")
            self.assertIn("kLongRange = false;", (copy / "src/config.h").read_text(encoding="utf-8"))
            self.assertEqual(flash.library("leaf"), flash.ROOT / "LoRaMesh")
        self.assertIn("kLongRange = true;", (flash.ROOT / "LoRaMesh/src/config.h").read_text(encoding="utf-8"))

    def test_stamp_once_per_line_and_split_letter(self):
        s = board.Stamper(lambda: datetime(2026, 12, 22, 9, 8, 7, 6000))
        data = "узел 1\r\nдва\n".encode()
        out = s.feed(data[:3]) + s.feed(data[3:])
        self.assertEqual(out, "09:08:07.006 -> узел 1\n09:08:07.006 -> два\n")

    def test_monitor_reconnects_and_writes_log(self):
        chunks = [b"one\n", OSError("unplugged"), b"two\n"]
        serial = types.SimpleNamespace(Serial=lambda *a, **k: FakePort(chunks), SerialException=OSError)
        with tempfile.TemporaryDirectory() as d, mock.patch.object(board, "LOGS", Path(d)), \
                mock.patch.object(board.time, "sleep"), contextlib.redirect_stdout(io.StringIO()) as out:
            board.monitor("COM10", "x", serial, key=lambda: "" if chunks else "q")
            text = next(Path(d).iterdir()).read_text(encoding="utf-8")
        self.assertIn("-> one\n", text)
        self.assertIn("-> two\n", text)
        self.assertIn("снова на связи", out.getvalue())


if __name__ == "__main__":
    unittest.main()
