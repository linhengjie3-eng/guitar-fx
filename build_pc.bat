@echo off
REM ==========================================================================
REM Build PC offline test (Windows / MSVC 2022)
REM Usage: run this script from anywhere; output: out\fx_test.exe
REM ==========================================================================
setlocal
set "ROOT=%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [ERROR] vswhere not found. Install Visual Studio 2022 with "Desktop development with C++".
  exit /b 1
)
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
  echo [ERROR] MSVC toolchain not found.
  exit /b 1
)
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo [ERROR] vcvars64.bat failed.
  exit /b 1
)

if not exist "%ROOT%out\obj" mkdir "%ROOT%out\obj"

pushd "%ROOT%out\obj"
cl /nologo /std:c++17 /O2 /EHsc /W4 /utf-8 /I "%ROOT%src" /I "%ROOT%." /Fe"%ROOT%out\fx_test.exe" ^
   "%ROOT%pc\offline_test.cpp" ^
   "%ROOT%src\audio\effect_chain.cpp" ^
   "%ROOT%src\audio\audio_engine.cpp" ^
   "%ROOT%src\preset\preset.cpp"
set "BUILD_RESULT=%errorlevel%"
popd

if not "%BUILD_RESULT%"=="0" (
  echo.
  echo [ERROR] Build failed.
  exit /b 1
)
pushd "%ROOT%out\obj"
cl /nologo /std:c++17 /O2 /EHsc /W4 /utf-8 /DFX_MONO=1 /I "%ROOT%src" /I "%ROOT%." /Fe"%ROOT%out\fx_mono_smoke.exe" ^
   "%ROOT%pc\mono_smoke.cpp" ^
   "%ROOT%src\audio\effect_chain.cpp" ^
   "%ROOT%src\audio\audio_engine.cpp" ^
   "%ROOT%src\preset\preset.cpp"
set "MONO_RESULT=%errorlevel%"
popd
if not "%MONO_RESULT%"=="0" (
  echo.
  echo [ERROR] Mono build failed.
  exit /b 1
)

echo [OK] Built %ROOT%out\fx_mono_smoke.exe
pushd "%ROOT%out\obj"
cl /nologo /std:c++17 /O2 /EHsc /W4 /utf-8 /I "%ROOT%src" /I "%ROOT%." /Fe"%ROOT%out\render_wav.exe" ^
   "%ROOT%pc\render_wav.cpp" ^
   "%ROOT%src\audio\effect_chain.cpp" ^
   "%ROOT%src\audio\audio_engine.cpp" ^
   "%ROOT%src\preset\preset.cpp"
set "RENDER_RESULT=%errorlevel%"
popd
if not "%RENDER_RESULT%"=="0" (
  echo.
  echo [ERROR] render_wav build failed.
  exit /b 1
)

echo [OK] Built %ROOT%out\render_wav.exe
echo.
echo [OK] Built %ROOT%out\fx_test.exe
exit /b 0
