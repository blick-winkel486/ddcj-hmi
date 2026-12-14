@echo off
rem ============================================================
rem  RTU link-layer self test  (8 cases, no hardware needed)
rem  ------------------------------------------------------------
rem  Starts a virtual serial slave inside WSL and sends REAL frames
rem  (0x03 / 0x06 / 0x05), checking:
rem     L1 read holding regs      L2 write single reg
rem     L3 write single coil      L4 illegal address -> exc 0x02
rem     L5 write to read-only     L6 write-only fault -> exc 0x03
rem     L7 write timeout          L8 two frames glued in one read
rem
rem  ASCII-only on purpose: no Chinese path ever reaches the
rem  command line. The script is fed through stdin for the same
rem  reason (see .gitattributes / AGENTS.md).
rem ============================================================
chcp 65001 >nul
cd /d "%~dp0" 2>nul
if not exist "run_rtu_selftest.sh" (
    echo [ERR] run_rtu_selftest.sh not found next to this bat.
    echo       keep the two files in the same folder.
    pause
    exit /b 1
)
echo === RTU link self test (8 cases) ===
echo.
wsl -d Ubuntu -- bash -s < run_rtu_selftest.sh
set RC=%ERRORLEVEL%
echo.
if "%RC%"=="0" (echo [RESULT] ALL PASS) else (echo [RESULT] FAIL rc=%RC%)
echo.
pause
exit /b %RC%
