"""Те же проверки, что run_tests.bat, но быстрее: библиотека компилируется один
раз, а наборы test_*.cpp собираются и запускаются одновременно.

  python tests/run_parallel.py            - все наборы
  python tests/run_parallel.py gateway    - только test_gateway
"""
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = HERE.parent / "LoRaMesh/src"
OUT = HERE / "build/parallel"
JSON = Path.home() / "Documents/Arduino/libraries/ArduinoJson/src"
WINLIBS = Path(os.environ.get("LOCALAPPDATA", "")) / (
    "Microsoft/WinGet/Packages/BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe/mingw64/bin")
# Настройки - как в run_tests.bat: поменяли там - поменять и здесь.
FLAGS = ["-std=gnu++17", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fsanitize-trap=undefined",
         f"-I{SRC}", f"-I{JSON}"]


def run(args):
    r = subprocess.run(args, cwd=HERE, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return r.returncode, r.stdout + r.stderr


def main(names):
    if not shutil.which("g++"):
        os.environ["PATH"] = f"{WINLIBS};{os.environ['PATH']}"
    tests = [HERE / f"test_{n.removeprefix('test_')}.cpp" for n in names] or sorted(HERE.glob("test_*.cpp"))
    OUT.mkdir(parents=True, exist_ok=True)
    begin = time.time()
    with ThreadPoolExecutor(max(2, (os.cpu_count() or 4) * 3 // 4)) as pool:
        def compile_lib(cpp):
            obj = OUT / f"{cpp.stem}.o"
            return obj, *run(["g++", *FLAGS, "-c", str(cpp), "-o", str(obj)])

        objects = []
        for obj, code, text in pool.map(compile_lib, sorted(SRC.glob("*.cpp"))):
            if code:
                print(text)
                print("ЕСТЬ ОШИБКИ: библиотека не собралась")
                return 1
            objects.append(str(obj))

        def check(cpp):
            exe = OUT / f"{cpp.stem}.exe"
            exe.unlink(missing_ok=True)
            code, text = run(["g++", *FLAGS, str(cpp), *objects, "-o", str(exe)])
            if code:
                return cpp.stem, code, text, 0.0
            t = time.time()
            code, text = run([str(exe)])
            return cpp.stem, code, text, time.time() - t

        failed = 0
        for name, code, text, spent in pool.map(check, tests):
            failed += code != 0
            print(f"=== {name}: {'прошла' if code == 0 else 'ОШИБКА'} ({spent:.0f} с)", flush=True)
            if code:
                print(text[-4000:])
    print(f"{'ЕСТЬ ОШИБКИ' if failed else 'ВСЕ ПРОВЕРКИ ПРОШЛИ'}: наборов {len(tests)}, {time.time() - begin:.0f} с")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main(sys.argv[1:]))
