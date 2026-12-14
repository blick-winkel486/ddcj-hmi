@echo off
rem ============================================================
rem  Run the HMI over a VIRTUAL RS485 PORT (real RTU frames)
rem  ------------------------------------------------------------
rem  No board needed, no 485 transceiver needed. A pty pair
rem  emulates the serial line inside WSL:
rem     one end  <- simulated GD32 slave (python)
rem     other end <- this app, DDCJ_MODBUS=rtu:/dev/pts/N@115200
rem  Closing the window also stops the slave.
rem ============================================================
chcp 65001 >nul
cd /d "%~dp0" 2>nul
if not exist "run_rtu_ui.sh" (
    echo [ERR] run_rtu_ui.sh not found next to this bat.
    pause
    exit /b 1
)
echo === DDCJ HMI over virtual RS485 (RTU) ===
echo Building if needed, then the window appears on your desktop...
rem 与运行Qt界面.bat一致：默认发行版，可用 DDCJ_WSL_DISTRO 指定。
set "WSLDIST=%DDCJ_WSL_DISTRO%"
if defined WSLDIST (
    set "WSLCMD=wsl -d %WSLDIST%"
    echo [INFO] WSL distro: %WSLDIST%
) else (
    set "WSLCMD=wsl"
)
start "" /min cmd /c "%WSLCMD% -- bash -s < run_rtu_ui.sh"
timeout /t 12 /nobreak >nul
%WSLCMD% -e bash -c "pgrep -f ddcj[_]terminal >/dev/null 2>&1 && echo [OK] HMI running on your desktop || echo [FAIL] did not start - check the minimized console"
timeout /t 3 /nobreak >nul
exit /b 0
