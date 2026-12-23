"""Проверки заглушки сервера. Запуск из папки Mesh:
    python -B -m unittest discover -s tools -p "test_*.py" -v
"""
import base64
import json
import random
import socket
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

import mock_server as ms

# Пример из tests/test_packet.cpp: 3 датчика по 2 байта, 5 замеров = 48 байт.
# Байты выписаны вручную по формату, а не собраны заглушкой.
EXAMPLE_48 = bytes.fromhex(
    "07 02 34 12 EF BE 35"   # сеть 7, замеры от листа, устройство 0x1234, пакет 0xBEEF, отметки, 5 прыжков
    "C8 20 04 25 6B 06 05 03"  # заряд 200, время 1797588000, шаг 60 с, 5 замеров, 3 датчика
    "01 29 09 2E 09 2C 09 88 FF 00 00"  # температура 2345, 2350, 2348, -120, 0
    "02 7C 15 86 15 90 15 9A 15 A4 15"  # влажность 5500 ... 5540
    "03 94 27 93 27 92 27 91 27 90 27"  # давление 10132 ... 10128
)
T0 = 1797588000.0  # 2026-12-18 10:00:00 UTC


def b64(data):
    return base64.b64encode(data).decode()


def uplink_body(*packets):
    return {"gateway": 1, "packets": [
        {"received_at": "2026-12-18T10:05:00Z", "rssi": -87, "snr": 7.5, "data": b64(p)} for p in packets]}


def result_packet(device, seq, cmd_id, status=ms.STATUS_DONE, data=b""):
    return (ms.encode_header(1, ms.TYPE_RESULT, ms.ROLE_LEAF, device, seq, 3)
            + ms.put16(cmd_id) + bytes((status, len(data))) + data)


def data_packet(device, seq, first_time, period, sensors, exact=False, battery=200):
    """Пакет замеров: sensors - [(код, [сырые значения])], у всех одинаковое число замеров."""
    flags = ms.FLAG_NEED_ACK | (ms.FLAG_TIME_EXACT if exact else 0)
    samples = len(sensors[0][1])
    pkt = bytearray(ms.encode_header(1, ms.TYPE_DATA, ms.ROLE_LEAF, device, seq, 4, flags))
    pkt += bytes([battery]) + first_time.to_bytes(4, "little") + bytes([period // 10, samples, len(sensors)])
    for code, raws in sensors:
        width = ms.SENSORS[code][1]
        pkt += ms.write_code(code) + b"".join(r.to_bytes(width, "little") for r in raws)
    return bytes(pkt)


def uplink_at(received_at, *packets):
    return {"gateway": 1, "packets": [
        {"received_at": received_at, "rssi": -60, "snr": 9.25, "data": b64(p)} for p in packets]}


def quiet_server(**kw):
    lines = []
    core = ms.MockServer(first_id=5, out=lines.append, **kw)
    return core, lines


class PacketFormat(unittest.TestCase):
    def test_example_48_bytes(self):
        self.assertEqual(48, len(EXAMPLE_48))
        d = ms.decode_data(EXAMPLE_48)
        h = d["header"]
        self.assertEqual((7, ms.TYPE_DATA, ms.ROLE_LEAF, 0x1234, 0xBEEF, 5), (
            h["net"], h["type"], h["role"], h["device"], h["seq"], h["hops"]))
        self.assertEqual(ms.FLAG_NEED_ACK | ms.FLAG_TIME_EXACT, h["flags"])
        self.assertEqual((200, 1797588000, 60, 5), (d["battery"], d["first_time"], d["period"], d["samples"]))
        codes = [c for c, _ in d["sensors"]]
        self.assertEqual([1, 2, 3], codes)
        temps = [ms.sensor_value(1, r)[0] for r in d["sensors"][0][1]]
        self.assertEqual([23.45, 23.50, 23.48, -1.20, 0.0], temps)
        self.assertEqual("температура 23,45 °C", ms.sensor_value(1, d["sensors"][0][1][0])[1])
        self.assertEqual("влажность 55,40 %", ms.sensor_value(2, d["sensors"][1][1][4])[1])
        self.assertEqual("давление 1012,8 гПа", ms.sensor_value(3, d["sensors"][2][1][4])[1])

    def test_no_value(self):
        # В-19: датчик не ответил - в пакете все байты значения 0xFF.
        pkt = bytearray(ms.encode_header(1, ms.TYPE_DATA, ms.ROLE_LEAF, 50, 9, 4, ms.FLAG_NEED_ACK))
        pkt += bytes([255]) + (100).to_bytes(4, "little") + bytes([6, 2, 2])
        pkt += bytes([1]) + (2345).to_bytes(2, "little") + b"\xff\xff"    # температура
        pkt += bytes([6]) + b"\xff" + bytes([40])                         # шум, 1 байт
        d = ms.decode_data(bytes(pkt))
        (_, temps), (_, noise) = d["sensors"]
        self.assertEqual((23.45, "температура 23,45 °C"), ms.sensor_value(1, temps[0]))
        self.assertEqual((None, "температура нет значения"), ms.sensor_value(1, temps[1]))
        self.assertEqual((None, "шум нет значения"), ms.sensor_value(6, noise[0]))
        self.assertEqual(40, ms.sensor_value(6, noise[1])[0])
        # -0,02 °C (так устройство записывает настоящее -0,01) - обычное значение.
        self.assertEqual(-0.02, ms.sensor_value(1, 0xFFFE)[0])
        core, lines = quiet_server()
        core.show_data(d, 1797588000, -70, 8.0, 1797588000)
        self.assertIn("температура нет значения", lines[-1])

    def test_damaged_data_rejected(self):
        with self.assertRaises(ms.PacketError):
            ms.decode_data(EXAMPLE_48[:-1])           # оборван
        with self.assertRaises(ms.PacketError):
            ms.decode_data(EXAMPLE_48 + b"\x00")      # лишний байт
        unknown = bytearray(EXAMPLE_48)
        unknown[15] = 50                              # код, которого сервер не знает
        with self.assertRaises(ms.PacketError):
            ms.decode_data(bytes(unknown))

    def test_codes_one_or_two_bytes(self):
        self.assertEqual(b"\x7f", ms.write_code(127))
        self.assertEqual(b"\x80\x80", ms.write_code(128))
        self.assertEqual(b"\x83\xe8", ms.write_code(1000))
        self.assertEqual((1000, 2), ms.read_code(b"\x83\xe8", 0))
        with self.assertRaises(ValueError):
            ms.write_code(32768)

    def test_command_bytes_like_payloads(self):
        # То же, что test_command_roundtrip в tests/test_payloads.cpp.
        pkt = ms.encode_command(7, ms.ROLE_NODE, 0x0102, 300, 0, 0x0A0B, 0x1234, 60,
                                ms.CMD_SEND_PERIOD, bytes((0x2C, 0x01)))
        self.assertEqual(bytes.fromhex("07 14 02 01 2C 01 00"), pkt[:7])
        self.assertEqual(bytes((0x0B, 0x0A, 0x34, 0x12, 60, 2, 2, 0x2C, 0x01)), pkt[7:])
        # Длинный код без значения, всем: 7 + 8 байт.
        pkt = ms.encode_command(7, ms.ROLE_NODE, 0x0102, 300, 0, ms.BROADCAST, 1, 0, 1000)
        self.assertEqual(15, len(pkt))
        self.assertEqual(bytes.fromhex("FF FF 01 00 00 83 E8 00"), pkt[7:])


class Uplink(unittest.TestCase):
    def test_prints_values_in_russian(self):
        core, lines = quiet_server()
        code, ans = core.uplink(uplink_body(EXAMPLE_48), T0)
        self.assertEqual((200, {"accepted": 1, "duplicates": 0, "bad": 0}), (code, ans))
        text = lines[-1]
        self.assertTrue(text.startswith("устройство 4660, пакет 48879"), text)
        self.assertIn("температура 23,45 °C", text)
        self.assertIn("температура -1,20 °C", text)
        self.assertIn("RSSI -87", text)
        self.assertEqual(5, len(core.rows))

    def test_developer_codes_of_stand(self):
        # Коды разработчика 64 (влажность почвы) и 65 (свет) - для примеров стенда.
        core, lines = quiet_server()
        pkt = data_packet(3, 9, 1797789979, 30, [(64, [47]), (65, [255])], exact=True)
        code, ans = core.uplink(uplink_body(pkt), T0)
        self.assertEqual(1, ans["accepted"], ans)
        self.assertIn("влажность почвы 47 %", lines[-1])
        self.assertIn("свет нет значения", lines[-1])

    def test_duplicate_dropped_then_forgotten(self):
        core, lines = quiet_server(dedup=1800)
        core.uplink(uplink_body(EXAMPLE_48), T0)
        code, ans = core.uplink(uplink_body(EXAMPLE_48), T0 + 60)  # второй шлюз или повтор
        self.assertEqual({"accepted": 0, "duplicates": 1, "bad": 0}, ans)
        self.assertIn("повтор", lines[-1])
        self.assertEqual(5, len(core.rows))
        _, ans = core.uplink(uplink_body(EXAMPLE_48), T0 + 1801)   # через 30 минут - уже новый
        self.assertEqual(1, ans["accepted"])

    def test_bad_input(self):
        core, _ = quiet_server()
        self.assertEqual(400, core.uplink({"gateway": 1}, T0)[0])
        self.assertEqual(400, core.uplink([1, 2], T0)[0])
        body = {"gateway": 1, "packets": [{"data": "не base64!"}, {"data": b64(b"\x01\x02")},
                                          {"rssi": -50}, {"data": b64(EXAMPLE_48[:-1])}]}
        code, ans = core.uplink(body, T0)
        self.assertEqual((200, 4), (code, ans["bad"]))

    def test_inexact_time_counted_from_received_at(self):
        pkt = bytearray(EXAMPLE_48)
        pkt[6] = 0x05                          # отметки сняты: время не точное
        pkt[8:12] = (300).to_bytes(4, "little")  # первый замер 300 с назад
        core, _ = quiet_server()
        core.uplink(uplink_body(bytes(pkt)), T0)
        received = ms.parse_time("2026-12-18T10:05:00Z", 0)
        self.assertEqual(ms.stamp(received - 300), core.rows[0]["time"])
        self.assertFalse(core.rows[0]["exact"])


class RepeatedSamples(unittest.TestCase):
    """Лист не получил подтверждения и прислал те же замеры в пакете с новым
    номером (на платах: пакет 14922 - 9 замеров, 14923 - те же 9 и ещё 6)."""

    TEMPS = [2100, 2110, 2120]
    HUMS = [4000, 0xFFFF, 4020]       # второй замер влажности - «нет значения»

    def first(self, core):
        # Время примерное: первый замер 120 с назад от приёма 10:05:00, шаг 60 с.
        pkt = data_packet(7, 14922, 120, 60, [(1, self.TEMPS), (2, self.HUMS)])
        core.uplink(uplink_at("2026-12-18T10:05:00Z", pkt), T0)

    def test_same_samples_in_new_packet_dropped(self):
        core, lines = quiet_server()
        self.first(core)
        self.assertEqual(3, len(core.rows))
        # Через 61 с: те же 3 замера (у копии время сдвинулось на 1 с) и 2 новых.
        pkt = data_packet(7, 14923, 180, 60, [(1, self.TEMPS + [2130, 2140]),
                                               (2, self.HUMS + [4030, 4040])])
        code, ans = core.uplink(uplink_at("2026-12-18T10:06:01Z", pkt), T0 + 61)
        self.assertEqual((200, 1), (code, ans["accepted"]))   # пакет новый, отсев по номеру не сработал
        self.assertEqual(5, len(core.rows))
        self.assertEqual(5, len(core.archive))
        self.assertEqual(3, core.stats["sample_duplicates"])
        self.assertIn("(повторов замеров: 3)", lines[-1])
        self.assertIn("температура 21,30 °C", lines[-1])
        self.assertNotIn("температура 21,00 °C", lines[-1])
        self.assertEqual(3, core.state(T0 + 61)["stats"]["sample_duplicates"])
        # Только повторы - пакет принят, но новых замеров нет.
        # Время сдвинулось на 2 с - всё ещё повтор (предел включительно).
        pkt = data_packet(7, 14924, 183, 60, [(1, self.TEMPS), (2, self.HUMS)])
        core.uplink(uplink_at("2026-12-18T10:06:01Z", pkt), T0 + 62)
        self.assertIn("новых замеров нет (повторов замеров: 3)", lines[-1])
        self.assertEqual(5, len(core.rows))

    def test_different_values_or_time_kept(self):
        core, lines = quiet_server()
        self.first(core)
        # Одно значение другое (влажность вместо «нет значения») - не повтор.
        pkt = data_packet(7, 14923, 120, 60, [(1, self.TEMPS), (2, [4000, 4010, 4020])])
        core.uplink(uplink_at("2026-12-18T10:05:00Z", pkt), T0 + 1)
        self.assertEqual(4, len(core.rows))
        self.assertEqual(2, core.stats["sample_duplicates"])
        # Те же значения, но время разошлось на 3 с (больше 2) - не повтор.
        pkt = data_packet(7, 14925, 123, 60, [(1, self.TEMPS), (2, self.HUMS)])
        core.uplink(uplink_at("2026-12-18T10:05:00Z", pkt), T0 + 2)
        self.assertEqual(7, len(core.rows))
        # Те же значения и время, но другое устройство - не повтор.
        pkt = data_packet(8, 14922, 120, 60, [(1, self.TEMPS), (2, self.HUMS)])
        core.uplink(uplink_at("2026-12-18T10:05:00Z", pkt), T0 + 3)
        self.assertEqual(10, len(core.rows))
        self.assertEqual(2, core.stats["sample_duplicates"])
        self.assertNotIn("повторов замеров", lines[-1])

    def test_exact_time_within_two_seconds(self):
        core, _ = quiet_server()
        t = int(T0)
        core.uplink(uplink_at("2026-12-18T10:05:00Z", data_packet(3, 1, t, 60, [(6, [40])], exact=True)), T0)
        core.uplink(uplink_at("2026-12-18T10:05:00Z", data_packet(3, 2, t + 2, 60, [(6, [40])], exact=True)), T0)
        self.assertEqual(1, len(core.rows))
        core.uplink(uplink_at("2026-12-18T10:05:00Z", data_packet(3, 3, t - 3, 60, [(6, [40])], exact=True)), T0)
        self.assertEqual(2, len(core.rows))


class Export(unittest.TestCase):
    def test_table_columns_and_cells(self):
        core, _ = quiet_server()
        pkt = data_packet(7, 14922, 120, 60, [(1, [2345, 0x10000 - 120]), (2, [5500, 0xFFFF])])
        core.uplink(uplink_at("2026-12-18T10:05:00Z", pkt), T0)
        core.uplink(uplink_at("2026-12-18T10:05:00Z", data_packet(
            9, 5, int(T0), 60, [(6, [42])], exact=True, battery=0)), T0, ms.USB)
        header, rows = core.export_table()
        self.assertEqual(["Устройство", "Пакет", "Время замера", "Время примерное",
                          "температура, °C", "влажность, %", "шум, дБ",
                          "Заряд, %", "RSSI", "SNR", "Канал", "Время приёма"], header)
        received = ms.parse_time("2026-12-18T10:05:00Z", 0)
        self.assertEqual(["7", "14922", ms.iso_local(received - 120), "да", "23,45", "55,00", "",
                          "79", "-60", "9,25", "Wi-Fi", ms.iso_local(received)], rows[0])
        self.assertEqual(["-1,20", ""], rows[1][4:6])          # «нет значения» - пустая ячейка
        self.assertEqual(["9", "5", ms.iso_local(T0), "", "", "", "42", "от сети"], rows[2][:8])
        self.assertEqual("USB", rows[2][10])

    def test_csv_and_tsv_text(self):
        header = ["Устройство", "температура, °C"]
        csv = ms.table_csv(header, [["7", "23,45"], ["8", ""]])
        self.assertTrue(csv.startswith(b"\xef\xbb\xbf"))      # BOM: Excel видит UTF-8
        self.assertEqual("\ufeffУстройство;температура, °C\r\n7;23,45\r\n8;\r\n", csv.decode("utf-8"))
        self.assertEqual('"a;b";"say ""hi"""\r\n', ms.table_csv(["a;b", 'say "hi"'], [])[3:].decode())
        tsv = ms.table_tsv(header, [["7", "23,45"]]).decode("utf-8")
        self.assertEqual("Устройство\tтемпература, °C\r\n7\t23,45\r\n", tsv)


class Range(unittest.TestCase):
    """Журнал дальности: доставка по номерам пакетов, точки, пути."""

    @staticmethod
    def send(core, t, seq, device=1, rssi=-60, snr=9.0, gateway=2, via=0):
        pkt = bytearray(data_packet(device, seq, 0, 10, [(1, [seq])]))
        pkt[6] = pkt[6] & 0xF0 | (4 - via)  # осталось прыжков
        core.uplink({"gateway": gateway, "packets": [
            {"received_at": None, "rssi": rssi, "snr": snr, "data": b64(bytes(pkt))}]}, t)

    def test_delivery_by_points_and_paths(self):
        core, _ = quiet_server()
        core.add_point("  50   м ", T0)
        for k in (0, 1, 2, 3):
            self.send(core, T0 + 20 * k, 100 + k, rssi=-60 - k)
        self.send(core, T0 + 61, 103)                     # повтор того же пакета не считается
        core.add_point("100 м", T0 + 70)
        self.send(core, T0 + 80, 104, rssi=-90, snr=-3.5)
        self.send(core, T0 + 140, 107, rssi=-70, via=1)   # 105 и 106 потеряны, этот - через узел
        a, b, c = core.range_groups()
        self.assertEqual(("50 м", 1, "2", "напрямую", 4, 4, 4, 100),
                         tuple(a[k] for k in ("point", "device", "gateway", "path", "packets",
                                              "delivered", "sent", "percent")))
        self.assertEqual((-61.5, -63, -60), a["rssi"])
        self.assertEqual(("100 м", "напрямую", 1, 2, 4, 50),
                         tuple(b[k] for k in ("point", "path", "packets", "delivered", "sent", "percent")))
        self.assertEqual(("100 м", "через 1 уз.", 1, 50),
                         tuple(c[k] for k in ("point", "path", "packets", "percent")))
        header, rows = core.range_table()
        self.assertTrue(all(len(r) == len(header) for r in rows))
        self.assertEqual("-3,5", rows[1][8])
        header, rows = core.range_packets_table()
        self.assertEqual((6, len(header)), (len(rows), len(rows[0])))
        self.assertEqual(["100 м", "1", "107", "2", "1", "-70", "9,0"], rows[5][1:])

    def test_point_without_packets(self):
        """На дальней точке не дошло ничего: потери не приписаны соседним точкам."""
        core, _ = quiet_server()
        self.send(core, T0, 65530)
        core.add_point("далеко", T0 + 10)
        core.add_point("вернулись", T0 + 190)
        self.send(core, T0 + 200, 4)                      # номер перешёл через 65535, потеряно 9
        rows = {g["point"]: g for g in core.range_groups()}
        self.assertEqual(("не дошло ничего", 0, 9, 0),
                         tuple(rows["далеко"][k] for k in ("path", "delivered", "sent", "percent")))
        self.assertEqual(100, rows["вернулись"]["percent"])
        self.assertEqual(100, rows["до первой точки"]["percent"])

    def test_restart_late_and_nodes(self):
        core, _ = quiet_server()
        self.send(core, T0, 10)
        self.send(core, T0 + 20, 12)
        self.send(core, T0 + 21, 11)                      # опоздал, но дошёл
        self.send(core, T0 + 40, 30000)                   # перезапуск - не потери
        self.assertEqual((4, 4), tuple(core.range_groups()[0][k] for k in ("delivered", "sent")))
        # У сетевого узла номера идут и на подтверждения: доли нет.
        pkt = ms.encode_header(1, ms.TYPE_RESULT, ms.ROLE_NODE, 3, 7, 4) + bytes((1, 0, 0, 0))
        core.uplink(uplink_body(pkt), T0 + 50)
        node = [g for g in core.range_groups() if g["device"] == 3][0]
        self.assertIsNone(node["percent"])

    def test_bad_signal_and_name(self):
        core, _ = quiet_server()
        self.send(core, T0, 1, rssi="громко", snr=float("nan"), gateway="x")
        g = core.range_groups()[0]
        self.assertEqual((None, None), (g["rssi"], g["snr"]))
        json.dumps(core.range_groups(), allow_nan=False)
        for bad in ("", "  ", None, 5, "x" * 61):
            with self.assertRaises(ValueError):
                core.add_point(bad, T0)
        self.assertEqual("", ms.console_command(core, "point 200 м, за домом", T0))
        self.assertEqual("200 м, за домом", core.points[-1][1])


class Commands(unittest.TestCase):
    def test_queue_and_bytes(self):
        core, _ = quiet_server(net=1, hops=4, retry=1800)
        self.assertEqual(5, core.queue_command(1, "period", T0, value=300))
        self.assertEqual(6, core.queue_command(2, "sensor", T0, code=1000, on=False))
        self.assertEqual(7, core.queue_command(3, "poll", T0))
        out = core.downlink([], T0)
        self.assertEqual([5, 6, 7], [p["id"] for p in out["packets"]])
        p = base64.b64decode(out["packets"][0]["data"])
        self.assertEqual(1, p[0])
        self.assertEqual((ms.ROLE_GATEWAY << 4) | ms.TYPE_COMMAND, p[1])
        self.assertEqual(4, p[6] & 0x0F)
        # адресат 1, команда 5, хранить 30 мин, код 2, длина 2, 300 с
        self.assertEqual(bytes((1, 0, 5, 0, 30, 2, 2, 0x2C, 0x01)), p[7:])
        p = base64.b64decode(out["packets"][1]["data"])
        self.assertEqual(bytes((2, 0, 6, 0, 30, 3, 3, 0x83, 0xE8, 0)), p[7:])
        p = base64.b64decode(out["packets"][2]["data"])
        self.assertEqual(bytes((3, 0, 7, 0, 30, 4, 0)), p[7:])

    def test_bad_command_values(self):
        core, _ = quiet_server()
        for kw in ({"value": 0}, {"value": "300"}, {}):
            with self.assertRaises(ValueError):
                core.queue_command(1, "period", T0, **kw)
        with self.assertRaises(ValueError):
            core.queue_command(1, "sensor", T0, code=1, on="да")
        with self.assertRaises(ValueError):
            core.queue_command(70000, "poll", T0)
        with self.assertRaises(ValueError):
            core.queue_command(1, "fly", T0)

    def test_retry_until_result(self):
        core, lines = quiet_server(retry=1800)
        core.queue_command(1, "status", T0)
        first = core.downlink([], T0)["packets"]
        self.assertEqual(1, len(first))
        self.assertEqual([], core.downlink([(5, "sent")], T0 + 30)["packets"])  # не раньше срока
        self.assertEqual("sent", core.commands[5]["state"])
        again = core.downlink([], T0 + 1800)["packets"]
        self.assertEqual([5], [p["id"] for p in again])  # тот же номер команды
        b1, b2 = (base64.b64decode(x[0]["data"]) for x in (first, again))
        self.assertNotEqual(b1[4:6], b2[4:6])            # но новый номер пакета
        self.assertEqual(b1[7:], b2[7:])
        self.assertIn("повторяю", "\n".join(lines))
        core.uplink(uplink_body(result_packet(1, 18, 5)), T0 + 1900)
        self.assertEqual("done", core.commands[5]["state"])
        self.assertEqual([], core.downlink([], T0 + 9999)["packets"])  # выполненную не повторяем
        self.assertIn("команда 5 выполнена", lines[-1])

    def test_gateway_restart_rehands_its_commands(self):
        # D4: шлюз 1 перезапустился - его команды без результата выдаются
        # снова, не дожидаясь t_хран; выполненные и выданные другому шлюзу - нет.
        core, lines = quiet_server(retry=1800)
        core.queue_command(1, "status", T0)      # 5: выполнится
        core.queue_command(2, "status", T0)      # 6: результата нет
        self.assertEqual([5, 6], [p["id"] for p in core.downlink([], T0, gateway=1)["packets"]])
        core.queue_command(3, "status", T0 + 10)  # 7: выдана шлюзу 2
        self.assertEqual([7], [p["id"] for p in core.downlink([], T0 + 10, gateway=2)["packets"]])
        core.uplink(uplink_body(result_packet(1, 18, 5)), T0 + 20)
        out = core.downlink([], T0 + 60, gateway=1, restarted=True)["packets"]
        self.assertEqual([6], [p["id"] for p in out])
        self.assertIn("шлюз 1 перезапустился - повторяю команду 6", "\n".join(lines))
        self.assertEqual([], core.downlink([], T0 + 90, gateway=1)["packets"])  # один раз
        self.assertEqual(3, core.commands[6]["tries"] + 1)

    def test_restart_holds_leaf_command_until_leaf_heard(self):
        # Случай из проверки 6а: шлюз перезапустился и ещё не слышал лист 50 -
        # команда листу ждёт его пакета через этот шлюз, иначе шлюз выбросит
        # её (Н-12) и повтор будет только через t_хран.
        core, lines = quiet_server(retry=1800)
        core.uplink(uplink_body(data_packet(50, 1, int(T0), 60, [(1, [2300])])), T0)
        core.queue_command(50, "status", T0)     # 5: лежала в ящике шлюза
        core.downlink([], T0, gateway=1)
        core.downlink([(5, "sent")], T0 + 30, gateway=1)
        self.assertEqual([], core.downlink([], T0 + 60, gateway=1, restarted=True)["packets"])
        core.queue_command(50, "poll", T0 + 70)  # 6: пришла после перезапуска
        self.assertEqual([], core.downlink([], T0 + 90, gateway=1)["packets"])
        core.uplink(uplink_body(data_packet(50, 2, int(T0) + 300, 60, [(1, [2300])])), T0 + 300)
        out = core.downlink([], T0 + 310, gateway=1)["packets"]
        self.assertEqual([5, 6], [p["id"] for p in out])
        text = "\n".join(lines)
        self.assertIn("шлюз 1 перезапустился: команды без результата (5) выдам снова", text)
        self.assertIn("повторяю команду 5", text)
        # Лист так и не пришёл - через t_хран после перезапуска команды выдаются как обычно.
        core2, _ = quiet_server(retry=1800)
        core2.uplink(uplink_body(data_packet(50, 1, int(T0), 60, [(1, [2300])])), T0)
        core2.downlink([], T0, gateway=1, restarted=True)
        core2.queue_command(50, "status", T0)
        self.assertEqual([], core2.downlink([], T0 + 1799, gateway=1)["packets"])
        self.assertEqual([5], [p["id"] for p in core2.downlink([], T0 + 1800, gateway=1)["packets"]])
        # Команда узлу (не листу) не придерживается.
        # Команда узлу (не листу) после перезапуска не придерживается, листу - да.
        core2.queue_command(7, "status", T0 + 1800)
        out = core2.downlink([], T0 + 1801, gateway=1, restarted=True)["packets"]
        self.assertEqual([6], [p["id"] for p in out])

    def test_restart_rehands_only_to_that_gateway(self):
        # Проверка кода (R): команда, пропавшая в ящике перезапущенного шлюза 1,
        # не уходит через шлюз 2 (он мог не знать лист и выбросить её, Н-12).
        core, lines = quiet_server(retry=1800)
        core.uplink(uplink_body(data_packet(50, 1, int(T0), 60, [(1, [2300])])), T0)
        core.queue_command(50, "status", T0)
        core.downlink([], T0, gateway=1)
        core.downlink([], T0 + 30, gateway=1, restarted=True)
        self.assertEqual([], core.downlink([], T0 + 40, gateway=2)["packets"])
        core.uplink(uplink_body(data_packet(50, 2, int(T0) + 60, 60, [(1, [2300])])), T0 + 60)
        self.assertEqual([5], [p["id"] for p in core.downlink([], T0 + 70, gateway=1)["packets"]])
        self.assertNotIn("шлюз 2 перезапустился", "\n".join(lines))

    def test_command_goes_through_gateway_that_hears_leaf(self):
        # Моделирование, зерно 3: команду забирал шлюз, спросивший первым, а до
        # листа от него было 6 прыжков - она терялась по дороге каждые t_хран.
        def packet(core, seq, t, gateway):
            core.uplink({**uplink_body(data_packet(50, seq, int(t), 60, [(1, [2300])])), "gateway": gateway}, t)

        core, _ = quiet_server(retry=1800)
        core.downlink([], T0, gateway=1)
        core.downlink([], T0, gateway=2)
        packet(core, 1, T0, 2)
        packet(core, 1, T0 + 1, 1)  # тот же пакет через дальний шлюз - повтор, выбор не меняет
        core.queue_command(50, "status", T0 + 10)
        self.assertEqual([], core.downlink([], T0 + 30, gateway=1)["packets"])
        self.assertEqual([5], [p["id"] for p in core.downlink([], T0 + 31, gateway=2)["packets"]])
        # Шлюз 2 перезапустился, а лист теперь слышно через шлюз 1 - команда ему.
        self.assertEqual([], core.downlink([], T0 + 60, gateway=2, restarted=True)["packets"])
        packet(core, 2, T0 + 70, 1)
        self.assertEqual([], core.downlink([], T0 + 80, gateway=2)["packets"])
        self.assertEqual([5], [p["id"] for p in core.downlink([], T0 + 81, gateway=1)["packets"]])
        packet(core, 2, T0 + 85, 2)  # тот же пакет услышал и шлюз 2
        # Шлюз 1 выключили: через SILENT_GATEWAY команды забирает оставшийся.
        core.queue_command(50, "poll", T0 + 90)
        self.assertEqual([], core.downlink([], T0 + 80 + ms.SILENT_GATEWAY, gateway=2)["packets"])
        self.assertEqual([6], [p["id"] for p in core.downlink([], T0 + 81 + ms.SILENT_GATEWAY, gateway=2)["packets"]])

    def test_at_most_four_per_poll(self):
        # Проверка кода (R): шлюз берёт из ответа не больше 4 пакетов, лишние
        # выбрасывал, а заглушка считала их выданными и повторяла через 30 мин.
        core, _ = quiet_server(retry=1800)
        for d in range(6):
            core.queue_command(d + 1, "status", T0)
        self.assertEqual([5, 6, 7, 8], [p["id"] for p in core.downlink([], T0, gateway=1)["packets"]])
        self.assertEqual([9, 10], [p["id"] for p in core.downlink([], T0 + 30, gateway=1)["packets"]])

    def test_restart_flag_in_query(self):
        core, lines = quiet_server(retry=1800)
        core.queue_command(1, "status", T0)
        ms.process_downlink_get(core, "/downlink?gateway=1", T0)
        code, body = ms.process_downlink_get(core, "/downlink?gateway=1&restarted=1", T0 + 30)
        self.assertEqual((200, [5]), (code, [p["id"] for p in body["packets"]]))
        code, body = ms.process_downlink_get(core, "/downlink?gateway=x&restarted=1", T0 + 60)
        self.assertEqual((200, []), (code, body["packets"]))  # чужой «шлюз x» - не наши команды

    def test_state_report_shown_as_text(self):
        # Отчёт листа: заряд 3700 мВ, работает 1 ч 2 мин 3 с, перезагрузок 1,
        # доставлено 40, потеряно 2, в памяти 5, замер 10 с, отправка 120 с.
        report = (bytes((1, 0)) + (3700).to_bytes(2, "little") + (3723).to_bytes(4, "little")
                  + (1).to_bytes(2, "little") + (40).to_bytes(4, "little") + (2).to_bytes(4, "little")
                  + (5).to_bytes(2, "little") + (10).to_bytes(4, "little") + (120).to_bytes(4, "little"))
        self.assertEqual(ms.STATE_REPORT_SIZE, len(report))
        r = ms.decode_state_report(report)
        self.assertEqual(120, r["send_period"])
        self.assertIsNone(ms.decode_state_report(report[:-1]))
        self.assertIsNone(ms.decode_state_report(b"\x02" + report[1:]))
        core, lines = quiet_server()
        core.queue_command(1, "status", T0)
        core.downlink([], T0)
        core.uplink(uplink_body(result_packet(1, 21, 5, data=report)), T0 + 10)
        text = "\n".join(lines)
        self.assertIn("заряд 3700 мВ", text)
        self.assertIn("работает 1 ч 2 мин 3 с", text)
        self.assertIn("отправка раз в 120 с", text)
        self.assertIn("заряд 3700 мВ", core.commands[5]["reply"])

    def test_rejected_by_gateway_and_device(self):
        core, _ = quiet_server()
        core.queue_command(1, "poll", T0)
        core.queue_command(1, "reboot", T0)
        core.downlink([], T0)
        core.downlink([(5, "rejected")], T0 + 30)
        self.assertEqual("rejected", core.commands[5]["state"])
        core.uplink(uplink_body(result_packet(1, 19, 6, ms.STATUS_UNKNOWN)), T0 + 40)
        self.assertEqual("rejected", core.commands[6]["state"])
        self.assertEqual([], core.downlink([], T0 + 9999)["packets"])

    def test_busy_keeps_retrying_and_cancel(self):
        core, _ = quiet_server(retry=60)
        core.queue_command(1, "poll", T0)
        core.downlink([], T0)
        core.uplink(uplink_body(result_packet(1, 20, 5, ms.STATUS_BUSY)), T0 + 10)
        self.assertEqual("waiting", core.commands[5]["state"])
        self.assertEqual(1, len(core.downlink([], T0 + 60)["packets"]))
        self.assertTrue(core.cancel(5, T0 + 70))
        self.assertEqual([], core.downlink([], T0 + 999)["packets"])

    def test_console(self):
        core, _ = quiet_server()
        self.assertEqual("", ms.console_command(core, "cmd 1 period 600", T0))
        self.assertEqual("", ms.console_command(core, "cmd 1 sensor 2 off", T0))
        self.assertEqual("", ms.console_command(core, "cmd 1 poll", T0))
        self.assertEqual("", ms.console_command(core, "cmd 1 status", T0))
        self.assertIn("не понял", ms.console_command(core, "cmd 1 sensor 2 maybe", T0))
        self.assertIn("ошибка", ms.console_command(core, "cmd 1 period 0", T0))
        self.assertIsNone(ms.console_command(core, "quit", T0))
        listing = ms.console_command(core, "list", T0)
        self.assertIn("5: устройство 1, сменить период отправки: 600 с - ждёт", listing)
        self.assertIn("выключить датчик 2 (влажность)", listing)
        self.assertEqual(4, len(core.commands))

    def test_gateway_online(self):
        core, _ = quiet_server(poll=30)
        self.assertIsNone(core.state(T0)["gateway"]["last_poll_ago"])
        core.downlink([], T0)
        self.assertTrue(core.state(T0 + 60)["gateway"]["online"])
        g = core.state(T0 + 61)["gateway"]
        self.assertFalse(g["online"])
        self.assertEqual(61, g["last_poll_ago"])


class MatrixNode(unittest.TestCase):
    def test_documented_packets(self):
        core = ms.MockServer(first_id=0x1234, out=lambda _: None)
        core.seq = 0x100
        ms.console_command(core, "cmd 5 text Привет", T0)
        ms.console_command(core, "cmd 5 raw 81 FF0000", T0)
        packets = core.downlink([], T0)["packets"]
        self.assertEqual(bytes.fromhex("01 24 00 00 01 01 04 05 00 34 12 1E 50 0C "
                                       "D0 9F D1 80 D0 B8 D0 B2 D0 B5 D1 82"),
                         base64.b64decode(packets[0]["data"]))
        self.assertEqual(bytes.fromhex("01 24 00 00 02 01 04 05 00 35 12 1E 51 03 FF 00 00"),
                         base64.b64decode(packets[1]["data"]))

    def test_values(self):
        core, _ = quiet_server()
        for code, value in [(80, "00"), (80, "d0"), (81, "ff00"), (82, "03"), (83, ""),
                            (84, "00"), (84, "29"), (85, "1300"), (85, "e903"), (87, "01")]:
            with self.assertRaises(ValueError):
                core.queue_command(5, "custom", T0, code=code, hex_value=value)
        for code, value in [(82, "02"), (83, "000000"), (84, "28"), (85, "e803"), (86, ""), (87, "")]:
            core.queue_command(5, "custom", T0, code=code, hex_value=value)
        self.assertEqual("", ms.console_command(core, "cmd 5 raw 81 FF00", T0))
        self.assertEqual("", ms.console_command(core, "cmd 5 raw 90", T0))
        self.assertEqual(8, len(core.commands))

    def test_wrong_sender_and_repeat(self):
        core, _ = quiet_server(retry=120)
        core.queue_command(5, "custom", T0, code=86)
        core.downlink([], T0)
        core.uplink(uplink_body(result_packet(3, 1, 5)), T0+1)
        self.assertEqual(ms.WAITING, core.commands[5]["state"])
        self.assertEqual(5, core.downlink([], T0+120)["packets"][0]["id"])
        core.uplink(uplink_body(result_packet(5, 1, 5, data=bytes.fromhex("53 26 00 01 01 35 00"))), T0+121)
        self.assertIn("GPIO38, светодиодов 256, RMT включён, максимум пикселей 53", core.commands[5]["reply"])
        self.assertFalse(core.downlink([], T0+300)["packets"])

    def test_invalid_time_does_not_block_result(self):
        core, _ = quiet_server()
        core.queue_command(5, "custom", T0, code=81, hex_value="FFFFFF")
        bad = data_packet(1, 1, 0xffffffff, 10, [(1, [1])])
        _, result = core.uplink(uplink_body(bad, result_packet(5, 2, 5)), T0)
        self.assertEqual(1, result["bad"])
        self.assertEqual(ms.DONE, core.commands[5]["state"])


class OverHttp(unittest.TestCase):
    """Настоящий сервер на свободном порту: запросы как от шлюза и от панели."""

    @classmethod
    def setUpClass(cls):
        cls.core = ms.MockServer(first_id=100, out=lambda s: None)
        cls.server = ms.make_server("127.0.0.1", 0, cls.core)
        cls.base = f"http://127.0.0.1:{cls.server.server_port}"
        cls.thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()

    def request(self, path, data=None, ctype="application/json"):
        body = None if data is None else (data if isinstance(data, bytes) else json.dumps(data).encode())
        req = urllib.request.Request(self.base + path, data=body)
        if body is not None:
            req.add_header("Content-Type", ctype)
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status, r.headers.get_content_type(), r.read()
        except urllib.error.HTTPError as e:
            with e:
                return e.code, e.headers.get_content_type(), e.read()

    def test_matrix(self):
        data = {"device": 5, "kind": "custom", "code": 80, "text": "я" * 120}
        for change in ({"device": 0}, {"device": 65535}, {"code": 63}, {"code": 32768},
                       {"text": "я" * 121}, {"hex": "FF"}, {"text": ""}):
            self.assertEqual(400, self.request("/api/command", {**data, **change})[0])
        status, _, body = self.request("/api/command", data)
        self.assertEqual(200, status)
        cid = json.loads(body)["id"]
        packets = json.loads(self.request("/downlink?gateway=2")[2])["packets"]
        packet = next(p for p in packets if p["id"] == cid)
        self.assertEqual(254, len(base64.b64decode(packet["data"])))
        m = bytes.fromhex("4D 00 FF 50 00 00 00 00 05 08 F0") + ("я" * 10).encode()
        answer = bytearray(result_packet(5, 401, cid, data=m))
        answer[1] = 0x15
        self.request("/uplink", uplink_body(answer))
        state = json.loads(self.request("/api/state")[2])
        result = next(c for c in state["commands"] if c["id"] == cid)
        self.assertEqual("done", result["state"])
        self.assertIn("бегущая строка, цвет #FF5000", result["reply"])
        self.assertIn("яяя...» (240 байт)", result["reply"])

    def test_uplink_example_file(self):
        example = (Path(__file__).resolve().parent / "example_uplink.json").read_bytes()
        code, _, body = self.request("/uplink", example)
        self.assertEqual(200, code)
        ans = json.loads(body)
        self.assertEqual(0, ans["bad"])
        self.assertEqual(2, ans["accepted"] + ans["duplicates"])
        # curl -d без заголовка шлёт form-urlencoded: тоже принимаем
        code, _, _ = self.request("/uplink", example, "application/x-www-form-urlencoded")
        self.assertEqual(200, code)

    def test_panel_and_api(self):
        code, ctype, body = self.request("/")
        self.assertEqual((200, "text/html"), (code, ctype))
        self.assertIn("заглушка сервера", body.decode("utf-8"))
        self.assertEqual(200, self.request("/app.js")[0])
        self.assertEqual(404, self.request("/../mock_server.py")[0])
        code, _, body = self.request("/api/command", {"device": 1, "kind": "period", "value": 120})
        self.assertEqual(200, code)
        cmd_id = json.loads(body)["id"]
        self.assertEqual(415, self.request("/api/command", b'{"device":1,"kind":"poll"}', "text/plain")[0])
        self.assertEqual(400, self.request("/api/command", {"device": 1, "kind": "fly"})[0])
        code, _, body = self.request("/downlink")
        self.assertIn(cmd_id, [p["id"] for p in json.loads(body)["packets"]])
        code, _, body = self.request(f"/downlink?gateway=1&sent={cmd_id}")
        self.assertEqual(200, code)
        state = json.loads(self.request("/api/state")[2])
        mine = [c for c in state["commands"] if c["id"] == cmd_id][0]
        self.assertEqual("отправлена шлюзом", mine["state_text"])
        self.assertTrue(state["gateway"]["online"])
        self.assertEqual(400, self.request("/downlink?sent=abc")[0])

    def test_export_csv_and_tsv(self):
        pkt = data_packet(321, 77, 60, 60, [(1, [2345, 2350]), (2, [0xFFFF, 4100])])
        self.request("/uplink", uplink_at("2026-12-18T10:05:00Z", pkt))
        code, ctype, body = self.request("/export.csv")
        self.assertEqual((200, "text/csv"), (code, ctype))
        self.assertTrue(body.startswith(b"\xef\xbb\xbf"))
        lines = body.decode("utf-8-sig").split("\r\n")
        head = lines[0].split(";")
        self.assertEqual(["Устройство", "Пакет", "Время замера", "Время примерное"], head[:4])
        self.assertIn("температура, °C", head)
        self.assertEqual(["Заряд, %", "RSSI", "SNR", "Канал", "Время приёма"], head[-5:])
        mine = [ln.split(";") for ln in lines[1:] if ln.startswith("321;77;")]
        self.assertEqual(2, len(mine))
        t, h = head.index("температура, °C"), head.index("влажность, %")
        self.assertEqual(("23,45", ""), (mine[0][t], mine[0][h]))   # запятая; «нет значения» - пусто
        self.assertEqual(("23,50", "41,00"), (mine[1][t], mine[1][h]))
        self.assertEqual("9,25", mine[0][head.index("SNR")])
        with urllib.request.urlopen(self.base + "/export.csv", timeout=5) as r:
            self.assertIn("attachment", r.headers.get("Content-Disposition"))
            self.assertIn(".csv", r.headers.get("Content-Disposition"))
        code, ctype, body = self.request("/export.tsv")
        self.assertEqual((200, "text/plain"), (code, ctype))
        text = body.decode("utf-8")
        self.assertTrue(text.startswith("Устройство\tПакет\t"))
        self.assertIn("321\t77\t", text)

    def test_downlink_post_reports(self):
        code, _, body = self.request("/api/command", {"device": 2, "kind": "status"})
        cmd_id = json.loads(body)["id"]
        self.request("/downlink")
        code, _, _ = self.request("/downlink", {"gateway": 1, "reports": [{"id": cmd_id, "status": "rejected"}]})
        self.assertEqual(200, code)
        self.assertEqual("rejected", self.core.commands[cmd_id]["state"])
        self.assertEqual(400, self.request("/downlink", {"reports": [{"id": "x"}]})[0])


class FakePort:
    """Порт в памяти: отдаёт заданные строки кусками, как настоящий с таймаутом,
    и запоминает ответы. Строки кончились - взводит stop."""

    def __init__(self, chunks, stop):
        self.chunks = list(chunks)
        self.stop = stop
        self.written = b""

    def readline(self):
        if not self.chunks:
            self.stop.set()
            return b""
        return self.chunks.pop(0)

    def write(self, data):
        self.written += data

    def flush(self):
        pass


class OverUsb(unittest.TestCase):
    """Канал USB: строки @HELLO, @UP, @POLL - то же, что запросы по HTTP."""

    def test_bad_line_does_not_stop_usb(self):
        # Проверка кода (R): время из года 1 ронял поток USB (OverflowError).
        core, lines = quiet_server()
        body = {"gateway": 1, "packets": [{"received_at": "0001-01-01T00:00:00Z", "data": b64(EXAMPLE_48)}]}
        stop = threading.Event()
        port = FakePort([("@UP " + json.dumps(body) + "\n").encode(), b"@HELLO 1\n"], stop)
        ms.pump_serial(core, port, stop, now=lambda: T0)
        self.assertEqual(f"@OK 200 {int(T0)}\n@OK 200 {int(T0)}\n".encode(), port.written)
        self.assertEqual(T0, ms.parse_time("9999-12-31T23:59:59Z", T0))
        self.assertEqual(T0, ms.parse_time("1969-12-31T23:59:59Z", T0))
        # Любая другая ошибка внутри - ответ @ERR, канал работает дальше.
        orig = ms.handle_serial_line
        ms.handle_serial_line = lambda *a: 1 / 0
        try:
            port = FakePort([b"@HELLO 1\n", b"@HELLO 1\n"], stop := threading.Event())
            ms.pump_serial(core, port, stop, now=lambda: T0)
        finally:
            ms.handle_serial_line = orig
        self.assertEqual(b"@ERR internal\n@ERR internal\n", port.written)

    def test_option_ranges(self):
        for lo, hi, bad in ((1, 65535, "0"), (1, 65535, "70000"), (0, 15, "16")):
            with self.assertRaises(ms.argparse.ArgumentTypeError):
                ms.int_in(lo, hi)(bad)
        self.assertEqual(15, ms.int_in(0, 15)("15"))

    def test_hello_and_time(self):
        core, lines = quiet_server()
        self.assertEqual(f"@OK 200 {int(T0)}", ms.handle_serial_line(core, "@HELLO 1\r\n", T0 + 0.7))
        self.assertIn("шлюз 1 подключился по USB", lines[-1])

    def test_uplink_accepted_duplicate_bad(self):
        core, lines = quiet_server()
        up = "@UP " + json.dumps(uplink_body(EXAMPLE_48))
        self.assertEqual(f"@OK 200 {int(T0)}", ms.handle_serial_line(core, up + "\r\n", T0))
        self.assertIn("температура 23,45 °C", lines[-1])
        self.assertIn("через USB", lines[-1])
        self.assertEqual("USB", core.rows[0]["source"])
        self.assertEqual(f"@OK 200 {int(T0) + 5}", ms.handle_serial_line(core, up, T0 + 5))
        self.assertEqual(1, core.stats["duplicates"])
        self.assertEqual(5, len(core.rows))
        self.assertEqual(f"@OK 400 {int(T0)}", ms.handle_serial_line(core, "@UP {не json", T0))
        self.assertEqual(f"@OK 400 {int(T0)}", ms.handle_serial_line(core, '@UP {"gateway": 1}', T0))
        self.assertEqual(f"@OK 400 {int(T0)}", ms.handle_serial_line(core, "@UP", T0))
        # тот же пакет по Wi-Fi - повтор: отсев общий
        self.assertEqual(1, core.uplink(uplink_body(EXAMPLE_48), T0 + 9)[1]["duplicates"])

    def test_poll_with_reports(self):
        core, _ = quiet_server()
        core.queue_command(1, "poll", T0)
        core.queue_command(2, "status", T0)
        reply = ms.handle_serial_line(core, "@POLL /downlink?gateway=1", T0)
        word, code, unix, body = reply.split(" ", 3)
        self.assertEqual(("@DOWN", "200", str(int(T0))), (word, code, unix))
        self.assertEqual([5, 6], [p["id"] for p in json.loads(body)["packets"]])
        reply = ms.handle_serial_line(core, "@POLL /downlink?gateway=1&sent=5&rejected=6", T0 + 30)
        self.assertEqual(f'@DOWN 200 {int(T0) + 30} {{"packets":[]}}', reply)
        self.assertEqual("sent", core.commands[5]["state"])
        self.assertEqual("rejected", core.commands[6]["state"])
        g = core.state(T0 + 31)["gateway"]
        self.assertTrue(g["online"])
        self.assertEqual("USB", g["channel"])
        self.assertTrue(ms.handle_serial_line(core, "@POLL /downlink?sent=abc", T0).startswith("@DOWN 400 "))
        self.assertTrue(ms.handle_serial_line(core, "@POLL /other", T0).startswith("@DOWN 404 "))
        core.downlink([], T0 + 40)                 # потом спросил по Wi-Fi
        self.assertEqual("Wi-Fi", core.state(T0 + 41)["gateway"]["channel"])

    def test_unknown_and_log(self):
        core, lines = quiet_server()
        self.assertEqual("@ERR unknown", ms.handle_serial_line(core, "@FLY 1", T0))
        self.assertIsNone(ms.handle_serial_line(core, "Узел 1 запущен\r\n", T0))
        self.assertEqual("плата: Узел 1 запущен", lines[-1])
        self.assertEqual("плата: Узел 1 запущен", core.log[-1]["text"])
        self.assertIsNone(ms.handle_serial_line(core, "\r\n", T0))

    def test_reader_loop_one_exchange(self):
        core, lines = quiet_server()
        core.queue_command(1, "poll", T0)
        stop = threading.Event()
        up = ("@UP " + json.dumps(uplink_body(EXAMPLE_48)) + "\r\n").encode()
        port = FakePort([b"boot ok\r\n", b"@HELLO 1\r\n", up[:20], up[20:],   # строка пришла по кускам
                         b"", b"@POLL /downlink?gateway=1\n"], stop)
        ms.pump_serial(core, port, stop, now=lambda: T0)
        answers = port.written.decode().split("\n")
        self.assertEqual("", answers[-1])          # каждый ответ кончается \n
        self.assertEqual(f"@OK 200 {int(T0)}", answers[0])
        self.assertEqual(f"@OK 200 {int(T0)}", answers[1])
        self.assertTrue(answers[2].startswith(f"@DOWN 200 {int(T0)} "))
        self.assertEqual([5], [p["id"] for p in json.loads(answers[2].split(" ", 3)[3])["packets"]])
        self.assertIn("плата: boot ok", lines)
        self.assertEqual(5, len(core.rows))

    def test_auto_port_search(self):
        class P:
            def __init__(self, device, vid, pid):
                self.device, self.vid, self.pid, self.description = device, vid, pid, "порт"
        one = [P("COM3", None, None), P("COM8", 0x303A, 0x1001)]
        self.assertEqual(("COM8", ""), ms.find_port("auto", lambda: one))
        self.assertEqual(("COM5", ""), ms.find_port("COM5", lambda: one))
        port, text = ms.find_port("auto", lambda: one[:1])
        self.assertIsNone(port)
        self.assertIn("COM3", text)
        port, text = ms.find_port("auto", lambda: one + [P("COM9", 0x303A, 0x1001)])
        self.assertIsNone(port)
        self.assertIn("--serial COM5", text)
        self.assertIn("Arduino IDE", ms.open_error_text("COM8", PermissionError(13, "Access is denied.")))



class Garbage(unittest.TestCase):
    """T2: случайный JSON, base64 и строки USB не роняют заглушку: ответ 400
    или 200 с подсчётом bad, состояние остаётся годным."""

    SEEDS = (1, 20261221, 0xC0FFEE)

    def random_value(self, rnd, depth=0):
        kind = rnd.randrange(8 if depth < 3 else 5)
        if kind == 0:
            return rnd.randint(-2**40, 2**40)
        if kind == 1:
            return rnd.choice([None, True, False, 1.5, float("1e308")])
        if kind == 2:
            return "".join(chr(rnd.randrange(0x20, 0x500)) for _ in range(rnd.randrange(20)))
        if kind == 3:  # base64 - правильный или испорченный пакет
            pkt = bytes(rnd.randrange(256) for _ in range(rnd.randrange(300)))
            text = b64(pkt)
            if text and rnd.random() < 0.5:
                i = rnd.randrange(len(text))
                text = text[:i] + rnd.choice("!*=-_ \n") + text[i + 1:]
            return text
        if kind == 4:
            return b64(data_packet(rnd.randrange(65536), rnd.randrange(65536), rnd.randrange(2**32),
                                   10 * rnd.randrange(1, 256), [(1, [rnd.randrange(65536)])]))
        if kind == 5:
            return [self.random_value(rnd, depth + 1) for _ in range(rnd.randrange(4))]
        keys = ["packets", "data", "gateway", "received_at", "rssi", "snr", "x", "reports", "id", "status"]
        return {rnd.choice(keys): self.random_value(rnd, depth + 1) for _ in range(rnd.randrange(5))}

    def check_state(self, core):
        json.dumps(core.state(T0), ensure_ascii=False)  # панель по-прежнему строится
        core.export_table()

    def test_random_uplink(self):
        for seed in self.SEEDS:
            rnd = random.Random(seed)
            core, _ = quiet_server()
            for _ in range(2000):
                body = self.random_value(rnd)
                if rnd.random() < 0.6:
                    items = [{"data": self.random_value(rnd) if rnd.random() < 0.3 else
                              b64(bytes(rnd.randrange(256) for _ in range(rnd.randrange(260)))),
                              "received_at": self.random_value(rnd), "rssi": self.random_value(rnd),
                              "snr": self.random_value(rnd)} for _ in range(rnd.randrange(4))]
                    body = {"gateway": self.random_value(rnd), "packets": items}
                text = json.dumps(body)
                if rnd.random() < 0.3:  # порча самого текста
                    i = rnd.randrange(len(text) + 1)
                    text = text[:i] + chr(rnd.randrange(0x20, 0x7F)) + text[i:]
                code, reply = ms.process_uplink(core, text.encode(), T0)
                self.assertIn(code, (200, 400), (seed, text))
                if code == 200:
                    self.assertEqual({"accepted", "duplicates", "bad"}, set(reply))
            self.check_state(core)

    def test_random_bytes_body(self):
        rnd = random.Random(7)
        core, _ = quiet_server()
        for _ in range(3000):
            data = bytes(rnd.randrange(256) for _ in range(rnd.randrange(200)))
            code, _ = ms.process_uplink(core, data, T0)
            self.assertEqual(400, ms.process_uplink(core, b"\xff\xfe", T0)[0])
            self.assertIn(code, (200, 400))

    def test_random_downlink_queries_and_usb_lines(self):
        for seed in self.SEEDS:
            rnd = random.Random(seed)
            core, _ = quiet_server()
            core.queue_command(1, "status", T0)
            alphabet = "/downlink?gateway=&sent=,rejected=restarted=1x%0-9 \t@#"
            for _ in range(2000):
                q = "".join(rnd.choice(alphabet) for _ in range(rnd.randrange(60)))
                code, reply = ms.process_downlink_get(core, q, T0)
                self.assertIn(code, (200, 400, 404), q)
                if code == 200:
                    self.assertIsInstance(reply["packets"], list)
                line = rnd.choice(["@UP ", "@POLL ", "@HELLO ", "@", ""]) + "".join(
                    chr(rnd.randrange(0x20, 0x500)) for _ in range(rnd.randrange(80)))
                out = ms.handle_serial_line(core, line, T0)
                self.assertTrue(out is None or out.startswith("@"), line)
            self.check_state(core)


class ConsoleTest(unittest.TestCase):
    def test_stopped_window_does_not_stop_the_program(self):
        go, got = threading.Event(), []

        class Window:  # выделен текст: печать ждёт, пока выделение не снимут
            def write(self, text):
                go.wait(5)
                got.append(text)

            def flush(self):
                pass

        console = ms.Console(Window())
        start = time.monotonic()
        for i in range(1000):
            console.write(f"{i}\n")
        self.assertLess(time.monotonic() - start, 1)
        self.assertEqual([], got)
        go.set()
        console.close()
        self.assertEqual("".join(f"{i}\n" for i in range(1000)), "".join(got))


class ReplacedCommandTest(unittest.TestCase):
    def test_new_setting_replaces_old_one(self):
        core, _ = quiet_server()
        old = core.queue_command(1, "period", T0, value=60)
        other = [core.queue_command(1, "measure", T0, value=60), core.queue_command(2, "period", T0, value=60),
                 core.queue_command(1, "sensor", T0, code=1, on=False), core.queue_command(1, "status", T0)]
        off = core.queue_command(1, "sensor", T0, code=2, on=False)
        core.downlink([], T0, gateway=2)
        new = core.queue_command(1, "period", T0 + 1, value=30)
        on = core.queue_command(1, "sensor", T0 + 1, code=2, on=True)
        core.queue_command(1, "status", T0 + 1)
        for cid in (old, off):
            self.assertEqual(ms.CANCELLED, core.commands[cid]["state"])
        for cid in other + [new, on]:
            self.assertNotEqual(ms.CANCELLED, core.commands[cid]["state"])
        ids = set()
        for k in range(3):
            ids |= {p["id"] for p in core.downlink([], T0 + core.retry + 1 + k, gateway=2)["packets"]}
        self.assertFalse(ids & {old, off})
        self.assertLessEqual({new, on}, ids)


class SeveralGatewaysTest(unittest.TestCase):
    def test_board_finds_server_by_udp(self):
        sock = ms.start_finder("127.0.0.1", 0)
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as board:
                board.settimeout(3)
                board.sendto(b"garbage", sock.getsockname())
                board.sendto(b"LoRaMesh?", sock.getsockname())
                data, addr = board.recvfrom(64)
                self.assertEqual((b"LoRaMesh!", sock.getsockname()), (data, addr))
        finally:
            sock.close()

    def test_command_goes_to_another_gateway_when_restarted_one_vanishes(self):
        core, _ = quiet_server()
        cid = core.queue_command(9, "status", T0)
        self.assertEqual(1, len(core.downlink([], T0, gateway=3)["packets"]))
        core.downlink([], T0 + 5, gateway=2)
        core.restarts[3] = T0 + 10  # шлюз 3 перезапустился, но команду забрать не успел
        core.commands[cid].update(handed=None, after_restart=3)
        self.assertEqual([], core.downlink([], T0 + 20, gateway=2)["packets"])
        got = core.downlink([], T0 + 11 + core.retry, gateway=2)["packets"]
        self.assertEqual([cid], [p["id"] for p in got])

    def test_command_follows_device_to_the_gateway_that_hears_it_now(self):
        """У шлюза 2 пропал Wi-Fi: как только пакет узла 3 принёс шлюз 4, команда идёт через 4."""
        core, _ = quiet_server()
        core.via[3] = 2
        core.downlink([], T0, gateway=2)
        cid = core.queue_command(3, "status", T0 + 1)
        self.assertEqual([], core.downlink([], T0 + 2, gateway=4)["packets"])
        core.via[3] = 4
        self.assertEqual([cid], [p["id"] for p in core.downlink([], T0 + 30, gateway=4)["packets"]])
        cid = core.queue_command(9, "status", T0 + 31)  # устройство ещё никто не слышал - любому
        self.assertEqual([cid], [p["id"] for p in core.downlink([], T0 + 32, gateway=2)["packets"]])
        core.via[3] = 2                                  # шлюз 2 замолчал насовсем
        cid = core.queue_command(3, "poll", T0 + 33)
        self.assertEqual([cid], [p["id"] for p in core.downlink([], T0 + 33 + ms.SILENT_GATEWAY, gateway=4)["packets"]])

    def test_panel_lists_gateways_that_poll_now(self):
        core, _ = quiet_server()
        core.downlink([], T0, gateway=2)
        core.downlink([], T0 + 50, gateway=4)
        core.downlink([], T0 + 50, gateway="?")
        self.assertEqual([2, 4], core.state(T0 + 50)["gateway"]["numbers"])
        self.assertEqual([4], core.state(T0 + 90)["gateway"]["numbers"])


if __name__ == "__main__":
    unittest.main()
