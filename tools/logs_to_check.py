"""Перенести логи из папки logs в файл проверки.

  python tools/logs_to_check.py                                - какие логи есть и за какое время
  python tools/logs_to_check.py 5-Е --from 23:07 --to 23:17    - вставить кусок в «Проверка 5-Е.md»
  ... --run "Прогон 2"   - другой прогон (раздела нет - создаётся по образцу первого)
  ... --date 2026-12-22  - день начала, если не сегодня

Логи плат пишет board.cmd, лог сервера - start.cmd. Заполняются только пустые
блоки: вставленное руками не меняется. Сами логи остаются в папке logs.
"""
import argparse
import re
import sys
from datetime import datetime, timedelta
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LOGS = ROOT / "logs"
CHECKS = ROOT / "docs/Результаты проверок"
NAME = re.compile(r"(COM\d+|сервер) (\d{4}-\d\d-\d\d \d\d-\d\d-\d\d) ?(.*)\.log")
STAMP = re.compile(r"(\d\d:\d\d:\d\d)(?:\.\d+ ->|  )")
# прошивка: что должно быть в подписи блока «Монитор порта ...»
CAPTIONS = {
    "сервер": r"заглушк", "node1": r"платы 1\b", "node3-far": r"платы 3\b", "leaf": r"^(?!.*ESP8266).*листа",
    "gateway": r"шлюза", "gateway-far": r"шлюза", "gateway-7a": r"шлюза",
    "selftest": r"платы", "find-sensor": r"листа", "show-gateway": r"шлюза", "show-matrix": r"матрицы", "show-leaf": r"листа", "show-leaf-demo": r"листа",
    "show-node3": r"узла 3", "show-node4": r"ESP8266", "show-gateway-near": r"шлюза", "show-gateway7": r"шлюза 7",
    "show-leaf-sleep": r"листа", "show-leaf6": r"ESP8266",
    "show-multi2": r"платы 2\b", "show-multi3": r"платы 3\b", "show-multi4": r"платы 4\b", "show-gateway-any": r"шлюза",
    "far-multi2": r"платы 2\b", "far-multi3": r"платы 3\b", "far-multi4": r"платы 4\b", "far-leaf": r"листа", "far-matrix": r"матрицы",
    "usb-gateway": r"шлюза", "usb-node3": r"узла 3", "noise": r"платы",
    "node4-8266": r"ESP8266", "leaf6-8266": r"ESP8266", "leaf6-8266-sleep": r"ESP8266",
}
BLOCK = re.compile(r"^([^\n`]+):\n```text\n(.*?)^```$", re.M | re.S)


def read_log(path):
    """[(время, строка)]. Дата - из имени файла, после полуночи - следующий день."""
    day = datetime.strptime(NAME.fullmatch(path.name)[2], "%Y-%m-%d %H-%M-%S")
    last, out = day, []
    for line in path.read_text(encoding="utf-8", errors="replace").split("\n"):
        # мусор при включении платы: управляющие знаки и кавычки ломают Markdown
        line = re.sub(r"[\x00-\x08\x0b-\x1f\x7f-\x9f\u2028\u2029]", "", line).replace("```", "'''").rstrip()
        m = STAMP.match(line)
        if m:
            t = datetime.combine(last.date(), datetime.strptime(m[1], "%H:%M:%S").time())
            if t < last - timedelta(hours=12):
                t += timedelta(days=1)
            last = max(last, t)
        if line:
            out.append((last, line))
    return out


def all_logs(folder):
    """[(порт, прошивка, строки)] по времени. Монитор, открытый без загрузки,
    относится к прошивке, которую грузили в этот порт перед ним."""
    found = sorted((m[2], m[1], m[3], p) for p in folder.glob("*.log") if (m := NAME.fullmatch(p.name)))
    known, out = {}, []
    for _, port, label, path in found:
        if port == "сервер":
            label = "сервер"
        elif label == "монитор":
            label = known.get(port, label)
        known[port] = label
        out.append((port, label, read_log(path)))
    return out


def cut(logs, start, end):
    """{(порт, прошивка): [строки]} за это время."""
    parts = {}
    for port, label, lines in logs:
        got = [s for t, s in lines if start <= t <= end]
        if got:
            parts.setdefault((port, label), []).extend(got)
    return parts


def fill(text, run, parts, note):
    """Вставить куски в раздел прогона. Возвращает (новый текст, сообщения)."""
    sections = re.split(r"(?m)^(?=## )", text)
    titles = [s.split("\n", 1)[0][3:].strip() for s in sections]
    if run not in titles:
        first = next(i for i, t in enumerate(titles) if i)
        blank = f"## {run}\n\nДата и компьютер:\n\n" + "".join(
            f"{m[1]}:\n```text\n\n```\n\n" for m in BLOCK.finditer(sections[first])) + "Что заметили:\n"
        sections[-1] = sections[-1].rstrip("\n") + "\n\n"
        sections.append(blank)
        titles.append(run)
    i = titles.index(run)
    body, said = sections[i], []
    body = re.sub(r"(?m)^Дата и компьютер:[ ]*$", lambda m: f"Дата и компьютер: {note}", body, count=1)
    for (port, label), lines in parts.items():
        new = "\n".join(lines) + "\n"
        blocks = [m for m in BLOCK.finditer(body) if label in CAPTIONS and re.search(CAPTIONS[label], m[1], re.I)]
        empty = next((m for m in blocks if not m[2].strip()), None)
        if empty:
            body = body[:empty.start(2)] + new + body[empty.end(2):]
            said.append(f"{port} {label}: {len(lines)} строк - «{empty[1]}»")
        elif blocks:
            said.append(f"{port} {label}: НЕ ВСТАВЛЕН, блок «{blocks[0][1]}» уже заполнен")
        elif port == "сервер":
            said.append("сервер: пропущен, в этой проверке нет блока заглушки")
        else:
            block = f"Монитор порта {port} ({label}):\n```text\n{new}```\n\n"
            at = body.find("Что заметили:")
            at = len(body) if at < 0 else at
            body = body[:at] + block + body[at:]
            said.append(f"{port} {label}: {len(lines)} строк - новый блок")
    sections[i] = body
    return "".join(sections), said


def main(argv):
    ap = argparse.ArgumentParser(description="Перенести логи из logs в файл проверки")
    ap.add_argument("check", nargs="?", help="номер проверки, например 5-Е")
    ap.add_argument("--from", dest="start", help="ЧЧ:ММ или ЧЧ:ММ:СС")
    ap.add_argument("--to", dest="end", help="ЧЧ:ММ или ЧЧ:ММ:СС")
    ap.add_argument("--date", default=f"{datetime.now():%Y-%m-%d}")
    ap.add_argument("--run", default="Первый прогон")
    a = ap.parse_args(argv)
    logs = all_logs(LOGS)
    if not a.check:
        for port, label, lines in logs:
            when = f"{lines[0][0]:%d.%m %H:%M:%S} - {lines[-1][0]:%d.%m %H:%M:%S}" if lines else "пусто"
            print(f"{port:7} {label:18} {when}  строк {len(lines)}")
        return 0
    if not (a.start and a.end):
        ap.error("нужны --from и --to")

    def moment(text):
        return datetime.fromisoformat(f"{a.date} {text if text.count(':') == 2 else text + ':00'}")

    start, end = moment(a.start), moment(a.end)
    if end <= start:
        end += timedelta(days=1)
    path = CHECKS / f"Проверка {a.check}.md"
    raw = path.read_bytes().decode("utf-8")
    parts = cut(logs, start, end)
    if not parts:
        print("За это время логов нет. Список - без слов.")
        return 1
    pc = "ноутбук" if Path.home().name == "Lecoo" else "стационарный компьютер"
    note = f"{start:%d.%m.%Y}, {start:%H:%M} - {end:%H:%M}, {pc} (логи вставлены из папки logs)"
    text, said = fill(raw.replace("\r\n", "\n"), a.run, parts, note)
    path.write_bytes((text.replace("\n", "\r\n") if "\r\n" in raw else text).encode("utf-8"))
    print("\n".join(said))
    return 1 if any("НЕ ВСТАВЛЕН" in s for s in said) else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main(sys.argv[1:]))
