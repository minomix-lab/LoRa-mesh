"""Готовые прошивки для проверок: собрать заранее и загрузить одной командой.

  flash.cmd                    - список прошивок и подключённых портов
  flash.cmd build              - собрать все (в четыре потока), ничего не загружая
  flash.cmd node4-8266 COM7    - загрузить; если прошивка устарела - сначала собрать

Скетчи в проекте не меняются: настройка (номер платы, «стою далеко») правится
в копии во временной папке. Пароль Wi-Fi шлюза берётся из secrets.h рядом со
скетчем Gateway или из Documents/Arduino/Gateway; в проект он не попадает.

Прошивки show-... - для показа: режим «стол» (kLongRange = false, SF7). Он
включается в копии библиотеки, поэтому прошивки «дальности» остаются готовыми.
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# У рабочей копии (.claude/worktrees/имя) своя папка: её прошивки не путаются с основными.
WORK = Path(tempfile.gettempdir()) / ("LoRaMesh-flash" + (f"-{ROOT.name}" if "worktrees" in ROOT.parts else ""))
S3 = "esp32:esp32:lilygo_t3s3:CDCOnBoot=cdc,Revision=Radio_SX1262"
ESP8266 = "esp8266:esp8266:nodemcuv2"

# имя: (скетч, плата, замены настроек, пояснение)
VARIANTS = {
    "node1": ("Node", S3, {"DEVICE_ID": "1", "SIMULATE_FAR": "false"}, "LilyGo, узел 1"),
    "node3-far": ("Node", S3, {"DEVICE_ID": "3", "SIMULATE_FAR": "true"}, "LilyGo, узел 3, «стою далеко»"),
    "leaf": ("Leaf", S3, {"DEVICE_ID": "1", "REAL_SLEEP": "false"}, "LilyGo, лист 1"),
    "gateway": ("Gateway", S3, {"DEVICE_ID": "2", "LEAF_FAR": "false"}, "LilyGo, шлюз 2"),
    "gateway-far": ("Gateway", S3, {"DEVICE_ID": "2", "LEAF_FAR": "true"}, "LilyGo, шлюз 2, листы слышит только через узел"),
    "node4-8266": ("Node", ESP8266, {"DEVICE_ID": "4", "SIMULATE_FAR": "false"}, "ESP8266, узел 4"),
    "leaf6-8266": ("Leaf", ESP8266, {"DEVICE_ID": "6", "REAL_SLEEP": "false"}, "ESP8266, лист 6, сон понарошку"),
    "leaf6-8266-sleep": ("Leaf", ESP8266, {"DEVICE_ID": "6", "REAL_SLEEP": "true"}, "ESP8266, лист 6, настоящий сон (провод D0-RST)"),
    "selftest": ("T3S3_SelfTest", S3, {}, "LilyGo, самотест новой платы"),
    "find-sensor": ("SensorFinder", S3, {}, "LilyGo, искалка датчика BME280 или BMP280"),
    "noise": ("NoiseMeter", S3, {}, "LilyGo, измеритель шума: только слушает, числа на экране"),
    "show-gateway": ("Gateway", S3, {"DEVICE_ID": "2", "LEAF_FAR": "true"}, "ПОКАЗ: LilyGo, шлюз 2, лист слышит только через узлы"),
    "show-matrix": ("MatrixNode", S3, {}, "ПОКАЗ: LilyGo с матрицей, узел 5"),
    "show-leaf": ("StandLeaf", S3, {"DEVICE_ID": "1", "REAL_SLEEP": "false", "SOIL_PIN": "-1"}, "ПОКАЗ: LilyGo, лист 1 с датчиком BME280"),
    "show-leaf-demo": ("Leaf", S3, {"DEVICE_ID": "1", "REAL_SLEEP": "false", "TABLE_SEND_S": "30", "SIMULATE_SENSOR_FAILURE": "false"}, "ПОКАЗ: LilyGo, лист 1 без датчика, замеры условные"),
    "show-node3": ("StandNode", S3, {"DEVICE_ID": "3", "SIMULATE_FAR": "false", "LIGHT_PIN": "-1", "AIR_SENSOR": "false"}, "ПОКАЗ: LilyGo, узел 3"),
    "show-node4": ("Node", ESP8266, {"DEVICE_ID": "4", "SIMULATE_FAR": "false"}, "ПОКАЗ: ESP8266, узел 4"),
    # Запас на показ: то, о чём могут попросить на месте.
    "show-gateway-near": ("Gateway", S3, {"DEVICE_ID": "2", "LEAF_FAR": "false"}, "ЗАПАС: LilyGo, шлюз 2, лист слышит напрямую"),
    "show-gateway7": ("Gateway", S3, {"DEVICE_ID": "7", "LEAF_FAR": "false"}, "ЗАПАС: LilyGo, второй шлюз, номер 7"),
    "show-leaf-sleep": ("StandLeaf", S3, {"DEVICE_ID": "1", "REAL_SLEEP": "true", "SOIL_PIN": "-1", "SHOW_SCREEN": "false"}, "ЗАПАС: LilyGo, лист 1, настоящий сон, экран погашен"),
    "show-leaf6": ("Leaf", ESP8266, {"DEVICE_ID": "6", "REAL_SLEEP": "false", "TABLE_SEND_S": "30"}, "ЗАПАС: ESP8266, новый лист 6, замеры условные"),
    # Усложнённый показ: шлюзом становится любая плата, у которой есть Wi-Fi и сервер.
    "show-multi2": ("MultiGateway", S3, {"DEVICE_ID": "2"}, "СЛОЖНЫЙ ПОКАЗ: LilyGo, плата 2, узел или шлюз"),
    "show-multi3": ("MultiGateway", S3, {"DEVICE_ID": "3"}, "СЛОЖНЫЙ ПОКАЗ: LilyGo, плата 3, узел или шлюз"),
    "show-multi4": ("MultiGateway", ESP8266, {"DEVICE_ID": "4"}, "СЛОЖНЫЙ ПОКАЗ: ESP8266, плата 4, узел или шлюз"),
    "show-gateway-any": ("MultiGateway", S3, {"DEVICE_ID": "2", "EMULATE": "false", "LEAF_FAR": "true"}, "ПОКАЗ: LilyGo, шлюз 2 для любой сети Wi-Fi, лист слышит только через узлы"),
    # То же, что show-multi..., но «дальность» (SF10, 14 дБм): имя не с show-, поэтому библиотека
    # без правок. Пакет в эфире вшестеро дольше - условные замеры вдвое реже. Все платы - только far-.
    "far-multi2": ("MultiGateway", S3, {"DEVICE_ID": "2", "SEND_PERIOD_S": "60"}, "ДАЛЕКО: LilyGo, плата 2, узел или шлюз"),
    "far-multi3": ("MultiGateway", S3, {"DEVICE_ID": "3", "SEND_PERIOD_S": "60"}, "ДАЛЕКО: LilyGo, плата 3, узел или шлюз"),
    "far-multi4": ("MultiGateway", ESP8266, {"DEVICE_ID": "4", "SEND_PERIOD_S": "60"}, "ДАЛЕКО: ESP8266, плата 4, узел или шлюз"),
    "far-leaf": ("StandLeaf", S3, {"DEVICE_ID": "1", "REAL_SLEEP": "false", "SOIL_PIN": "-1"}, "ДАЛЕКО: LilyGo, лист 1 с датчиком BME280"),
    "far-matrix": ("MatrixNode", S3, {}, "ДАЛЕКО: LilyGo с матрицей, узел 5"),
    # Устойчивый режим: шлюз говорит с сервером только по кабелю, узлы только передают чужое.
    # Радио то же, что у far-...; к ним подходят node4-8266, far-leaf и far-matrix.
    "usb-gateway": ("Gateway", S3, {"DEVICE_ID": "2", "LEAF_FAR": "false"}, "УСТОЙЧИВЫЙ: LilyGo, шлюз 2, только USB-кабель, без Wi-Fi"),
    "usb-node3": ("Node", S3, {"DEVICE_ID": "3", "SIMULATE_FAR": "false"}, "УСТОЙЧИВЫЙ: LilyGo, узел 3, без Wi-Fi и своих замеров"),
}
LIB_LOCK = threading.Lock()


def set_constants(text, values):
    """Заменить значения «const ... ИМЯ = ...;». Нет такой строки - ошибка."""
    for name, value in values.items():
        text, n = re.subn(rf"^(const \w+ {name} = )[^;]+;", rf"\g<1>{value};", text, flags=re.M)
        if n != 1:
            raise SystemExit(f"в скетче не нашлась настройка {name}")
    return text


def library(name):
    """Папка библиотеки для прошивки: сама или копия в режиме «стол»."""
    src = ROOT / "LoRaMesh"
    if not name.startswith("show-"):
        return src
    dst = WORK / "table-library/LoRaMesh"
    with LIB_LOCK:  # прошивки собираются в несколько потоков
        want = {"library.properties": (src / "library.properties").read_bytes()}
        want.update({f"src/{p.name}": p.read_bytes() for p in (src / "src").iterdir()})
        text, n = re.subn(r"(constexpr bool kLongRange = )true;", r"\g<1>false;", want["src/config.h"].decode("utf-8"))
        if n != 1:
            raise SystemExit("в config.h не нашлась настройка kLongRange = true")
        want["src/config.h"] = text.encode("utf-8")
        (dst / "src").mkdir(parents=True, exist_ok=True)
        for old in (dst / "src").iterdir():
            if f"src/{old.name}" not in want:
                old.unlink()
        for n, data in want.items():
            if not (dst / n).exists() or (dst / n).read_bytes() != data:
                (dst / n).write_bytes(data)
    return dst


def secrets_file():
    for p in (ROOT / "LoRaMesh/examples/Gateway/secrets.h",
              Path.home() / "Documents/Arduino/Gateway/secrets.h"):
        if p.exists():
            return p
    return None


def cli():
    for base in (os.environ.get("LOCALAPPDATA", "") + r"\Programs", os.environ.get("ProgramFiles", "")):
        p = Path(base) / r"Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
        if p.exists():
            break
    else:
        p = "arduino-cli"
    cfg = Path.home() / ".arduinoIDE/arduino-cli.yaml"
    return [str(p)] + (["--config-file", str(cfg)] if cfg.exists() else [])


def prepare(name):
    """Копия скетча с настройками. Возвращает (папка скетча, папка сборки, отпечаток)."""
    sketch, board, values, _ = VARIANTS[name]
    src = ROOT / "LoRaMesh/examples" / sketch
    files = {p.name: p.read_bytes() for p in sorted(src.iterdir()) if p.is_file() and p.name != "secrets.h"}
    main = sketch + ".ino"
    files[main] = set_constants(files[main].decode("utf-8"), values).encode("utf-8")
    if sketch == "Gateway" and name != "usb-gateway" and secrets_file():  # без secrets.h - только USB
        files["secrets.h"] = secrets_file().read_bytes()
    if sketch == "MultiGateway":  # свой список сетей, без него не собрать
        if not (src / "secrets.h").exists():
            raise SystemExit("нет LoRaMesh/examples/MultiGateway/secrets.h: скопируйте secrets.h.example и впишите сети Wi-Fi")
        files["secrets.h"] = (src / "secrets.h").read_bytes()
    h = hashlib.sha256(board.encode())
    for p in sorted((library(name) / "src").iterdir()):
        h.update(p.name.encode() + p.read_bytes())
    for n, data in sorted(files.items()):
        h.update(n.encode() + data)
    dst = WORK / name / sketch
    dst.mkdir(parents=True, exist_ok=True)
    for old in dst.iterdir():
        if old.name not in files:
            old.unlink()
    for n, data in files.items():  # не трогать время неизменных файлов - меньше пересборки
        if not (dst / n).exists() or (dst / n).read_bytes() != data:
            (dst / n).write_bytes(data)
    return dst, WORK / name / "build", h.hexdigest()


def build(name, jobs=0):
    sketch, board, _, note = VARIANTS[name]
    folder, out, mark = prepare(name)
    stamp = WORK / name / "stamp.txt"
    if stamp.exists() and stamp.read_text() == mark and (out / (sketch + ".ino.bin")).exists():
        print(f"{name}: готова ({note})", flush=True)
        return True
    stamp.unlink(missing_ok=True)
    print(f"{name}: собираю ({note})...", flush=True)
    r = subprocess.run(cli() + ["compile", "--jobs", str(jobs), "-b", board, "--library", str(library(name)),
                                "--build-path", str(out), str(folder)],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode:
        print(f"{name}: НЕ СОБРАЛАСЬ\n{(r.stdout + r.stderr)[-3000:]}", flush=True)
        return False
    stamp.write_text(mark)
    print(f"{name}: собрана", flush=True)
    return True


def main(argv):
    if argv and argv[0] == "build":
        names = argv[1:] or list(VARIANTS)
        if any(n not in VARIANTS for n in names):
            raise SystemExit("нет такой прошивки, список - flash.cmd без слов")
        with ThreadPoolExecutor(4) as pool:  # 4 сборки по 3 ядра: из 16 остаётся запас
            ok = all(list(pool.map(lambda n: build(n, 3), names)))
        print("ВСЕ ПРОШИВКИ ГОТОВЫ" if ok else "ЕСТЬ ОШИБКИ - отправьте этот текст Claude")
        return 0 if ok else 1
    if len(argv) == 2 and argv[0] in VARIANTS and re.fullmatch(r"COM\d+", argv[1], re.I):
        name, port = argv[0], argv[1].upper()
        if not build(name):
            return 1
        r = subprocess.run(cli() + ["upload", "-b", VARIANTS[name][1], "-p", port,
                                    "--input-dir", str(WORK / name / "build"), str(WORK / name / VARIANTS[name][0])])
        print(f"{name} загружена в {port}" if r.returncode == 0 else
              "НЕ ЗАГРУЗИЛАСЬ: закройте монитор порта и проверьте номер порта")
        return r.returncode
    print("Загрузить: flash.cmd <прошивка> <порт>, например flash.cmd node4-8266 COM7\n\nПрошивки:")
    for n, v in VARIANTS.items():
        print(f"  {n:18} {v[3]}")
    print("\nПодключённые платы:", flush=True)
    subprocess.run(cli() + ["board", "list"])
    return 0 if not argv else 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
