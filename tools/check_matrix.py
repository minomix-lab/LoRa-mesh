"""Проверка очереди, байтов, настоящего Node и ответов без физических плат."""
import base64
import json
from pathlib import Path
import subprocess
import tempfile

import mock_server as ms


def test_node(proc):
    server = ms.MockServer(first_id=1, out=lambda line: None)
    server.seq = 1000
    now = 1800000000

    def exchange(packet):
        proc.stdin.write(packet.hex() + "\n")
        proc.stdin.flush()
        line = proc.stdout.readline().strip()
        assert line, "Имитатор остановился"
        return None if line == "-" else bytes.fromhex(line)

    def send(code, value=b"", status=0, repeat=False):
        nonlocal now
        now += 1
        cid = server.queue_command(5, "custom", now, code=code, hex_value=value.hex(), raw=status != 0)
        packet = base64.b64decode(server.downlink([], now, gateway=2)["packets"][0]["data"])
        answer = exchange(packet)
        assert answer, (code, value)
        result = ms.decode_result(answer)
        assert result["id"] == cid and result["status"] == status, result
        cmd = server.commands[cid]
        server.uplink({"gateway": 2, "packets": [{"data": base64.b64encode(answer).decode()}]}, now)
        assert cmd["state"] == (ms.DONE if not status else ms.REJECTED)
        if not status:
            assert "неизвестный формат" not in cmd["reply"] and cmd["reply"]
        if repeat:
            again = ms.decode_result(exchange(server.build(cmd)))
            assert again["id"] == cid and not again["data"] and not again["status"]
        return result["data"]

    for target in (3, 7):
        packet = ms.encode_command(1, ms.ROLE_GATEWAY, 0, target, 4, target, 900, 30, 87)
        assert exchange(packet) is None
    foreign = ms.encode_command(2, ms.ROLE_GATEWAY, 0, 10, 4, 5, 902, 30, 87)
    assert exchange(foreign) is None
    system = ms.encode_command(1, ms.ROLE_GATEWAY, 0, 11, 4, 5, 903, 30, 5)
    report = ms.decode_state_report(ms.decode_result(exchange(system))["data"])
    assert report["role"] == ms.ROLE_NODE
    assert send(80, "Привет".encode()) == bytes.fromhex("4d00ff500000000005080c") + "Привет".encode()
    assert send(80, ("я" * 120).encode())[10:] == bytes([240]) + ("я" * 10).encode()
    assert send(80, b"A" * 21 + b"B")[11:] == b"A" * 21
    oversized = ms.encode_command(1, ms.ROLE_GATEWAY, 0, 123, 4, 5, 901, 30, 80, b"A" * 241)
    assert ms.decode_result(exchange(oversized))["status"] == 2
    for value in (b"", b"\0", b"\xc0\x80", b"\xed\xa0\x80", b"\xf4\x90\x80\x80", b"\xd0"):
        send(80, value, 2)
    assert send(81, b"\x33\x22\x11")[2:5] == b"\x33\x22\x11"
    assert send(82, b"\1")[1] == 1
    assert send(80, b"Hi")[1] == 0
    assert send(82, b"\2")[1] == 2
    assert send(83, bytes(3))[1] == 3
    assert send(80, b"Hello")[1] == 3
    assert send(82, b"\0")[1] == 0
    assert send(84, b"\x28")[8] == 40
    send(85, b"\xe8\x03")
    for code, value in [(81, b"\0\0"), (82, b"\3"), (83, b""), (84, b"\0"), (84, b"\x29"),
                        (85, b"\x13\0"), (85, b"\xe9\x03"), (86, b"x"), (87, b"x")]:
        send(code, value, 2)
    send(90, status=1)
    assert send(86) == bytes.fromhex("53 26 00 01 01 35 00")
    layouts = [send(87, repeat=True)[9] for _ in range(16)]
    assert sorted(layouts) == list(range(16)) and layouts[-1] == 8
    print("OK: сервер -> LoRaMesh Node #5 -> MatrixProtocol -> сервер, команды 80-87 и повторы")


def test_relay(exe):
    server = ms.MockServer(first_id=1, out=lambda line: None)
    cid = server.queue_command(5, "custom", 1, code=80, text="Привет, mesh!")
    body = json.dumps(server.downlink([], 2, gateway=2))
    output = subprocess.check_output([str(exe), "relay"], input=body + "\n", text=True)
    for line in output.splitlines():
        assert server.uplink(json.loads(line), 10)[0] == 200
    assert "Привет, mesh!" in server.commands[cid]["reply"], output
    print("OK: сервер -> Gateway #2 -> узел #3 -> Daria #5 -> узел #3 -> Gateway #2 -> сервер")


if __name__ == "__main__":
    root = Path(__file__).resolve().parents[1]
    src = root / "LoRaMesh" / "src"
    locations = [Path.home() / "OneDrive" / "Documents", Path.home() / "Documents", Path.home()]
    includes = [p / "Arduino/libraries/ArduinoJson/src" for p in locations]
    arduino = next((p for p in includes if (p / "ArduinoJson.h").is_file()), None)
    if not arduino:
        raise SystemExit("Не найдена ArduinoJson 7 в папке Arduino/libraries")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "matrix_sim.exe"
        files = ["airtime", "commands", "dedup", "forwarder", "mailbox", "node",
                 "packet", "payloads", "timekeeper", "gateway", "uplink"]
        subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-I", str(arduino), "-I", str(src), "-I", str(root / "tests"),
                        str(root / "tools/matrix_sim.cpp"),
                        *(str(src / (f + ".cpp")) for f in files),
                        "-o", str(exe)], check=True)
        with subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as child:
            test_node(child)
        test_relay(exe)
