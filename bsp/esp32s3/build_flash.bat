@echo off
REM ==========================================================================
REM 一键：构建 + 烧录 + 串口监视（UI-only 固件）
REM 用法：
REM   build_flash.bat              (默认 COM7)
REM   build_flash.bat COM5         (指定端口)
REM ==========================================================================
setlocal
set "PORT=%~1"
if "%PORT%"=="" set "PORT=COM7"
cd /d "%~dp0"

call "C:\Espressif\idf_cmd_init.bat" >nul 2>&1
if errorlevel 1 (
  echo [ERROR] ESP-IDF environment init failed
  exit /b 1
)

echo === build ===
idf.py build
if errorlevel 1 (
  echo [ERROR] build failed
  exit /b 1
)

echo === flash + monitor on %PORT% ===
echo (if "Connecting..." hangs: hold BOOT, tap RST, release BOOT)
idf.py -p %PORT% flash monitor
exit /b %errorlevel%
