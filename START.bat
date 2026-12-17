@echo off
chcp 65001 >nul
setlocal EnableExtensions

cd /d "%~dp0"
set "PATH=%PATH%;C:\msys64\ucrt64\bin"
if "%EDUSCHEDULE_PORT%"=="" set "EDUSCHEDULE_PORT=8765"
set "URL=http://127.0.0.1:%EDUSCHEDULE_PORT%"

if not exist "build\release\ai_agent.exe" (
  echo [LOI] Khong tim thay build\release\ai_agent.exe. Hay chay SETUP.bat truoc.
  if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
  exit /b 1
)

python -c "import json, urllib.request, sys; r=urllib.request.urlopen('%URL%/api/health', timeout=1.5); d=json.loads(r.read().decode('utf-8')); sys.exit(0 if d.get('service')=='EduSchedule-Agent Web UI' else 2)" >nul 2>&1
if "%ERRORLEVEL%"=="0" (
  echo [OK] EduSchedule-Agent Web UI dang chay tai %URL%
  if not "%EDUSCHEDULE_NO_BROWSER%"=="1" start "" "%URL%"
  exit /b 0
)

echo Dang khoi dong EduSchedule-Agent Web UI tai %URL% ...
start "EduSchedule-Agent Server" /MIN python ui\server.py --host 127.0.0.1 --port %EDUSCHEDULE_PORT% --binary build\release\ai_agent.exe --run-eval build\release\run_eval.exe

set /a tries=0
:wait_loop
set /a tries+=1
python -c "import json, urllib.request, sys; r=urllib.request.urlopen('%URL%/api/health', timeout=1); d=json.loads(r.read().decode('utf-8')); sys.exit(0 if d.get('service')=='EduSchedule-Agent Web UI' else 2)" >nul 2>&1
if "%ERRORLEVEL%"=="0" goto :ready
if %tries% GEQ 20 (
  echo [LOI] Cong %EDUSCHEDULE_PORT% khong phan hoi EduSchedule-Agent Web UI ^(co the cong dang bi tien trinh cu chiem^).
  echo Goi y: Dung tien trinh cu dang nghe cong %EDUSCHEDULE_PORT% hoac dat EDUSCHEDULE_PORT=8767 roi chay lai START.bat.
  if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
  exit /b 1
)
timeout /t 1 /nobreak >nul
goto :wait_loop

:ready
echo [SAN SANG] Mo trinh duyet tai %URL%
echo De dung an toan may chu, chay STOP.bat.
if not "%EDUSCHEDULE_NO_BROWSER%"=="1" start "" "%URL%"
exit /b 0
