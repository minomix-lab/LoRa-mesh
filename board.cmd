@echo off
setlocal
cd /d "%~dp0"
chcp 65001 >nul
python -B tools\board.py %*
exit /b %errorlevel%
