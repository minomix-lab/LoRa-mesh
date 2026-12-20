"""Покрытие проверками (T1): какие строки библиотеки проверки ни разу не выполнили.

Собирает файлы LoRaMesh/src с --coverage один раз, все test_*.cpp - с ними,
запускает проверки (счётчики строк копятся в общих файлах .gcda), затем gcov.
Итог - процент строк по каждому файлу без железа и список невыполненных строк
в tests/build/coverage.txt. Запуск: run_coverage.bat (или python -B coverage.py).
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = HERE.parent / "LoRaMesh" / "src"
OUT = HERE / "build" / "cov"
REPORT = HERE / "build" / "coverage.txt"
AJSON = Path(os.environ["USERPROFILE"]) / "Documents" / "Arduino" / "libraries" / "ArduinoJson" / "src"
GOAL = 90.0
FLAGS = ["-std=gnu++17", "-O0", "--coverage", f"-I{SRC}", f"-I{AJSON}"]


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", **kw)
    if r.returncode != 0:
        print(r.stdout[-3000:], r.stderr[-3000:])
        sys.exit(f"не удалось: {' '.join(map(str, cmd[:3]))} ...")
    return r.stdout


def main():
    shutil.rmtree(OUT, ignore_errors=True)
    (OUT / "obj").mkdir(parents=True)
    objs = []
    for cpp in sorted(SRC.glob("*.cpp")):
        obj = OUT / "obj" / (cpp.stem + ".o")
        run(["g++", *FLAGS, "-c", str(cpp), "-o", str(obj)])
        objs.append(str(obj))
    for test in sorted(HERE.glob("test_*.cpp")):
        exe = OUT / (test.stem + ".exe")
        run(["g++", *FLAGS, str(test), *objs, "-o", str(exe)])
        print(f"  {test.stem}")
        run([str(exe)], cwd=HERE)

    rows, details = [], []
    for cpp in sorted(SRC.glob("*.cpp")):
        out = run(["gcov", "-o", str(OUT / "obj"), str(cpp)], cwd=OUT)
        gfile = OUT / (cpp.name + ".gcov")
        if not gfile.exists():  # файл только для платы (весь под #ifdef ARDUINO)
            continue
        missed, total = [], 0
        for line in gfile.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.match(r"\s*([^:]+):\s*(\d+):(.*)", line)
            if not m or m.group(1).strip() == "-":
                continue
            total += 1
            if m.group(1).strip() in ("#####", "====="):
                missed.append(f"{int(m.group(2)):5}: {m.group(3).rstrip()}")
        if total == 0:
            continue
        pct = 100.0 * (total - len(missed)) / total
        rows.append((cpp.name, pct, total, len(missed)))
        details.append(f"\n== {cpp.name}: {pct:.1f} % ({total - len(missed)} из {total})")
        details.extend(missed)
        del out

    lines = ["Покрытие строк проверками (цель - не меньше 90 % у каждого файла без железа)", ""]
    for name, pct, total, miss in rows:
        mark = "" if pct >= GOAL else "  <- меньше цели"
        lines.append(f"{name:20} {pct:5.1f} %  ({total - miss} из {total}){mark}")
    allt = sum(r[2] for r in rows)
    allm = sum(r[3] for r in rows)
    lines.append(f"{'всего':20} {100.0 * (allt - allm) / allt:5.1f} %  ({allt - allm} из {allt})")
    text = "\n".join(lines)
    REPORT.write_text(text + "\n\nНевыполненные строки:" + "\n".join(details) + "\n", encoding="utf-8")
    print(text)
    print(f"\nПодробно (какие строки не выполнялись): {REPORT}")
    return 0 if all(r[1] >= GOAL for r in rows) else 1


if __name__ == "__main__":
    sys.exit(main())
