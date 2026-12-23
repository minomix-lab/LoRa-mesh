"""Заглушка сервера сети LoRaMesh: ведёт себя как настоящий сервер для шлюза.

Что умеет:
- POST /uplink   - принять пакеты от шлюза (JSON с байтами в base64), разобрать,
                   отсеять повторы, напечатать замеры по-русски;
- GET  /downlink - отдать шлюзу команды из очереди и принять отчёты
                   «передал в эфир» / «пакет испорчен»;
- веб-панель на http://localhost:8080/ (файлы в папке web) и JSON для неё
  под /api/...;
- выгрузка всех замеров: GET /export.csv (файл для Excel) и GET /export.tsv
  (текст для буфера обмена, кнопка «Скопировать все замеры» на панели);
- журнал дальности: по точкам прогулки, устройствам и путям - RSSI, SNR,
  сколько пакетов дошло из скольких; блок «Дальность» на панели, команда
  point в консоли, GET /range.csv и /range_packets.csv;
- отсев повторов замеров: лист, не получив подтверждения, шлёт те же замеры
  в пакете с новым номером - такие замеры не сохраняются второй раз;
- команды в консоли: cmd, list, cancel, help, quit;
- запасной канал по USB (ключ --serial): шлюз без Wi-Fi шлёт те же
  запросы строками в порт, см. раздел «USB» ниже и tools/README.md.

Только стандартная библиотека Python 3. Формат пакетов - как в
LoRaMesh/src/packet.h и payloads.h (младший байт первым).
Протокол со шлюзом - заметка «Протокол обмена шлюза с сервером»,
подробно - tools/README.md.
"""
import argparse
import base64
import binascii
import bisect
import json
import math
import queue
import random
import re
import socket
import sys
import threading
import time
from collections import deque
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

WEB_DIR = Path(__file__).resolve().parent / "web"
WEB_FILES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
}
MAX_BODY = 64 * 1024     # больше шлюз за раз не пришлёт
MAX_PACKETS = 64         # пакетов в одном запросе /uplink
MAX_DOWNLINK = 4         # команд в одном ответе /downlink: больше шлюз не берёт (Config::downlinkMaxPackets)
MAX_ROWS = 300           # строк замеров в памяти для панели
MAX_LOG = 200            # строк журнала для панели
MAX_ARCHIVE = 100000     # замеров в памяти для выгрузки (/export.csv)
MAX_RANGE = 100000       # пакетов в журнале дальности
MAX_POINTS = 500         # точек прогулки
MAX_SEQ_GAP = 200        # номера пакетов разошлись сильнее - устройство перезапустилось, а не потери
SAME_SAMPLE_GAP = 2      # секунд: замер с теми же значениями ближе по времени - повтор

# Канал, по которому пришёл запрос шлюза.
WIFI, USB = "wifi", "usb"
CHANNEL_TEXT = {WIFI: "Wi-Fi", USB: "USB"}

# ---------------------------------------------------------------- формат пакета

HEADER_SIZE = 7
DATA_FIXED = 8
MAX_PACKET = 255

TYPE_BEACON, TYPE_TIME_REQ, TYPE_DATA, TYPE_ACK, TYPE_COMMAND, TYPE_RESULT, TYPE_USER = range(7)
TYPE_NAMES = {
    TYPE_BEACON: "маяк", TYPE_TIME_REQ: "запрос времени", TYPE_DATA: "замеры",
    TYPE_ACK: "подтверждение", TYPE_COMMAND: "команда", TYPE_RESULT: "результат команды",
    TYPE_USER: "свои данные",
}
ROLE_LEAF, ROLE_NODE, ROLE_GATEWAY = 0, 1, 2
ROLE_NAMES = {ROLE_LEAF: "лист", ROLE_NODE: "сетевой узел", ROLE_GATEWAY: "шлюз"}

FLAG_NEED_ACK = 0x10
FLAG_TIME_EXACT = 0x20
FLAG_LOW_BATTERY = 0x40

BROADCAST = 0xFFFF

# Коды датчиков (заметка «Формат бинарного пакета»):
# код: (название, байт на значение, со знаком, делитель, знаков после запятой, единица)
SENSORS = {
    1: ("температура", 2, True, 100, 2, "°C"),
    2: ("влажность", 2, False, 100, 2, "%"),
    3: ("давление", 2, False, 10, 1, "гПа"),
    4: ("освещённость", 2, False, 1, 0, "лк"),
    5: ("углекислый газ", 2, False, 1, 0, "ppm"),
    6: ("шум", 1, False, 1, 0, "дБ"),
    7: ("напряжение", 2, False, 1000, 3, "В"),
    # 64-127 - коды датчиков разработчика. Эти два - для примеров стенда
    # (StandLeaf, StandNode): новый код сначала вносится в таблицу сервера.
    64: ("влажность почвы", 1, False, 1, 0, "%"),
    65: ("свет", 1, False, 1, 0, "%"),
}

# Коды команд (payloads.h, CommandCode).
CMD_SAMPLE_PERIOD = 1
CMD_SEND_PERIOD = 2
CMD_SENSOR = 3
CMD_SAMPLE_NOW = 4
CMD_STATE = 5
CMD_REBOOT = 6
CMD_NAMES = {
    CMD_SAMPLE_PERIOD: "сменить период замеров",
    CMD_SEND_PERIOD: "сменить период отправки",
    CMD_SENSOR: "включить или выключить датчик",
    CMD_SAMPLE_NOW: "опросить датчики сейчас",
    CMD_STATE: "прислать состояние",
    CMD_REBOOT: "перезагрузиться",
}

# Статус в результате команды (payloads.h, CommandStatus).
STATUS_DONE, STATUS_UNKNOWN, STATUS_BAD_VALUE, STATUS_BUSY = range(4)
STATUS_TEXT = {
    STATUS_DONE: "выполнена",
    STATUS_UNKNOWN: "отклонена: устройство не знает такой команды",
    STATUS_BAD_VALUE: "отклонена: неверное значение",
    STATUS_BUSY: "устройство занято, повторю позже",
}


class PacketError(ValueError):
    """Пакет оборван, испорчен или в нём неизвестный код."""


def put16(v):
    return bytes((v & 0xFF, (v >> 8) & 0xFF))


def get16(b, pos):
    return b[pos] | (b[pos + 1] << 8)


def get32(b, pos):
    return b[pos] | (b[pos + 1] << 8) | (b[pos + 2] << 16) | (b[pos + 3] << 24)


def write_code(code):
    """Код датчика или команды: 0-127 - 1 байт, 128-32767 - 2 байта."""
    if not 0 <= code <= 32767:
        raise ValueError("код должен быть от 0 до 32767")
    if code < 128:
        return bytes((code,))
    return bytes((0x80 | (code >> 8), code & 0xFF))


def read_code(b, pos):
    """Возвращает (код, сколько байт занял)."""
    if pos >= len(b):
        raise PacketError("пакет оборван на коде")
    if b[pos] & 0x80 == 0:
        return b[pos], 1
    if pos + 1 >= len(b):
        raise PacketError("пакет оборван на двухбайтовом коде")
    return ((b[pos] & 0x7F) << 8) | b[pos + 1], 2


def encode_header(net, ptype, role, device, seq, hops, flags=0):
    if not (0 <= hops <= 15) or flags & 0x0F:
        raise ValueError("неверные прыжки или отметки")
    return bytes((net & 0xFF, (role << 4) | ptype)) + put16(device) + put16(seq) + bytes((flags | hops,))


def decode_header(b):
    if len(b) < HEADER_SIZE:
        raise PacketError("пакет короче заголовка")
    ptype = b[1] & 0x0F
    role = (b[1] >> 4) & 0x03
    if ptype == TYPE_BEACON or ptype > TYPE_USER or role > ROLE_GATEWAY or b[1] & 0xC0:
        raise PacketError("неверный вид пакета или роль")
    return {
        "net": b[0], "type": ptype, "role": role,
        "device": get16(b, 2), "seq": get16(b, 4),
        "hops": b[6] & 0x0F, "flags": b[6] & 0xF0,
    }


STATE_REPORT_SIZE = 28  # отчёт «прислать состояние» (commands.h)
ROLE_TEXT = {0: "лист", 1: "сетевой узел", 2: "шлюз"}


def decode_state_report(b):
    """Отчёт о состоянии (ответ на команду 5, LoRaMesh/src/commands.h):
    версия 1, роль 1, заряд мВ 2, работает с 4, перезагрузок 2,
    отправлено 4, потеряно 4, ждёт 2, T_зам 4, T_отпр 4. None - не он."""
    if len(b) != STATE_REPORT_SIZE or b[0] != 1 or b[1] > 2:
        return None
    return {
        "role": b[1], "battery_mv": get16(b, 2), "uptime": get32(b, 4),
        "resets": get16(b, 8), "sent": get32(b, 10), "lost": get32(b, 14),
        "buffered": get16(b, 18), "measure_period": get32(b, 20), "send_period": get32(b, 24),
    }


def state_report_text(r):
    """Отчёт о состоянии одной строкой по-русски."""
    up = r["uptime"]
    parts = [ROLE_TEXT[r["role"]],
             f"заряд {r['battery_mv']} мВ" if r["battery_mv"] else "заряд неизвестен или от сети",
             f"работает {up // 3600} ч {up // 60 % 60} мин {up % 60} с",
             "перезагрузок неизвестно" if r["resets"] == 0xFFFF else f"перезагрузок {r['resets']}"]
    if r["role"] == 0:
        parts += [f"замеров доставлено {r['sent']}", f"потеряно {r['lost']}",
                  f"в памяти {r['buffered']}",
                  f"замер раз в {r['measure_period']} с", f"отправка раз в {r['send_period']} с"]
    else:
        parts += [f"пакетов передано {r['sent']}", f"потеряно {r['lost']}",
                  f"в очереди {r['buffered']}"]
    return ", ".join(parts)


def encode_command(net, role, device, seq, hops, target, cmd_id, ttl_min, code, value=b"", flags=0):
    """Пакет команды, как encodeCommand в payloads.cpp."""
    if len(value) > 255:
        raise ValueError("значение команды длиннее 255 байт")
    body = put16(target) + put16(cmd_id) + bytes((min(max(ttl_min, 0), 255),)) + write_code(code)
    body += bytes((len(value),)) + bytes(value)
    pkt = encode_header(net, TYPE_COMMAND, role, device, seq, hops, flags) + body
    if len(pkt) > MAX_PACKET:
        raise ValueError("команда не влезает в пакет")
    return pkt


# Матрица Дарьи, LoRaMesh/examples/MatrixNode/MatrixProtocol.h.
DEV_COMMANDS = {
    80: "текст", 81: "цвет текста", 82: "эффект", 83: "заливка",
    84: "яркость", 85: "шаг строки, мс", 86: "диагностика", 87: "смена разводки",
}
MODES = ("бегущая строка", "радуга", "проверка RGB", "заливка")


def custom_value(device, code, text, hex_value, *, raw=False):
    if type(device) is not int or not 1 <= device < BROADCAST:
        raise ValueError("укажите одно устройство от 1 до 65534")
    if type(code) is not int or not 64 <= code <= 32767:
        raise ValueError("код разработчика от 64 до 32767")
    if text is not None and hex_value is not None:
        raise ValueError("передайте либо text, либо hex")
    if text is not None:
        if not isinstance(text, str):
            raise ValueError("text должен быть строкой")
        payload = text.encode("utf-8")
    else:
        if hex_value is not None and not isinstance(hex_value, str):
            raise ValueError("hex должен быть строкой")
        try:
            payload = bytes.fromhex(hex_value or "")
        except ValueError:
            raise ValueError("в hex нужны пары шестнадцатеричных цифр") from None
    if len(payload) > 240:
        raise ValueError("значение длиннее 240 байт")
    if code not in DEV_COMMANDS or raw:
        return payload, f"код {code} ({len(payload)} байт)"

    name = "матрица: " + DEV_COMMANDS[code]
    if code == 80:
        if not payload or any(b < 32 or b == 127 for b in payload):
            raise ValueError("нужна одна строка от 1 до 240 байт")
        return payload, f"{name} «{payload.decode('utf-8')}»"
    if len(payload) != {81: 3, 82: 1, 83: 3, 84: 1, 85: 2, 86: 0, 87: 0}[code]:
        raise ValueError(f"{name} - неверная длина значения")
    if code in (81, 83):
        name += " #" + payload.hex().upper()
    elif code in (82, 84, 85):
        number = int.from_bytes(payload, "little")
        lo, hi = {82: (0, 2), 84: (1, 40), 85: (20, 1000)}[code]
        if not lo <= number <= hi:
            raise ValueError(f"{name} - значение от {lo} до {hi}")
        name += " " + (MODES[number] if code == 82 else str(number))
    return payload, name


def matrix_reply(code, b):
    if code == 86:
        if len(b) == 7 and b[0] == ord("S") and b[4] <= 1:
            return (f"GPIO{b[1]}, светодиодов {get16(b, 2)}, RMT "
                    f"{'включён' if b[4] else 'выключен'}, максимум пикселей {get16(b, 5)}")
    elif (11 <= len(b) <= 32 and b[0] == ord("M") and b[1] < len(MODES)
          and len(b) - 11 <= b[10] <= 240 and b[9] < 16 and 1 <= b[8] <= 40):
        try:
            preview = b[11:].decode("utf-8")
        except UnicodeDecodeError:
            return None
        if len(b) - 11 < b[10]:
            preview += "..."
        mode = MODES[b[1]]
        if b[1] == 3:
            mode = "заливка #" + b[5:8].hex().upper() if any(b[5:8]) else "погашена"
        return (f"{mode}, цвет #{b[2:5].hex().upper()}, яркость {b[8]}/255, "
                f"разводка {b[9]}, текст «{preview}» ({b[10]} байт)")
    return None


def is_no_value(raw, width):
    """Отметка «нет значения» (датчик не ответил, В-19): все байты значения
    равны 0xFF (packet.h, noValueRaw)."""
    return raw == (1 << (8 * width)) - 1


def sensor_value(code, raw):
    """Сырое значение -> (число, текст по-русски); «нет значения» -> (None, ...)."""
    name, width, signed, div, digits, unit = SENSORS[code]
    if is_no_value(raw, width):
        return None, f"{name} нет значения"
    if signed and raw >= 1 << (8 * width - 1):
        raw -= 1 << (8 * width)
    value = raw / div
    text = f"{value:.{digits}f}".replace(".", ",")
    return value, f"{name} {text} {unit}"


def decode_data(b):
    """Разбор пакета замеров. Возвращает словарь; при ошибке - PacketError."""
    h = decode_header(b)
    if h["type"] != TYPE_DATA:
        raise PacketError("это не пакет замеров")
    if len(b) < HEADER_SIZE + DATA_FIXED:
        raise PacketError("пакет замеров оборван")
    p = HEADER_SIZE
    out = {
        "header": h, "battery": b[p], "first_time": get32(b, p + 1),
        "period": b[p + 5] * 10, "samples": b[p + 6], "sensors": [],
    }
    count = b[p + 7]
    pos = HEADER_SIZE + DATA_FIXED
    for _ in range(count):
        code, n = read_code(b, pos)
        pos += n
        if code not in SENSORS:
            raise PacketError(f"неизвестный код датчика {code}, дальше разобрать нельзя")
        width = SENSORS[code][1]
        if pos + out["samples"] * width > len(b):
            raise PacketError("пакет замеров оборван")
        raws = []
        for _ in range(out["samples"]):
            raws.append(int.from_bytes(b[pos:pos + width], "little"))
            pos += width
        out["sensors"].append((code, raws))
    if pos != len(b):
        raise PacketError("лишние байты в конце пакета")
    return out


def decode_result(b):
    """Разбор результата команды."""
    h = decode_header(b)
    if h["type"] != TYPE_RESULT:
        raise PacketError("это не результат команды")
    if len(b) < HEADER_SIZE + 4:
        raise PacketError("результат команды оборван")
    p = HEADER_SIZE
    status = b[p + 2]
    if status > STATUS_BUSY:
        raise PacketError("неизвестный статус результата")
    if HEADER_SIZE + 4 + b[p + 3] != len(b):
        raise PacketError("длина результата не сходится")
    return {"header": h, "id": get16(b, p), "status": status, "data": bytes(b[p + 4:])}


def battery_text(level):
    if level == 0:
        return "питание от сети"
    if level == 255:
        return "заряд неизвестен"
    return f"заряд {round(level * 100 / 254)} %"


def parse_time(text, fallback):
    """ISO-время от шлюза ("2026-12-18T10:05:00Z") -> секунды UNIX."""
    if not isinstance(text, str):
        return fallback
    try:
        dt = datetime.fromisoformat(text.strip().replace("Z", "+00:00"))
    except ValueError:
        return fallback
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    t = dt.timestamp()
    # Шлюз шлёт UNIX-время в 32 битах; год 1 или 9999 ронял печать времени.
    return t if 0 <= t < 2**32 else fallback


def clock(t):
    return datetime.fromtimestamp(t).strftime("%H:%M:%S")


def stamp(t):
    return datetime.fromtimestamp(t).strftime("%d.%m %H:%M:%S")


# ---------------------------------------------------------------- состояние сервера

SILENT_GATEWAY = 40  # с: шлюз столько не спрашивал команды (обычно раз в 5-30 с) - выключен, команды идут через другой

WAITING, SENT, DONE, REJECTED, CANCELLED = "waiting", "sent", "done", "rejected", "cancelled"
STATE_TEXT = {
    WAITING: "ждёт", SENT: "отправлена шлюзом", DONE: "выполнена",
    REJECTED: "отклонена", CANCELLED: "отменена",
}


class MockServer:
    """Вся логика без сети: удобно проверять. Время - параметр now (секунды)."""

    def __init__(self, net=1, hops=4, retry=1800, dedup=1800, poll=30,
                 server_device=0, first_id=None, out=print):
        self.net = net
        self.hops = hops
        self.retry = retry
        self.dedup = dedup
        self.poll = poll
        self.server_device = server_device
        self.out = out
        self.lock = threading.RLock()
        self.seen = {}                # (устройство, номер пакета) -> когда принят
        self.rows = deque(maxlen=MAX_ROWS)
        self.archive = deque(maxlen=MAX_ARCHIVE)  # все замеры для выгрузки
        self.sample_times = {}        # (устройство, значения) -> времена замеров
        # Журнал дальности (ДЛ1): каждый новый пакет и точки, где стоял человек.
        self.range_log = deque(maxlen=MAX_RANGE)
        self.points = [(0.0, "до первой точки")]  # (с какого времени, название)
        self.log = deque(maxlen=MAX_LOG)
        self.commands = {}            # номер команды -> описание
        self.next_id = first_id if first_id is not None else random.randint(1, 60000)
        self.seq = random.randint(0, 0xFFFF)
        self.last_poll = None
        self.last_uplink = None
        self.channel = None           # канал последнего обращения шлюза (WIFI или USB)
        # D4: шлюз после перезапуска (restarted=1) не помнит соседей-листов
        # и выбросил бы команду листу (Н-12). Поэтому команды листу через
        # него придерживаются, пока от листа не придёт пакет через этот шлюз.
        self.restarts = {}            # шлюз -> когда перезапустился
        self.heard = {}               # шлюз -> устройства, чьи пакеты он принёс после перезапуска
        self.leaves = set()           # устройства, приславшие пакет с ролью «лист»
        # Шлюзов несколько: команда идёт через тот, который принёс последний
        # новый пакет устройства. До других может быть дальше H_нач прыжков, и
        # команда каждый раз терялась бы по дороге.
        self.via = {}                 # устройство -> шлюз
        self.polls = {}               # шлюз -> когда он последний раз спрашивал команды
        self.stats = {"packets": 0, "duplicates": 0, "bad": 0, "sample_duplicates": 0}

    def say(self, text, now):
        with self.lock:  # журнал читает панель из другого потока
            self.log.append({"time": stamp(now), "text": text})
        self.out(text)

    # ---------- приём пакетов

    def uplink(self, body, now, channel=WIFI):
        """body - разобранный JSON запроса. Возвращает (код HTTP, ответ)."""
        if not isinstance(body, dict) or not isinstance(body.get("packets"), list):
            return 400, {"error": "нужен объект с полем packets (список)"}
        packets = body["packets"]
        if len(packets) > MAX_PACKETS:
            return 400, {"error": f"больше {MAX_PACKETS} пакетов за раз"}
        gateway = body.get("gateway", "?")
        if not isinstance(gateway, int) or isinstance(gateway, bool):
            gateway = "?"
        result = {"accepted": 0, "duplicates": 0, "bad": 0}
        with self.lock:
            self.last_uplink = now
            self.channel = channel
            self.forget_old(now)
            for item in packets:
                kind = self.uplink_one(item, gateway, now, channel)
                result[kind] += 1
                self.stats["packets" if kind == "accepted" else kind] += 1
        return 200, result

    def forget_old(self, now):
        for key in [k for k, t in self.seen.items() if now - t > self.dedup]:
            del self.seen[key]

    def uplink_one(self, item, gateway, now, channel=WIFI):
        if not isinstance(item, dict) or not isinstance(item.get("data"), str):
            self.say(f"шлюз {gateway}: пакет без поля data, пропущен", now)
            return "bad"
        try:
            raw = base64.b64decode(item["data"], validate=True)
        except (binascii.Error, ValueError):
            self.say(f"шлюз {gateway}: data - не base64, пакет пропущен", now)
            return "bad"
        received = parse_time(item.get("received_at"), now)
        rssi = item.get("rssi")
        snr = item.get("snr")
        try:
            if not 0 < len(raw) <= MAX_PACKET:
                raise PacketError("неверная длина пакета")
            h = decode_header(raw)
        except PacketError as e:
            self.say(f"шлюз {gateway}: испорченный пакет ({e}): {raw.hex(' ')}", now)
            return "bad"
        self.heard.setdefault(gateway, set()).add(h["device"])
        if h["role"] == ROLE_LEAF:
            self.leaves.add(h["device"])
        else:
            self.leaves.discard(h["device"])
        key = (h["device"], h["seq"])
        if key in self.seen:
            self.say(f"устройство {h['device']}, пакет {h['seq']}: повтор, отброшен", now)
            return "duplicates"
        try:
            if h["type"] == TYPE_DATA:
                self.show_data(decode_data(raw), received, rssi, snr, now, channel)
            elif h["type"] == TYPE_RESULT:
                self.show_result(decode_result(raw), now)
            else:
                self.say(f"устройство {h['device']}, пакет {h['seq']}: "
                         f"{TYPE_NAMES[h['type']]}, {len(raw)} байт: {raw.hex(' ')}", now)
        except PacketError as e:
            self.say(f"устройство {h['device']}, пакет {h['seq']}: не разобран ({e})", now)
            return "bad"
        self.seen[key] = now
        self.via[h["device"]] = gateway
        self.range_log.append({
            "t": received, "device": h["device"], "leaf": h["role"] == ROLE_LEAF, "seq": h["seq"],
            "gateway": gateway, "via": max(0, self.hops - h["hops"]),
            "rssi": signal_number(rssi), "snr": signal_number(snr),
        })
        return "accepted"

    def show_data(self, d, received, rssi, snr, now, channel=WIFI):
        h = d["header"]
        exact = bool(h["flags"] & FLAG_TIME_EXACT)
        # Нет точного времени - в пакете «сколько секунд назад» (протокол, п. 4).
        first = d["first_time"] if exact else received - d["first_time"]
        if first < 0:
            raise PacketError("время замера раньше начала отсчёта UNIX")
        parts = []
        repeats = 0
        for i in range(d["samples"]):
            t = first + i * d["period"]
            # Сырые значения вместе с кодами: «нет значения» (0xFF...) тоже
            # входит, поэтому замеры совпадают, только если совпало всё.
            raw_key = tuple((code, raws[i]) for code, raws in d["sensors"])
            if self.is_repeat(h["device"], raw_key, t):
                repeats += 1
                continue
            values = []
            numbers = []
            for code, raws in d["sensors"]:
                number, text = sensor_value(code, raws[i])
                values.append(text)
                numbers.append((code, number))
            parts.append(", ".join(values) + f" ({clock(t)})")
            self.rows.append({
                "device": h["device"], "seq": h["seq"], "time": stamp(t),
                "exact": exact, "values": values, "rssi": rssi, "snr": snr,
                "battery": battery_text(d["battery"]),
                "source": CHANNEL_TEXT[channel],
            })
            self.archive.append({
                "device": h["device"], "seq": h["seq"], "t": t, "exact": exact,
                "values": numbers, "battery": d["battery"], "rssi": rssi, "snr": snr,
                "channel": channel, "received": received,
            })
        self.stats["sample_duplicates"] += repeats
        signal = f", RSSI {rssi}" if rssi is not None else ""
        note = "" if exact else ", время примерное"
        note += ", через USB" if channel == USB else ""
        low = ", батарея садится" if h["flags"] & FLAG_LOW_BATTERY else ""
        head = (f"устройство {h['device']}, пакет {h['seq']} "
                f"({battery_text(d['battery'])}{low}{signal}{note}): ")
        if parts:
            body = "; ".join(parts)
        else:
            body = "новых замеров нет" if repeats else "без замеров"
        tail = f" (повторов замеров: {repeats})" if repeats else ""
        self.say(head + body + tail, now)

    def is_repeat(self, device, raw_key, t):
        """Тот же замер уже сохранён? Лист, не дождавшись подтверждения, шлёт
        прежние замеры заново в пакете с новым номером; время у замеров без
        точных часов в копиях расходится на секунду-другую. Повтор - то же
        устройство, те же значения всех датчиков и время в пределах
        SAME_SAMPLE_GAP секунд. Новый замер запоминается."""
        key = (device, raw_key)
        times = self.sample_times.setdefault(key, [])
        if any(abs(t - old) <= SAME_SAMPLE_GAP for old in times):
            return True
        times.append(t)
        if len(self.sample_times) > 2 * MAX_ARCHIVE:
            self.sample_times = {key: times}  # память не растёт без конца
        return False

    def show_result(self, r, now):
        h = r["header"]
        cmd = self.commands.get(r["id"])
        text = f"устройство {h['device']}: команда {r['id']} {STATUS_TEXT[r['status']]}"
        if cmd and (cmd["device"] not in (h["device"], BROADCAST) or h["net"] != self.net):
            self.say(f"ответ на команду {r['id']} из другой сети или от другого устройства, пропущен", now)
            return
        code = cmd["code"] if cmd else None
        report = decode_state_report(r["data"]) if code == CMD_STATE else None
        reply = state_report_text(report) if report else r["data"].hex(" ")
        if code in DEV_COMMANDS and r["data"] and r["status"] == STATUS_DONE:
            reply = matrix_reply(code, r["data"]) or ("неизвестный формат: " + reply)
        if reply:
            text += f", {'состояние' if report else 'данные'}: {reply}"
        # Счётчик прыжков начинается с H_нач, каждая переславшая плата вычитает 1.
        relays = max(0, self.hops - h["hops"])
        route = "ответ напрямую" if relays == 0 else f"пересылок ответа: {relays}"
        text += f"; {route}"
        if cmd is None:
            text += " (сервер такую не отправлял)"
        elif cmd["state"] in (WAITING, SENT):
            if reply:
                cmd["reply"] = reply
            cmd["route"] = route
            if r["status"] == STATUS_BUSY:
                cmd["note"] = "устройство занято, повтор по расписанию"
            else:
                cmd["state"] = DONE if r["status"] == STATUS_DONE else REJECTED
                cmd["note"] = "" if r["status"] == STATUS_DONE else STATUS_TEXT[r["status"]]
                cmd["finished"] = now
        self.say(text, now)

    # ---------- очередь команд

    def queue_command(self, device, kind, now, value=None, code=None, on=None,
                      *, text=None, hex_value=None, raw=False):
        """Поставить команду в очередь. Возвращает номер команды.
        kind: period, measure, sensor, poll, status, reboot, custom."""
        if not isinstance(device, int) or not 0 <= device <= 0xFFFF:
            raise ValueError("номер устройства от 0 до 65535 (65535 - всем)")
        if kind in ("period", "measure"):
            if not isinstance(value, int) or not 1 <= value <= 0xFFFFFFFF:
                raise ValueError("период - целое число секунд больше 0")
            ccode = CMD_SEND_PERIOD if kind == "period" else CMD_SAMPLE_PERIOD
            # 2 байта, если влезает (как в проверках payloads), иначе 4.
            payload = value.to_bytes(2 if value <= 0xFFFF else 4, "little")
            desc = f"{CMD_NAMES[ccode]}: {value} с"
        elif kind == "sensor":
            if not isinstance(code, int) or not 0 <= code <= 32767:
                raise ValueError("код датчика от 0 до 32767")
            if not isinstance(on, bool):
                raise ValueError("нужно on или off")
            ccode = CMD_SENSOR
            payload = write_code(code) + bytes((1 if on else 0,))
            name = f" ({SENSORS[code][0]})" if code in SENSORS else ""
            desc = f"{'включить' if on else 'выключить'} датчик {code}{name}"
        elif kind == "custom":
            ccode = code
            payload, desc = custom_value(device, code, text, hex_value, raw=raw)
        elif kind == "poll":
            ccode, payload, desc = CMD_SAMPLE_NOW, b"", CMD_NAMES[CMD_SAMPLE_NOW]
        elif kind == "status":
            ccode, payload, desc = CMD_STATE, b"", CMD_NAMES[CMD_STATE]
        elif kind == "reboot":
            ccode, payload, desc = CMD_REBOOT, b"", CMD_NAMES[CMD_REBOOT]
        else:
            raise ValueError(f"неизвестная команда {kind}")
        with self.lock:
            cmd_id = self.take_id()
            # Настройка с тем же смыслом заменяет старую: иначе повтор старой
            # команды пришёл бы позже новой и вернул прежнее значение.
            if kind in ("period", "measure", "sensor"):
                same = payload[:-1] if kind == "sensor" else b""
                for old in self.commands.values():
                    if (old["state"] in (WAITING, SENT) and old["device"] == device and old["code"] == ccode
                            and (kind != "sensor" or old["value"][:-1] == same)):
                        old.update(state=CANCELLED, finished=now, note=f"заменена командой {cmd_id}")
                        self.say(f"команда {old['id']} заменена командой {cmd_id}", now)
            self.commands[cmd_id] = {
                "id": cmd_id, "device": device, "code": ccode, "value": payload,
                "text": desc, "state": WAITING, "created": now, "handed": None,
                "tries": 0, "note": "", "reply": "", "finished": None,
            }
            self.say(f"команда {cmd_id} устройству {device}: {desc} - в очереди", now)
        return cmd_id

    def take_id(self):
        for _ in range(0x10000):
            cmd_id = self.next_id
            self.next_id = self.next_id % 0xFFFF + 1  # 1..65535, 0 не используем
            if cmd_id not in self.commands:
                return cmd_id
        raise ValueError("нет свободных номеров команд")

    def cancel(self, cmd_id, now):
        with self.lock:
            cmd = self.commands.get(cmd_id)
            if cmd is None or cmd["state"] not in (WAITING, SENT):
                return False
            cmd["state"] = CANCELLED
            cmd["finished"] = now
            self.say(f"команда {cmd_id} отменена", now)
            return True

    def downlink(self, reports, now, channel=WIFI, gateway=None, restarted=False):
        """Отчёты шлюза [(номер, "sent"|"rejected")] и выдача команд.
        restarted - шлюз только что включился: его команды без результата
        выдаются снова (D4). Возвращает {"packets": [{"id":..., "data": base64}]}."""
        with self.lock:
            self.last_poll = now
            self.polls[gateway] = now
            self.channel = channel
            if restarted:
                self.restarts[gateway] = now
                self.heard[gateway] = set()
                again = [c for c in self.commands.values() if c["state"] in (WAITING, SENT)
                         and c["handed"] is not None and c.get("gateway") == gateway]
                self.say(f"шлюз {gateway} перезапустился"
                         + (f": команды без результата ({', '.join(str(c['id']) for c in again)}) выдам снова"
                            if again else ""), now)
                for c in again:
                    c["handed"] = None
                    c["after_restart"] = gateway
            for cmd_id, status in reports:
                cmd = self.commands.get(cmd_id)
                if cmd is None or cmd["state"] not in (WAITING, SENT):
                    continue
                if status == "sent":
                    cmd["state"] = SENT
                    self.say(f"шлюз передал в эфир команду {cmd_id}", now)
                elif status == "rejected":
                    cmd["state"] = REJECTED
                    cmd["note"] = "шлюз отклонил пакет как испорченный"
                    cmd["finished"] = now
                    self.say(f"шлюз отклонил команду {cmd_id}: пакет испорчен", now)
            packets = []
            for cmd in self.commands.values():
                if len(packets) >= MAX_DOWNLINK:
                    break  # остальные - в следующем опросе, а не через t_хран
                if cmd["state"] not in (WAITING, SENT):
                    continue
                if cmd["handed"] is not None and now - cmd["handed"] < self.retry:
                    continue
                if self.hold(cmd, gateway, now):
                    continue
                packets.append({"id": cmd["id"], "data": base64.b64encode(self.build(cmd)).decode()})
                lost_in = cmd.pop("after_restart", None)
                if lost_in is not None:
                    self.say(f"шлюз {lost_in} перезапустился - повторяю команду {cmd['id']} "
                             f"(попытка {cmd['tries'] + 1})", now)
                    cmd["state"] = WAITING
                elif cmd["handed"] is not None:
                    self.say(f"команда {cmd['id']}: результата нет, повторяю (попытка {cmd['tries'] + 1})", now)
                    cmd["state"] = WAITING
                cmd["handed"] = now
                cmd["gateway"] = gateway
                cmd["tries"] += 1
            return {"packets": packets}

    def hold(self, cmd, gateway, now):
        """Не отдавать команду этому шлюзу: устройство слышно через другой
        работающий шлюз, или этот недавно (меньше t_хран назад)
        перезапустился и ещё не приносил пакетов этого листа."""
        owner = cmd.get("after_restart", gateway)
        via = self.via.get(cmd["device"])
        if via is not None and now - self.polls.get(via, -math.inf) < SILENT_GATEWAY:
            if via != gateway:
                return True
        elif owner != gateway and now - self.restarts.get(owner, 0) < self.retry:
            return True  # пропала в ящике того шлюза - t_хран ждёт его, потом выдаётся любому
        since = self.restarts.get(gateway)
        device = cmd["device"]
        return (since is not None and now - since < self.retry and device in self.leaves
                and device not in self.heard.get(gateway, ()))

    def build(self, cmd):
        # Каждой выдаче - новый номер пакета, номер команды прежний:
        # устройство узнает повтор по номеру команды и не выполнит её дважды.
        self.seq = (self.seq + 1) & 0xFFFF
        ttl = max(5, min(255, round(self.retry / 60)))  # срок хранения в ящике, минуты
        return encode_command(self.net, ROLE_GATEWAY, self.server_device, self.seq, self.hops,
                              cmd["device"], cmd["id"], ttl, cmd["code"], cmd["value"])

    # ---------- для панели и консоли

    def state(self, now):
        with self.lock:
            ago = None if self.last_poll is None else max(0, int(now - self.last_poll))
            up = None if self.last_uplink is None else max(0, int(now - self.last_uplink))
            commands = []
            for cmd in sorted(self.commands.values(), key=lambda c: c["created"], reverse=True):
                state_text = STATE_TEXT[cmd["state"]]
                if cmd["state"] == WAITING and cmd["handed"] is not None:
                    state_text += " (выдана шлюзу)"
                commands.append({
                    "id": cmd["id"], "device": cmd["device"], "text": cmd["text"], "code": cmd["code"],
                    "state": cmd["state"], "state_text": state_text, "tries": cmd["tries"],
                    "note": cmd["note"], "reply": cmd["reply"], "route": cmd.get("route", ""), "created": stamp(cmd["created"]),
                })
            return {
                "gateway": {
                    "online": ago is not None and ago <= 2 * self.poll,
                    "last_poll_ago": ago, "last_uplink_ago": up, "poll_period": self.poll,
                    "numbers": sorted(g for g, t in self.polls.items() if isinstance(g, int) and now - t <= 2 * self.poll),
                    "channel": None if self.channel is None else CHANNEL_TEXT[self.channel],
                },
                "measurements": list(reversed(self.rows)),
                "commands": commands,
                "log": list(reversed(self.log)),
                "stats": dict(self.stats, stored=len(self.archive)),
                "sensors": {str(k): v[0] for k, v in SENSORS.items()},
            }

    def list_text(self):
        with self.lock:
            if not self.commands:
                return "очередь команд пуста"
            lines = []
            for cmd in sorted(self.commands.values(), key=lambda c: c["id"]):
                extra = f", {cmd['note']}" if cmd["note"] else ""
                lines.append(f"  {cmd['id']}: устройство {cmd['device']}, {cmd['text']} - "
                             f"{STATE_TEXT[cmd['state']]}, выдано шлюзу {cmd['tries']} раз{extra}")
            return "\n".join(lines)

    # ---------- журнал дальности (ДЛ1)

    def add_point(self, name, now):
        """Человек встал на новую точку: дальше пакеты считаются в неё."""
        name = " ".join(name.split()) if isinstance(name, str) else ""
        if not 0 < len(name) <= 60:
            raise ValueError("название точки - от 1 до 60 знаков")
        with self.lock:
            if len(self.points) > MAX_POINTS:
                raise ValueError(f"точек уже {MAX_POINTS}")
            self.points.append((now, name))
            self.say(f"дальность: точка «{name}»", now)

    def range_groups(self):
        """Сводка: список словарей - точка, устройство, путь (шлюз и сколько
        узлов передали пакет дальше), RSSI и SNR у шлюза, дошло и потеряно.

        Потери считаются по номерам пакетов и только у листов: лист даёт номер
        каждому своему пакету, а повтор попытки идёт с тем же номером. У узлов
        номера тратятся и на подтверждения, до сервера они не идут. Когда
        отправлен потерянный пакет, неизвестно - считаем, что между двумя
        дошедшими они шли равномерно. Пакеты, потерянные после последнего
        дошедшего, сервер не видит, пока не придёт следующий."""
        with self.lock:
            log, points = list(self.range_log), list(self.points)
        starts = [t for t, _ in points]

        def point_at(t):
            return max(bisect.bisect_right(starts, t) - 1, 0)

        paths, got, lost, last = {}, {}, {}, {}
        for r in log:
            place, dev = point_at(r["t"]), r["device"]
            paths.setdefault((place, dev, str(r["gateway"]), r["via"]), []).append(r)
            if not r["leaf"]:
                continue
            got[place, dev] = got.get((place, dev), 0) + 1
            prev = last.get(dev)
            gap = (r["seq"] - prev["seq"]) & 0xFFFF if prev else 1
            if gap >= 0x8000 and 0x10000 - gap <= MAX_SEQ_GAP:
                # Опоздавший пакет: раньше посчитан потерянным.
                missing = prev["missing"].pop(r["seq"], None)
                if missing is not None:
                    lost[missing, dev] -= 1
                continue
            missing = prev["missing"] if prev else {}
            if 1 < gap <= MAX_SEQ_GAP:
                for k in range(1, gap):
                    where = point_at(prev["t"] + (r["t"] - prev["t"]) * k / gap)
                    lost[where, dev] = lost.get((where, dev), 0) + 1
                    missing[(prev["seq"] + k) & 0xFFFF] = where
            elif gap > MAX_SEQ_GAP:
                missing = {}
            while len(missing) > MAX_SEQ_GAP:
                missing.pop(next(iter(missing)))
            last[dev] = {"seq": r["seq"], "t": r["t"], "missing": missing}

        def numbers(items, field):
            v = [i[field] for i in items if i[field] is not None]
            return (sum(v) / len(v), min(v), max(v)) if v else None

        # Точка, где не дошло ничего, тоже должна быть в таблице.
        for (place, dev), n in lost.items():
            if n > 0 and not got.get((place, dev)):
                paths[place, dev, "", -1] = []
        out = []
        for (place, dev, gateway, via), items in sorted(paths.items()):
            ok, bad = got.get((place, dev), 0), lost.get((place, dev), 0)
            out.append({
                "point": points[place][1], "device": dev, "gateway": gateway,
                "path": "не дошло ничего" if via < 0 else "напрямую" if via == 0 else f"через {via} уз.",
                "packets": len(items), "rssi": numbers(items, "rssi"), "snr": numbers(items, "snr"),
                "delivered": ok, "sent": ok + bad,
                "percent": round(100 * ok / (ok + bad)) if ok + bad else None,
                "first": min((i["t"] for i in items), default=None),
                "last": max((i["t"] for i in items), default=None),
            })
        return out

    def range_table(self):
        header = ["Точка", "Устройство", "Шлюз", "Путь", "Пакетов этим путём", "RSSI средний", "RSSI худший",
                  "RSSI лучший", "SNR средний", "SNR худший", "Дошло всего", "Отправлено", "Доставлено, %",
                  "Первый пакет", "Последний пакет"]
        rows = []
        for g in self.range_groups():
            rssi, snr = g["rssi"], g["snr"]
            leaf = g["percent"] is not None
            rows.append([
                g["point"], str(g["device"]), g["gateway"], g["path"], str(g["packets"]),
                number_cell(round(rssi[0], 1)) if rssi else "", number_cell(rssi[1]) if rssi else "",
                number_cell(rssi[2]) if rssi else "",
                number_cell(round(snr[0], 1)) if snr else "", number_cell(snr[1]) if snr else "",
                str(g["delivered"]) if leaf else "", str(g["sent"]) if leaf else "",
                str(g["percent"]) if leaf else "",
                "" if g["first"] is None else iso_local(g["first"]),
                "" if g["last"] is None else iso_local(g["last"]),
            ])
        return header, rows

    def range_packets_table(self):
        with self.lock:
            log, points = list(self.range_log), list(self.points)
        starts = [t for t, _ in points]
        header = ["Время приёма", "Точка", "Устройство", "Пакет", "Шлюз", "Передали узлов", "RSSI", "SNR"]
        return header, [[iso_local(r["t"]), points[max(bisect.bisect_right(starts, r["t"]) - 1, 0)][1],
                         str(r["device"]), str(r["seq"]), str(r["gateway"]), str(r["via"]),
                         number_cell(r["rssi"]), number_cell(r["snr"])] for r in log]

    # ---------- выгрузка замеров (/export.csv, /export.tsv)

    def export_table(self):
        """Все сохранённые замеры таблицей: (заголовок, строки), ячейки - текст.
        Каждый датчик - свой столбец (только встречавшиеся), «нет значения» -
        пустая ячейка. Дробные числа - с запятой (русский Excel)."""
        with self.lock:
            items = list(self.archive)
        codes = sorted({code for it in items for code, _ in it["values"]})
        header = ["Устройство", "Пакет", "Время замера", "Время примерное"]
        header += [f"{SENSORS[c][0]}, {SENSORS[c][5]}" for c in codes]
        header += ["Заряд, %", "RSSI", "SNR", "Канал", "Время приёма"]
        rows = []
        for it in items:
            values = dict(it["values"])
            row = [str(it["device"]), str(it["seq"]), iso_local(it["t"]),
                   "" if it["exact"] else "да"]
            for c in codes:
                v = values.get(c)
                row.append("" if v is None else f"{v:.{SENSORS[c][4]}f}".replace(".", ","))
            row += [battery_cell(it["battery"]), number_cell(it["rssi"]), number_cell(it["snr"]),
                    CHANNEL_TEXT[it["channel"]], iso_local(it["received"])]
            rows.append(row)
        return header, rows


def signal_number(v):
    """RSSI или SNR из запроса шлюза; не число - None."""
    ok = isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v)
    return v if ok else None


def iso_local(t):
    """Время по часам компьютера: 2026-12-18 13:00:00 (Excel понимает как дату)."""
    return datetime.fromtimestamp(t).strftime("%Y-%m-%d %H:%M:%S")


def battery_cell(level):
    if level == 0:
        return "от сети"
    if level == 255:
        return ""
    return str(round(level * 100 / 254))


def number_cell(v):
    """RSSI и SNR от шлюза: число -> текст с запятой, иначе пусто."""
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        return ""
    return str(v).replace(".", ",")


def table_csv(header, rows):
    """CSV для Excel: UTF-8 с BOM (иначе русские буквы ломаются), разделитель
    «;» (в русском Excel запятая - десятичный знак), перевод строки \\r\\n."""
    def esc(cell):
        if any(ch in cell for ch in ';"\r\n'):
            return '"' + cell.replace('"', '""') + '"'
        return cell
    lines = [";".join(esc(c) for c in row) for row in [header] + rows]
    return ("\ufeff" + "\r\n".join(lines) + "\r\n").encode("utf-8")


def table_tsv(header, rows):
    """Текст через табуляцию - вставляется в Excel и таблицы Obsidian."""
    def clean(cell):
        return cell.replace("\t", " ").replace("\r", " ").replace("\n", " ")
    lines = ["\t".join(clean(c) for c in row) for row in [header] + rows]
    return ("\r\n".join(lines) + "\r\n").encode("utf-8")


# ---------------------------------------------------------------- HTTP

def parse_reports_query(query):
    """?sent=17,18&rejected=19 -> [(17,"sent"), (18,"sent"), (19,"rejected")]."""
    reports = []
    q = parse_qs(query)
    for status in ("sent", "rejected"):
        for part in ",".join(q.get(status, [])).split(","):
            part = part.strip()
            if part:
                reports.append((int(part), status))
    return reports


def parse_reports_json(body):
    """{"reports":[{"id":17,"status":"sent"}]} -> [(17,"sent")]."""
    if not isinstance(body, dict):
        raise ValueError("нужен объект JSON")
    items = body.get("reports", [])
    if not isinstance(items, list):
        raise ValueError("reports - список")
    reports = []
    for it in items:
        if (not isinstance(it, dict) or not isinstance(it.get("id"), int)
                or it.get("status") not in ("sent", "rejected")):
            raise ValueError("отчёт: {\"id\": число, \"status\": \"sent\" или \"rejected\"}")
        reports.append((it["id"], it["status"]))
    return reports


class ContentTypeError(Exception):
    """Запрос не в формате JSON (ответ 415)."""


# Общая обработка запросов шлюза: её вызывают и HTTP, и канал USB,
# поэтому логика одна. Возвращают (код HTTP, ответ JSON).

def parse_json_text(data):
    """Текст или байты -> JSON; ValueError, если это не JSON."""
    try:
        if isinstance(data, bytes):
            data = data.decode("utf-8")
        return json.loads(data)
    except (UnicodeDecodeError, json.JSONDecodeError, RecursionError):
        raise ValueError("тело запроса - не JSON") from None


def process_uplink(core, data, now, channel=WIFI):
    """POST /uplink: data - тело запроса (текст или байты)."""
    try:
        body = parse_json_text(data)
    except ValueError as e:
        return 400, {"error": str(e)}
    return core.uplink(body, now, channel)


def process_downlink_get(core, path_and_query, now, channel=WIFI):
    """GET /downlink?...: path_and_query - адрес с параметрами."""
    url = urlsplit(path_and_query)
    if url.path != "/downlink":
        return 404, {"error": "неизвестный адрес"}
    try:
        reports = parse_reports_query(url.query)
    except ValueError:
        return 400, {"error": "sent и rejected - номера через запятую"}
    q = parse_qs(url.query)
    try:
        gateway = int(q.get("gateway", [""])[0])
    except ValueError:
        gateway = "?"
    restarted = q.get("restarted", ["0"])[0] == "1"
    return 200, core.downlink(reports, now, channel, gateway, restarted)


class Handler(BaseHTTPRequestHandler):
    server_version = "LoRaMeshMock/1.0"

    def log_message(self, fmt, *args):
        pass  # каждый запрос не печатаем, иначе за опросами шлюза ничего не видно

    @property
    def core(self):
        return self.server.core

    def reply_json(self, status, data):
        body = json.dumps(data, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def read_body(self, strict):
        """Тело запроса (байты), проверив тип и длину. strict - только с Content-Type: application/json
        (для панели: чужая страница в браузере так отправить не сможет)."""
        ctype = self.headers.get_content_type()
        if strict and ctype != "application/json":
            raise ContentTypeError("ожидается Content-Type: application/json")
        if not strict and ctype not in ("application/json", "application/x-www-form-urlencoded", "text/plain"):
            raise ContentTypeError("ожидается JSON")
        try:
            size = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            raise ValueError("неверный Content-Length") from None
        if not 0 < size <= MAX_BODY:
            raise ValueError(f"тело запроса должно быть от 1 до {MAX_BODY} байт")
        return self.rfile.read(size)

    def do_GET(self):
        url = urlsplit(self.path)
        now = time.time()
        if url.path == "/downlink":
            return self.reply_json(*process_downlink_get(self.core, self.path, now))
        if url.path == "/api/state":
            return self.reply_json(200, self.core.state(now))
        if url.path == "/api/range":
            return self.reply_json(200, {"rows": self.core.range_groups(), "point": self.core.points[-1][1]})
        if url.path in ("/range.csv", "/range_packets.csv"):
            summary = url.path == "/range.csv"
            header, rows = self.core.range_table() if summary else self.core.range_packets_table()
            name = ("dalnost" if summary else "dalnost_pakety") + time.strftime("_%Y-%m-%d_%H-%M-%S.csv")
            return self.reply_bytes(table_csv(header, rows), "text/csv; charset=utf-8",
                                    f'attachment; filename="{name}"')
        if url.path in ("/export.csv", "/export.tsv"):
            header, rows = self.core.export_table()
            if url.path == "/export.csv":
                name = datetime.fromtimestamp(now).strftime("zamery_%Y-%m-%d_%H-%M-%S.csv")
                return self.reply_bytes(table_csv(header, rows), "text/csv; charset=utf-8",
                                        f'attachment; filename="{name}"')
            return self.reply_bytes(table_tsv(header, rows), "text/plain; charset=utf-8")
        if url.path in WEB_FILES:
            name, ctype = WEB_FILES[url.path]
            try:
                body = (WEB_DIR / name).read_bytes()
            except OSError:
                return self.reply_json(500, {"error": f"нет файла web/{name}"})
            return self.reply_bytes(body, ctype)
        return self.reply_json(404, {"error": "неизвестный адрес"})

    def reply_bytes(self, body, ctype, disposition=None):
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if disposition:
            self.send_header("Content-Disposition", disposition)
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        url = urlsplit(self.path)
        now = time.time()
        routes = {"/uplink": False, "/downlink": False, "/api/command": True, "/api/cancel": True,
                  "/api/point": True}
        if url.path not in routes:
            return self.reply_json(404, {"error": "неизвестный адрес"})
        try:
            data = self.read_body(strict=routes[url.path])
            if url.path == "/uplink":
                return self.reply_json(*process_uplink(self.core, data, now))
            body = parse_json_text(data)
            if url.path == "/downlink":
                return self.reply_json(200, self.core.downlink(parse_reports_json(body), now))
            if not isinstance(body, dict):
                raise ValueError("нужен объект JSON")
            if url.path == "/api/point":
                self.core.add_point(body.get("name"), now)
                return self.reply_json(200, {"ok": True})
            if url.path == "/api/cancel":
                if not isinstance(body.get("id"), int):
                    raise ValueError("нужен номер команды id")
                ok = self.core.cancel(body["id"], now)
                return self.reply_json(200 if ok else 409, {"ok": ok})
            cmd_id = self.core.queue_command(
                body.get("device"), body.get("kind"), now,
                value=body.get("value"), code=body.get("code"), on=body.get("on"),
                text=body.get("text"), hex_value=body.get("hex"))
            return self.reply_json(200, {"id": cmd_id})
        except ContentTypeError as e:
            return self.reply_json(415, {"error": str(e)})
        except ValueError as e:
            return self.reply_json(400, {"error": str(e)})


def make_server(host, port, core):
    server = ThreadingHTTPServer((host, port), Handler)
    server.daemon_threads = True
    server.core = core
    return server


# ---------------------------------------------------------------- поиск сервера

FIND_ASK, FIND_REPLY = b"LoRaMesh?", b"LoRaMesh!"


def find_loop(sock):
    """Плата не знает адреса сервера и спрашивает «LoRaMesh?» у всей сети по
    UDP (тот же номер порта). Отвечаем - адрес она берёт из ответа."""
    while True:
        try:
            data, addr = sock.recvfrom(64)
            if data == FIND_ASK:
                sock.sendto(FIND_REPLY, addr)
        except ConnectionResetError:  # Windows: прошлый ответ не дошёл
            continue
        except OSError:
            if sock.fileno() == -1:   # сокет закрыт - сервер останавливается
                return
            time.sleep(0.1)


def start_finder(host, port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.bind((host, port))
    except OSError:
        sock.close()
        raise
    threading.Thread(target=find_loop, args=(sock,), daemon=True).start()
    return sock


# ---------------------------------------------------------------- USB

# Запасной канал: шлюз без Wi-Fi пишет в USB-порт строки (UTF-8, конец \n):
#   плата -> компьютер            компьютер -> плата
#   @HELLO <номер шлюза>          @OK 200 <unix>
#   @UP <JSON как в POST /uplink> @OK <код HTTP> <unix>
#   @POLL /downlink?gateway=1&sent=17&rejected=19
#                                 @DOWN <код HTTP> <unix> <JSON как в ответе GET /downlink>
#   другой @...                   @ERR unknown
#   строка без @ - журнал платы, ответа нет.
# <unix> - время сервера в секундах UNIX: по нему плата ставит часы
# (как по заголовку Date в HTTP).

SERIAL_BAUD = 115200
SERIAL_RETRY = 2.0            # через сколько секунд снова искать или открывать порт
ESP32S3_USB = (0x303A, 0x1001)  # VID:PID платы ESP32-S3 со встроенным USB
VENDOR_DIR = Path(__file__).resolve().parent / "vendor"
PYSERIAL_WHEEL = VENDOR_DIR / "pyserial-3.5-py2.py3-none-any.whl"
MAX_LINE = 2 * MAX_BODY       # строка длиннее - мусор, выбрасываем


def handle_serial_line(core, line, now):
    """Одна строка от платы. Возвращает строку ответа (без \\n) или None."""
    line = line.rstrip("\r\n")
    if not line.strip():
        return None
    if not line.startswith("@"):
        core.say(f"плата: {line}", now)
        return None
    word, _, rest = line.partition(" ")
    rest = rest.strip()
    unix = int(now)
    if word == "@HELLO":
        core.say(f"шлюз {rest or '?'} подключился по USB", now)
        return f"@OK 200 {unix}"
    if word == "@UP":
        code, _ = process_uplink(core, rest, now, USB)
        return f"@OK {code} {unix}"
    if word == "@POLL":
        code, body = process_downlink_get(core, rest, now, USB)
        return f"@DOWN {code} {unix} {json.dumps(body, ensure_ascii=False, separators=(',', ':'))}"
    return "@ERR unknown"


def pump_serial(core, port, stop, now=time.time):
    """Читает строки из открытого порта и отвечает, пока stop не взведён.
    Ошибка порта (плату отключили) - исключение наружу."""
    buf = b""
    while not stop.is_set():
        chunk = port.readline()       # с таймаутом: может вернуть пусто или кусок строки
        if not chunk:
            continue
        buf += chunk
        if not buf.endswith(b"\n"):
            if len(buf) > MAX_LINE:
                buf = b""
            continue
        text, buf = buf.decode("utf-8", errors="replace"), b""
        try:
            reply = handle_serial_line(core, text, now())
        except Exception as e:  # одна плохая строка не должна останавливать канал USB
            core.say(f"USB: строка не обработана ({type(e).__name__}: {e})", now())
            reply = "@ERR internal"
        if reply is not None:
            port.write((reply + "\n").encode("utf-8"))
            port.flush()


def import_serial():
    """pySerial: из tools/vendor (ставить ничего не надо) или установленный."""
    if PYSERIAL_WHEEL.exists() and str(PYSERIAL_WHEEL) not in sys.path:
        sys.path.insert(0, str(PYSERIAL_WHEEL))  # wheel - это zip, Python берёт модули прямо из него
    import serial
    import serial.tools.list_ports
    return serial


def ports_text(ports):
    if not ports:
        return "  (портов нет: плата не подключена или нет драйвера)"
    lines = []
    for p in ports:
        ids = f"{p.vid:04X}:{p.pid:04X}" if p.vid is not None and p.pid is not None else "без VID:PID"
        lines.append(f"  {p.device} - {p.description} ({ids})")
    return "\n".join(lines)


def find_port(spec, list_ports):
    """spec - имя порта или auto. Возвращает (порт или None, текст ошибки)."""
    if spec.lower() != "auto":
        return spec, ""
    ports = list(list_ports())
    boards = [p for p in ports if (p.vid, p.pid) == ESP32S3_USB]
    if len(boards) == 1:
        return boards[0].device, ""
    what = "не найдена ни одна плата" if not boards else f"найдено плат: {len(boards)}, не знаю, какая шлюз"
    return None, (f"USB: {what} ESP32-S3 (VID:PID 303A:1001). Порты компьютера:\n{ports_text(ports)}\n"
                  f"Укажите порт явно, например --serial COM5. Ищу снова каждые {SERIAL_RETRY:.0f} с.")


def open_error_text(port, e):
    text = str(e)
    if isinstance(e, PermissionError) or "Access is denied" in text or "PermissionError" in text:
        return (f"USB: порт {port} занят другой программой. Закройте монитор порта "
                f"в Arduino IDE (и другие программы с этим портом). Пробую снова каждые {SERIAL_RETRY:.0f} с.")
    if "FileNotFoundError" in text or "could not open port" in text:
        return f"USB: порта {port} нет - плата не подключена или перезагружается. Жду, пробую каждые {SERIAL_RETRY:.0f} с."
    return f"USB: не открыть порт {port}: {text}. Пробую снова каждые {SERIAL_RETRY:.0f} с."


def serial_loop(core, spec, stop, serial_mod=None, sleep=None):
    """Поток канала USB: найти порт, открыть, обмениваться; порт пропал - ждать
    и открыть снова. Одно и то же сообщение об ошибке печатается один раз."""
    serial_mod = serial_mod or import_serial()
    sleep = sleep or stop.wait
    last = None

    def tell(text):
        nonlocal last
        if text != last:
            core.say(text, time.time())
            last = text

    while not stop.is_set():
        port_name, problem = find_port(spec, serial_mod.tools.list_ports.comports)
        if port_name is None:
            tell(problem)
            sleep(SERIAL_RETRY)
            continue
        try:
            port = serial_mod.Serial(port_name, SERIAL_BAUD, timeout=0.5, write_timeout=2)
        except (serial_mod.SerialException, OSError, ValueError) as e:
            tell(open_error_text(port_name, e))
            sleep(SERIAL_RETRY)
            continue
        tell(f"USB: порт {port_name} открыт, жду строки от шлюза")
        try:
            pump_serial(core, port, stop)
        except (serial_mod.SerialException, OSError) as e:
            tell(f"USB: связь с {port_name} потеряна ({e}). Плата перезагружается или кабель вынут - жду её.")
        finally:
            try:
                port.close()
            except (serial_mod.SerialException, OSError):
                pass
        sleep(SERIAL_RETRY)


# ---------------------------------------------------------------- консоль

HELP = """Команды (номер устройства - как DEVICE_ID в скетче, 65535 - всем):
  cmd <устройство> period <секунды>        сменить период отправки (T_отпр)
  cmd <устройство> measure <секунды>       сменить период замеров (T_зам)
  cmd <устройство> sensor <код> on|off     включить или выключить датчик
  cmd <устройство> poll                    опросить датчики сейчас
  cmd <устройство> status                  прислать состояние
  cmd <устройство> reboot                  перезагрузиться
  cmd 5 text Привет, mesh!                 показать текст на матрице
  cmd 5 raw 81 FF0000                      тест кода и байтов без проверки значения матрицы
  point <название>                         дальность: встали на новую точку
  list                                     очередь команд
  cancel <номер команды>                   отменить команду
  help                                     эта подсказка
  quit                                     остановить сервер"""


def console_command(core, line, now):
    """Одна строка из консоли. Возвращает текст ответа (или None для quit)."""
    words = line.split()
    if not words:
        return ""
    w0 = words[0].lower()
    try:
        if w0 in ("quit", "exit"):
            return None
        if w0 == "help":
            return HELP
        if w0 == "list":
            return core.list_text()
        if w0 == "point" and len(words) >= 2:
            core.add_point(line.split(None, 1)[1], now)
            return ""
        if w0 == "cancel" and len(words) == 2:
            return "отменено" if core.cancel(int(words[1]), now) else "такой ждущей команды нет"
        if w0 == "cmd" and len(words) >= 3:
            device = int(words[1])
            kind = words[2].lower()
            if kind in ("period", "measure") and len(words) == 4:
                core.queue_command(device, kind, now, value=int(words[3]))
            elif kind == "sensor" and len(words) == 5 and words[4].lower() in ("on", "off"):
                core.queue_command(device, kind, now, code=int(words[3]), on=words[4].lower() == "on")
            elif kind == "text" and len(words) >= 4:
                core.queue_command(device, "custom", now, code=80, text=line.split(None, 3)[3])
            elif kind == "raw" and len(words) >= 4:
                core.queue_command(device, "custom", now, code=int(words[3]),
                                   hex_value="".join(words[4:]), raw=True)
            elif kind in ("poll", "status", "reboot") and len(words) == 3:
                core.queue_command(device, kind, now)
            else:
                return "не понял команду, наберите help"
            return ""
    except ValueError as e:
        return f"ошибка: {e}"
    return "не понял команду, наберите help"


class Console:
    """Печать в окно отдельным потоком. Выделение мышью останавливает окно
    Windows, и print ждёт. Без этого вместе с окном стояли бы чтение порта
    платы (а с ним и сама плата) и ответы сервера."""

    def __init__(self, out):
        self.out = out
        self.lines = queue.Queue()
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _run(self):
        while (text := self.lines.get()) is not None:
            self.out.write(text)
            self.out.flush()

    def write(self, text):
        self.lines.put(text)
        return len(text)

    def flush(self):
        pass  # ждать окно нельзя, печатает поток

    def close(self):
        self.lines.put(None)
        self.thread.join(2)


class LogCopy:
    """Вывод в консоль и та же строка в файл. У строк без времени в файле
    время добавляется: по нему logs_to_check.py вырезает кусок проверки."""

    def __init__(self, console, file, now=time.time):
        self.console, self.file, self.now = console, file, now
        self.lock = threading.Lock()
        self.fresh = True

    def write(self, text):
        self.console.write(text)
        with self.lock:
            for part in text.splitlines(keepends=True):
                if self.fresh and part.strip() and not re.match(r"\d\d:\d\d:\d\d  ", part):
                    self.file.write(clock(self.now()) + "  ")
                self.file.write(part)
                self.fresh = part.endswith("\n")
            self.file.flush()
        return len(text)

    def typed(self, line):
        """Набранная команда: на экране она уже есть, нужна только в файле."""
        with self.lock:
            self.file.write(f"{clock(self.now())}  > {line.strip()}\n")
            self.file.flush()

    def flush(self):
        self.console.flush()


def console_loop(core, server):
    # Конец ввода (запуск без окна консоли) сервер не останавливает - только quit.
    try:
        for line in sys.stdin:
            if isinstance(sys.stdout, LogCopy) and line.strip():
                sys.stdout.typed(line)
            answer = console_command(core, line, time.time())
            if answer is None:
                server.shutdown()
                return
            if answer:
                print(answer, flush=True)
    except (OSError, ValueError, UnicodeDecodeError):
        pass


def lan_addresses():
    addrs = set()
    try:
        addrs.update(socket.gethostbyname_ex(socket.gethostname())[2])
    except OSError:
        pass
    try:  # адрес, через который компьютер выходит в сеть (пакет не отправляется)
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("192.0.2.1", 80))
            addrs.add(s.getsockname()[0])
    except OSError:
        pass
    return sorted(a for a in addrs if not a.startswith(("127.", "169.254.", "0.")))


def int_in(lo, hi):
    """Тип для argparse: целое от lo до hi (иначе понятная ошибка при запуске)."""
    def parse(text):
        v = int(text)
        if not lo <= v <= hi:
            raise argparse.ArgumentTypeError(f"нужно число от {lo} до {hi}")
        return v
    return parse


def main():
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace", line_buffering=True)
        except (AttributeError, ValueError):
            pass
    ap = argparse.ArgumentParser(description="Заглушка сервера сети LoRaMesh")
    ap.add_argument("--port", type=int, default=8080, help="порт (8080)")
    ap.add_argument("--host", default="0.0.0.0", help="адрес (0.0.0.0 - все сети компьютера)")
    ap.add_argument("--retry", type=int_in(1, 10**7), default=1800, help="повтор команды без результата, секунды (t_хран, 1800)")
    ap.add_argument("--dedup", type=int_in(1, 10**7), default=1800, help="сколько помнить пакеты для отсева повторов, секунды (1800)")
    ap.add_argument("--poll", type=int_in(1, 10**7), default=30, help="период опроса шлюза, секунды (T_опр, 30)")
    ap.add_argument("--net", type=int_in(0, 255), default=1, help="номер сети в командах (netId, 1)")
    ap.add_argument("--hops", type=int_in(0, 15), default=4, help="прыжков у команды (H_нач, 4)")
    ap.add_argument("--first-id", type=int_in(1, 65535), default=None, help="номер первой команды (по умолчанию случайный)")
    ap.add_argument("--serial", metavar="PORT", default=None,
                    help="запасной канал шлюза по USB: порт (COM5) или auto - найти плату ESP32-S3")
    args = ap.parse_args()

    core = MockServer(net=args.net, hops=args.hops, retry=args.retry, dedup=args.dedup,
                      poll=args.poll, first_id=args.first_id,
                      out=lambda s: print(f"{clock(time.time())}  {s}", flush=True))
    try:
        server = make_server(args.host, args.port, core)
    except OSError as e:
        print(f"Не удалось занять порт {args.port}: {e}. Может, заглушка уже запущена?")
        sys.exit(1)
    logs = Path(__file__).resolve().parent.parent / "logs"
    logs.mkdir(exist_ok=True)
    log_path = logs / f"сервер {time.strftime('%Y-%m-%d %H-%M-%S')}.log"
    console = Console(sys.stdout)
    sys.stdout = LogCopy(console, open(log_path, "w", encoding="utf-8"))
    print(f"Заглушка сервера LoRaMesh, порт {args.port}")
    print(f"Запись: logs\\{log_path.name}")
    print(f"Панель в браузере на этом компьютере: http://localhost:{args.port}/")
    addrs = lan_addresses()
    if addrs:
        print("Адрес для шлюза (secrets.h) - тот, что в одной сети Wi-Fi со шлюзом:")
        for a in addrs:
            print(f"  http://{a}:{args.port}")
    else:
        print("Адрес компьютера в сети не найден: посмотрите ipconfig, строка IPv4.")
    finder = None
    try:
        finder = start_finder(args.host, args.port)
        print("Платы MultiGateway найдут этот сервер сами.")
    except OSError as e:
        print(f"Поиск сервера платами не работает: UDP-порт {args.port} занят ({e}).")
    stop = threading.Event()
    if args.serial:
        try:
            serial_mod = import_serial()
        except ImportError as e:
            print(f"Не удалось загрузить pySerial ({e}): нет файла {PYSERIAL_WHEEL}?")
            sys.exit(1)
        print(f"Канал USB: {'ищу плату ESP32-S3' if args.serial.lower() == 'auto' else 'порт ' + args.serial}, "
              f"{SERIAL_BAUD} бод. Монитор порта Arduino IDE должен быть закрыт.")
        threading.Thread(target=serial_loop, args=(core, args.serial, stop, serial_mod), daemon=True).start()
    print("Наберите help - список команд. Остановить - quit или Ctrl+C.", flush=True)
    threading.Thread(target=console_loop, args=(core, server), daemon=True).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        if finder:
            finder.close()
        server.server_close()
        print("Сервер остановлен.")
        console.close()


if __name__ == "__main__":
    main()
