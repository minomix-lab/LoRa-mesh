@echo off
rem Покрытие проверками (T1): какие строки библиотеки проверки не выполняли.
rem Запуск: двойной щелчок. Итог - проценты по файлам, подробно - build\coverage.txt.
chcp 65001 >nul
cd /d "%~dp0"
where g++ >nul 2>nul || set "PATH=%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin;%PATH%"
where gcov >nul 2>nul || (
  echo Не найден gcov: он ставится вместе с g++ - см. run_tests.bat.
  goto :end
)
python -B coverage.py
if errorlevel 1 (echo ЕСТЬ ФАЙЛЫ НИЖЕ ЦЕЛИ ИЛИ ОШИБКИ - отправьте этот текст Claude) else (echo ПОКРЫТИЕ В НОРМЕ)
:end
if not "%1"=="nopause" pause
