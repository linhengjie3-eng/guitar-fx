@echo off
REM ==========================================================================
REM 真实录音试听脚本
REM
REM 使用前准备（二选一）：
REM   1) 最佳：自己录一段电吉他干声 DI（不要过音箱/效果，44.1/48k 都行），
REM      保存为 out\real_guitar.wav
REM   2) 下载一个真实吉他 DI 试听文件，也保存为 out\real_guitar.wav
REM
REM 可选：下载一个真实箱体 IR（.wav），保存为 out\cab_ir.wav
REM       （有 IR 时 Clean/Crunch/Lead 会自动加载，音色真实度提升最大）
REM
REM 然后运行本脚本，生成：
REM   out\real_dry.wav      干声参考
REM   out\real_clean.wav    清音 + 箱体
REM   out\real_crunch.wav   过载 + 箱体
REM   out\real_lead.wav     主音 + 箱体
REM   out\real_gdd.wav      Gate + Drive + Delay（你指定的三效果链）
REM   out\real_gdd_wet.wav  同上 + 轻混响
REM ==========================================================================
setlocal
set "ROOT=%~dp0.."
set "OUT=%ROOT%\out"
set "RENDER=%OUT%\render_wav.exe"

if not exist "%OUT%\real_guitar.wav" (
  echo [ERROR] 没有找到 %OUT%\real_guitar.wav
  echo.
  echo 请先准备一个真实吉他 DI 文件并命名为 real_guitar.wav 放到 out\ 目录。
  echo 详细下载/录制说明见工程根目录 README 的“用真实录音试听”一节。
  exit /b 1
)
if not exist "%RENDER%" (
  echo [ERROR] 没有找到 render_wav.exe，请先运行 build_pc.bat
  exit /b 1
)

set "IR_FLAG="
if exist "%OUT%\cab_ir.wav" set IR_FLAG=--ir "%OUT%\cab_ir.wav"

echo == 干声参考 ==
call "%RENDER%" "%OUT%\real_guitar.wav" "%OUT%\real_dry.wav" dry
echo == Clean ==
call "%RENDER%" "%OUT%\real_guitar.wav" "%OUT%\real_clean.wav" clean %IR_FLAG%
echo == Crunch ==
call "%RENDER%" "%OUT%\real_guitar.wav" "%OUT%\real_crunch.wav" crunch %IR_FLAG%
echo == Lead ==
call "%RENDER%" "%OUT%\real_guitar.wav" "%OUT%\real_lead.wav" lead %IR_FLAG%
echo == Gate + Drive + Delay ==
call "%RENDER%" "%OUT%\real_guitar.wav" "%OUT%\real_gdd.wav" gdd
echo == Gate + Drive + Delay + 混响 ==
call "%RENDER%" "%OUT%\real_guitar.wav" "%OUT%\real_gdd_wet.wav" gddw

echo.
echo [OK] 已生成 out\real_*.wav，用播放器试听即可。
echo      如果音色不对，把想改的方向告诉我（增益/亮度/延迟量/混响量），我来调参数。
exit /b 0
