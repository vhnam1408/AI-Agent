@echo off
chcp 65001 >nul
setlocal EnableExtensions

cd /d "%~dp0"
set "PATH=%PATH%;C:\msys64\ucrt64\bin"

echo ============================================================
echo   EduSchedule-Agent - CAI DAT ^& BIEN DICH [SETUP]
echo ============================================================

where g++ >nul 2>&1
if errorlevel 1 (
  echo [LOI] Khong tim thay g++ - MSYS2 UCRT64 GCC 16. Hay cai C:\msys64\ucrt64\bin.
  goto :fail
)
where cmake >nul 2>&1
if errorlevel 1 (
  echo [LOI] Khong tim thay cmake trong PATH.
  goto :fail
)
where python >nul 2>&1
if errorlevel 1 (
  echo [LOI] Khong tim thay Python 3 trong PATH.
  goto :fail
)

if not exist ".env" if exist ".env.example" (
  copy /Y ".env.example" ".env" >nul
  echo [OK] Da tao tep .env mac dinh tu .env.example [che do offline].
)

echo [1/2] Cau hinh CMake Release [C++26 / Ninja / SQLite / libcurl]...
cmake -S . -B build\release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
if errorlevel 1 (
  echo [LOI] Cau hinh CMake that bai.
  goto :fail
)

echo [2/2] Bien dich ai_agent.exe va run_eval.exe...
cmake --build build\release --target ai_agent run_eval -j 4
if errorlevel 1 (
  echo [LOI] Bien dich C++ that bai.
  goto :fail
)

echo.
echo [HOAN TAT] Da bien dich thanh cong:
echo   - build\release\ai_agent.exe
echo   - build\release\run_eval.exe
echo Hay chay START.bat de mo giao dien Web UI tai http://127.0.0.1:8765
if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
exit /b 0

:fail
if not "%EDUSCHEDULE_NO_PAUSE%"=="1" pause
exit /b 1
