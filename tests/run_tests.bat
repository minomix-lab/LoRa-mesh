@echo off
rem Проверки библиотеки на компьютере, без платы.
rem Запуск: двойной щелчок по этому файлу. В конце должно быть "Итог: N из N прошли".
chcp 65001 >nul
cd /d "%~dp0"
rem Компилятор g++ (WinLibs, ставится командой: winget install BrechtSanders.WinLibs.POSIX.UCRT)
where g++ >nul 2>nul || set "PATH=%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs.POSIX.UCRT_Microsoft.Winget.Source_8wekyb3d8bbwe\mingw64\bin;%PATH%"
set GPP=g++
if not exist build mkdir build
set FAILED=0
for %%T in (test_*.cpp) do (
  echo.
  echo === %%~nT ===
  del build\%%~nT.exe 2>nul
  %GPP% -std=gnu++17 -Wall -Wextra -I../LoRaMesh/src %%T ../LoRaMesh/src/*.cpp -o build/%%~nT.exe || set FAILED=1
  if exist build\%%~nT.exe build\%%~nT.exe || set FAILED=1
)
echo.
if %FAILED%==0 (echo ВСЕ ПРОВЕРКИ ПРОШЛИ) else (echo ЕСТЬ ОШИБКИ - отправьте этот текст Claude)
if not "%1"=="nopause" pause
