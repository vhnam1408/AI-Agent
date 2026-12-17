@echo off
chcp 65001 >nul
setlocal EnableExtensions

cd /d "%~dp0"
python ui\server.py --stop --pid-file ui\runtime_data\server.pid.json
set "RC=%ERRORLEVEL%"
if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
exit /b %RC%
