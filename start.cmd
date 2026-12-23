@echo off
setlocal
cd /d "%~dp0"
chcp 65001 >nul
python -B tools\mock_server.py --retry 60 %*
if errorlevel 1 pause
