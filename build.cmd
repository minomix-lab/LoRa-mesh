@echo off
rem Build (and upload) an example from the command line. Based on build.cmd by Daria.
rem   build.cmd Daria            - build only (Daria = MatrixNode)
rem   build.cmd Gateway COM4     - build and upload to LilyGo T3-S3
rem   build.cmd Node COM7 8266   - build and upload to ESP8266
rem   build.cmd Node 8266        - ESP8266, build only
setlocal
cd /d "%~dp0"
set "CLI=%LOCALAPPDATA%\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
if not exist "%CLI%" set "CLI=%ProgramFiles%\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
if not exist "%CLI%" set "CLI=arduino-cli"
set "CFG="
if exist "%USERPROFILE%\.arduinoIDE\arduino-cli.yaml" set CFG=--config-file "%USERPROFILE%\.arduinoIDE\arduino-cli.yaml"
set "SKETCH=%~1"
if "%SKETCH%"=="" set "SKETCH=MatrixNode"
if /i "%SKETCH%"=="Daria" set "SKETCH=MatrixNode"
set "PORT=%~2"
set "CHIP=%~3"
if "%PORT%"=="8266" (
  set "CHIP=8266"
  set "PORT="
)
if not exist "LoRaMesh\examples\%SKETCH%\%SKETCH%.ino" goto usage
set "BOARD=esp32:esp32:lilygo_t3s3:CDCOnBoot=cdc,Revision=Radio_SX1262"
set "KIND=s3"
if "%CHIP%"=="8266" (
  set "BOARD=esp8266:esp8266:nodemcuv2"
  set "KIND=8266"
) else if not "%CHIP%"=="" goto usage
set "UPLOAD="
if not "%PORT%"=="" (
  echo %PORT%| findstr /r /i /x "COM[0-9][0-9]*" >nul
  if errorlevel 1 goto usage
  set "UPLOAD=--upload --port %PORT%"
)
rem Own build folder per sketch and board: the second build takes a minute, not ten.
set "OUT=%TEMP%\LoRaMesh-build\%KIND%-%SKETCH%"
echo Building %SKETCH% (%KIND%) %UPLOAD%
"%CLI%" %CFG% compile --jobs 0 -b "%BOARD%" --library LoRaMesh --build-path "%OUT%" %UPLOAD% "LoRaMesh\examples\%SKETCH%"
exit /b %errorlevel%

:usage
echo Usage: build.cmd [Daria, Gateway, Node, Leaf, StandLeaf, StandNode ...] [COM port for upload] [8266]
exit /b 2
