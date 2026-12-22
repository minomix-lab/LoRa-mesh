@echo off
setlocal
cd /d "%~dp0"
chcp 65001 >nul
python -B tools\flash.py %*
exit /b %errorlevel%
