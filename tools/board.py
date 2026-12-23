"""Одна плата в одном окне консоли: выбрать порт, загрузить прошивку, смотреть монитор.

  board.cmd          - спросит порт
  board.cmd COM10    - сразу с этим портом

Всё, что напечатала плата, сохраняется в папку logs (в git не попадает).
"""
import codecs
import re
import sys
import time
from datetime import datetime

import flash
from mock_server import Console, import_serial, open_error_text

BAUD = 115200
LOGS = flash.ROOT / "logs"
BOARDS = {0x303A: (flash.S3, "LilyGo"), 0x10C4: (flash.ESP8266, "ESP8266"), 0x1A86: (flash.ESP8266, "ESP8266")}
CHECKS = {
    "leaf": "круг 1: 5-Е, 6-Е", "node4-8266": "круги 1 и 2: 5-Е, 6-Е, 3-Е", "gateway-far": "круг 1: 5-Е, 6-Е",
    "node1": "круг 2: 3-Е", "node3-far": "круг 2: 3-Е",
    "leaf6-8266": "круг 3: 8", "leaf6-8266-sleep": "круг 3: 8, сон", "gateway": "круг 3: 8",
    "selftest": "П", "find-sensor": "П2", "show-gateway": "М, П2", "show-matrix": "М, П2", "show-leaf": "П2", "show-leaf-demo": "П2", "show-node3": "П2",
    "show-node4": "П2", "show-gateway-near": "запас", "show-gateway7": "запас", "show-leaf-sleep": "запас", "show-leaf6": "запас",
    "show-multi2": "сложный показ", "show-multi3": "сложный показ", "show-multi4": "сложный показ", "show-gateway-any": "П2",
    "far-multi2": "показ далеко", "far-multi3": "показ далеко", "far-multi4": "показ далеко", "far-leaf": "показ далеко", "far-matrix": "показ далеко",
    "usb-gateway": "показ по USB", "usb-node3": "показ по USB", "noise": "шум",
}


def firmwares(fqbn):
    """[(имя, пояснение)] для этой платы; плата не опознана (None) - все."""
    return [(n, f"{v[3]} [{CHECKS[n]}]") for n, v in flash.VARIANTS.items() if fqbn in (None, v[1])]


class Stamper:
    """Байты от платы - в текст со временем в начале строк, как в Arduino IDE."""

    def __init__(self, now=datetime.now):
        self.dec = codecs.getincrementaldecoder("utf-8")("replace")
        self.now = now
        self.fresh = True

    def feed(self, data):
        out = []
        for part in self.dec.decode(data).replace("\r", "").splitlines(keepends=True):
            if self.fresh:
                out.append(self.now().strftime("%H:%M:%S.%f")[:-3] + " -> ")
            out.append(part)
            self.fresh = part.endswith("\n")
        return "".join(out)


def key_pressed():
    """Нажатая клавиша маленькой буквой или пустая строка."""
    import msvcrt
    return msvcrt.getwch().lower() if msvcrt.kbhit() else ""


def monitor(port, label, serial, key=key_pressed):
    LOGS.mkdir(exist_ok=True)
    path = LOGS / f"{port} {datetime.now():%Y-%m-%d %H-%M-%S} {label}.log"
    print(f"\n--- монитор {port}. Q - выйти в меню. Запись: logs\\{path.name} ---", flush=True)
    console = Console(sys.stdout)  # выделение мышью останавливает окно, а порт читать надо
    try:
        read_port(port, path, serial, key, lambda text: console.write(text))
    finally:
        console.close()


def read_port(port, path, serial, key, show):
    stamper, last = Stamper(), None
    with open(path, "w", encoding="utf-8") as log:
        while True:
            try:
                with serial.Serial(port, BAUD, timeout=0.1) as s:
                    if hasattr(s, "set_buffer_size"):
                        s.set_buffer_size(rx_size=1 << 20)  # выделение мышью может задержать печать
                    if last:
                        show(f"--- {port} снова на связи ---\n")
                    last = None
                    while True:
                        if key() in ("q", "й"):
                            return
                        text = stamper.feed(s.read(s.in_waiting or 1))
                        if text:
                            log.write(text)
                            log.flush()
                            show(text)
            except (serial.SerialException, OSError) as e:  # RST, кабель вынут или порт занят
                problem = open_error_text(port, e)
                if problem != last:
                    show(f"\n--- {problem} ---\n")
                    last = problem
            for _ in range(5):
                if key() in ("q", "й"):
                    return
                time.sleep(0.1)


def choose_port(serial):
    while True:
        ports = [p for p in serial.tools.list_ports.comports() if p.vid in BOARDS]
        print("\nПодключённые платы:")
        for p in ports:
            print(f"  {p.device} - {BOARDS[p.vid][1]}")
        if not ports:
            print("  нет (проверьте кабель)")
        a = input("Номер порта, например 10 (Enter - обновить список, Q - выход): ").strip().upper()
        if a in ("Q", "Й"):
            return None
        if re.fullmatch(r"(COM)?\d+", a):
            return "COM" + a.removeprefix("COM")


def main(argv):
    serial = import_serial()
    port = argv[0].upper() if argv else None
    if port and not re.fullmatch(r"COM\d+", port):
        print("Порт пишется так: board.cmd COM10")
        return 2
    label = "монитор"
    while True:
        port = port or choose_port(serial)
        if not port:
            return 0
        vid = next((p.vid for p in serial.tools.list_ports.comports() if p.device == port), None)
        fqbn, board = BOARDS.get(vid, (None, "плата не опознана или не подключена"))
        items = firmwares(fqbn)
        print(f"\n=== {port} - {board} ===\nЗагрузить прошивку (монитор откроется сам):")
        for i, (name, note) in enumerate(items, 1):
            print(f"  {i} - {name}: {note}")
        print("Другое:\n  M - монитор порта\n  P - другой порт\n  Q - выход")
        a = input("Выбор: ").strip().upper()
        if a in ("Q", "Й"):
            return 0
        if a in ("P", "З"):
            port = None
        elif a in ("M", "М", "Ь"):  # латинская, русская и та же клавиша в русской раскладке
            monitor(port, label, serial)
        elif a.isdecimal() and 1 <= int(a) <= len(items):
            name = items[int(a) - 1][0]
            if flash.main([name, port]) == 0:
                label = name
                monitor(port, label, serial)
        else:
            print("Нет такого пункта.")


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (KeyboardInterrupt, EOFError):
        sys.exit(0)
