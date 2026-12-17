@echo off
chcp 65001 >nul
setlocal EnableExtensions

cd /d "%~dp0"
set "PATH=%PATH%;C:\msys64\ucrt64\bin"

if not exist "build\release\ai_agent.exe" (
  echo [LOI] Khong tim thay build\release\ai_agent.exe. Hay chay SETUP.bat truoc.
  if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
  exit /b 1
)

python ui\server.py --probe --binary build\release\ai_agent.exe
set "RC=%ERRORLEVEL%"
if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
exit /b %RC%
