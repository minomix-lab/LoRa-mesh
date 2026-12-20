@echo off
rem Проверки библиотеки на компьютере, без платы.
rem Запуск: двойной щелчок по этому файлу. В конце должно быть "ВСЕ ПРОВЕРКИ ПРОШЛИ".
chcp 65001 >nul
setlocal EnableDelayedExpansion
cd /d "%~dp0"
rem Компилятор g++ (WinLibs, ставится командой: winget install --id BrechtSanders.WinLibs.POSIX.UCRT --source winget)
where g++ >nul 2>nul || set "PATH=%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin;%PATH%"
where g++ >nul 2>nul || (
  echo Не найден компилятор g++. Установите его командой в PowerShell:
  echo   winget install --id BrechtSanders.WinLibs.POSIX.UCRT --source winget --accept-source-agreements --accept-package-agreements
  echo затем закройте и снова откройте окно и запустите проверки ещё раз.
  goto :end_fail
)
set GPP=g++
rem Библиотека ArduinoJson (разбор ответа сервера): ставится в Arduino IDE через менеджер библиотек.
set "AJSON=%USERPROFILE%\Documents\Arduino\libraries\ArduinoJson\src"
if not exist "%AJSON%\ArduinoJson.h" (
  echo Не найдена библиотека ArduinoJson в папке %AJSON%
  echo Установите её: Arduino IDE - Инструменты - Управление библиотеками - найти ArduinoJson
  echo от Benoit Blanchon - Установить. Затем запустите проверки ещё раз.
  goto :end_fail
)
rem Список файлов библиотеки собираем сами: не всякий g++ понимает *.cpp.
set "SRCS="
for %%F in (..\LoRaMesh\src\*.cpp) do set SRCS=!SRCS! "%%F"
if not exist build mkdir build
rem Строгая сборка: предупреждение - уже ошибка; неопределённое поведение (переполнение числа
rem со знаком, сдвиг дальше ширины, выход за массив известной длины) останавливает проверку.
set STRICT=-Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=undefined
set FAILED=0
for %%T in (test_*.cpp) do (
  echo.
  echo === %%~nT ===
  del build\%%~nT.exe 2>nul
  %GPP% -std=gnu++17 %STRICT% -I../LoRaMesh/src -I"%AJSON%" %%T !SRCS! -o build/%%~nT.exe || set FAILED=1
  if exist build\%%~nT.exe (build\%%~nT.exe || set FAILED=1) else set FAILED=1
)
echo.
if %FAILED%==0 (echo ВСЕ ПРОВЕРКИ ПРОШЛИ) else (echo ЕСТЬ ОШИБКИ - отправьте этот текст Claude)
goto :end
:end_fail
echo ЕСТЬ ОШИБКИ - отправьте этот текст Claude
:end
if not "%1"=="nopause" pause
