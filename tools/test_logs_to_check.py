import io
import tempfile
import unittest
from datetime import datetime
from pathlib import Path

import flash
import logs_to_check as lc
from mock_server import LogCopy

PAGE = """# Проверка X

## Первый прогон

Дата и компьютер:

Окно заглушки:
```text
вставлено руками
```

Монитор порта листа (LilyGo, Leaf):
```text

```

Монитор порта ESP8266 (Node):
```text

```

Что заметили:
"""


def at(text):
    return datetime.fromisoformat("2026-12-22 " + text)


class LogsTest(unittest.TestCase):
    def folder(self, files):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        for name, text in files.items():
            (Path(d.name) / name).write_text(text, encoding="utf-8")
        return Path(d.name)

    def test_every_firmware_has_a_caption(self):
        self.assertFalse(set(flash.VARIANTS) - set(lc.CAPTIONS))

    def test_cut_by_time_midnight_and_reopened_monitor(self):
        d = self.folder({
            "COM8 2026-12-22 23-59-00 leaf.log": "23:59:10.000 -> a\n00:00:05.000 -> b\x00```\n00:01:00.000 -> late\n",
            "COM8 2026-12-23 00-00-20 монитор.log": "00:00:30.000 -> c\n"})
        parts = lc.cut(lc.all_logs(d), at("23:59:30"), datetime(2026, 12, 23, 0, 0, 45))
        self.assertEqual(parts, {("COM8", "leaf"): ["00:00:05.000 -> b'''", "00:00:30.000 -> c"]})

    def test_fill_keeps_users_text(self):
        parts = {("сервер", "сервер"): ["s"], ("COM8", "leaf"): ["l"], ("COM10", "node4-8266"): ["n"],
                 ("COM9", "gateway"): ["g"]}
        text, said = lc.fill(PAGE, "Первый прогон", parts, "сегодня")
        self.assertIn("вставлено руками", text)
        self.assertIn("НЕ ВСТАВЛЕН", said[0])
        self.assertIn("Leaf):\n```text\nl\n```", text)
        self.assertIn("(Node):\n```text\nn\n```", text)
        self.assertIn("COM9 (gateway):\n```text\ng\n```\n\nЧто заметили:", text)
        self.assertIn("Дата и компьютер: сегодня\n", text)

    def test_server_skipped_when_check_has_no_block(self):
        page = PAGE.replace("Окно заглушки", "Монитор порта шлюза")
        text, said = lc.fill(page, "Первый прогон", {("сервер", "сервер"): ["s"]}, "x")
        self.assertNotIn("```text\ns\n", text)
        self.assertIn("пропущен", said[0])

    def test_second_run_is_created_empty(self):
        text, _ = lc.fill(PAGE, "Прогон 2", {("COM8", "leaf"): ["l"]}, "x")
        self.assertTrue(text.startswith(PAGE.rstrip("\n")))
        second = text.split("## Прогон 2")[1]
        self.assertNotIn("вставлено руками", second)
        self.assertIn("```text\nl\n```", second)

    def test_server_log_has_time_in_every_line(self):
        console, file = io.StringIO(), io.StringIO()
        out = LogCopy(console, file, now=lambda: 0)
        print("Панель", file=out)
        print("10:20:30  пакет", file=out)
        out.typed("cmd 1 status\n")
        lines = file.getvalue().splitlines()
        self.assertEqual(len(lines), 3)
        self.assertTrue(all(lc.STAMP.match(s) for s in lines))
        self.assertTrue(lines[2].endswith("  > cmd 1 status"))
        self.assertEqual(console.getvalue(), "Панель\n10:20:30  пакет\n")


if __name__ == "__main__":
    unittest.main()
