# Проверка сервера: ведёт себя как наш шлюз и смотрит, верно ли отвечает сервер.
# Нужен только Python 3.9+. Запуск:
#   python check_server.py http://адрес-сервера/путь
# (к адресу дописываются /uplink и /downlink, как это делает шлюз).
# ВНИМАНИЕ: запускать на тестовом стенде - в базу попадут пробные замеры
# устройства 5 сети 1, а команды, ждущие в очереди, будут выданы проверке.
import json
import http.client
import os
import sys
import time
from urllib.parse import urlsplit

HERE = os.path.dirname(os.path.abspath(__file__))
GATEWAY = 65000  # номер пробного шлюза, настоящих с таким номером нет


def request(base, method, path, body=None):
    u = urlsplit(base)
    c = http.client.HTTPConnection(u.hostname, u.port or 80, timeout=10)
    data = None if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode())
    started = time.time()
    c.request(method, u.path.rstrip("/") + path, data,
              {"Content-Type": "application/json"} if data is not None else {})
    r = c.getresponse()
    text = r.read()
    took = time.time() - started
    c.close()
    return r.status, {k.lower(): v for k, v in r.getheaders()}, text, took


def main():
    if len(sys.argv) != 2 or not sys.argv[1].startswith("http://"):
        sys.exit("Нужен адрес: python check_server.py http://192.168.1.10:8080\n"
                 "Только http://: прошивка шлюза https пока не умеет.")
    base = sys.argv[1]
    with open(os.path.join(HERE, "test_vectors.json"), encoding="utf-8") as f:
        good = json.load(f)["measurements"][0]["base64"]
    failed = []

    def check(name, ok, detail=""):
        print(("  верно   " if ok else "  ОШИБКА  ") + name + (f" - {detail}" if detail and not ok else ""))
        if not ok:
            failed.append(name)

    def up(*datas):
        return {"gateway": GATEWAY, "source": "lora", "packets": [
            {"received_at": "2026-12-21T10:05:00Z", "rssi": -87, "snr": 7.5, "data": d} for d in datas]}

    print("POST /uplink")
    s, h, t, took = request(base, "POST", "/uplink", up(good))
    check("хороший пакет - ответ 2xx", 200 <= s < 300, f"ответ {s}: {t[:200]!r}")
    check("ответ быстрее 3 с", took < 3, f"{took:.1f} с")
    check("есть верный заголовок Date (по нему шлюз ставит часы)", "date" in h)
    s, _, t, _ = request(base, "POST", "/uplink", up(good))
    check("тот же пакет ещё раз - тоже 2xx, а не ошибка", 200 <= s < 300, f"ответ {s}")
    s, _, t, _ = request(base, "POST", "/uplink", up("AQID", good))
    check("испорченный пакет рядом с хорошим - всё равно 2xx", 200 <= s < 300, f"ответ {s}")
    body = up(good)
    body["packets"][0]["received_at"] = None
    s, _, t, _ = request(base, "POST", "/uplink", body)
    check("received_at = null - 2xx", 200 <= s < 300, f"ответ {s}")
    s, _, t, _ = request(base, "POST", "/uplink", b"{not json")
    check("не JSON - ответ 4xx", 400 <= s < 500, f"ответ {s}")

    print("GET /downlink")
    for query in (f"?gateway={GATEWAY}&restarted=1", f"?gateway={GATEWAY}&sent=1,2&rejected=3", f"?gateway={GATEWAY}"):
        s, h, t, took = request(base, "GET", "/downlink" + query)
        check(f"{query} - ответ 200", s == 200, f"ответ {s}: {t[:200]!r}")
        check("  есть Content-Length, нет Transfer-Encoding: chunked",
              "content-length" in h and "transfer-encoding" not in h, str(h))
        check("  ответ быстрее 3 с и короче 2048 байт", took < 3 and len(t) < 2048, f"{took:.1f} с, {len(t)} байт")
        try:
            packets = json.loads(t)["packets"]
            ok = isinstance(packets, list) and len(packets) <= 4 and all(
                isinstance(p["id"], int) and isinstance(p["data"], str) for p in packets)
        except (ValueError, KeyError, TypeError):
            ok = False
        check('  тело {"packets":[{"id":число,"data":"base64"}]}, не больше 4', ok, repr(t[:200]))
    print()
    print("ВСЁ ВЕРНО" if not failed else f"ОШИБОК: {len(failed)}")
    print("Проверьте глазами: пробный замер устройства 5 (23,45 °C, 21.12.2026 10:00:00 UTC) записан один раз.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
