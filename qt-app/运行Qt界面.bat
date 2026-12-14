@echo off
rem ============================================================
rem  DDCJ Terminal Qt UI Launcher (WSL + WSLg)
rem  double-click this file     -> Qt 5.15.13 (board Debian11 version)
rem  (with arg 6)               -> Qt 6.4.2
rem  Notes: 1. WSL console runs MINIMIZED (never steals focus).
rem           2. stdin redirect MUST live inside the inner shell
rem              wrapper, because "start ... < file" is unreliable.
rem           3. relative "run_qt.sh" avoids Chinese-path encoding
rem              issues (this folder name contains Chinese chars).
rem ============================================================
chcp 65001 >nul
cd /d "%~dp0" 2>nul
if not exist "run_qt.sh" (
    echo [ERR] run_qt.sh not found next to this bat.
    echo Please keep run_qt.sh in the same folder.
    pause
    exit /b 1
)
echo === DDCJ Terminal Qt Launcher ===
echo Building if needed, then the window appears on your desktop...
echo (WSL console is minimized; this box closes itself.)
rem ★ G-205（2026-12-10）：不再写死发行版名。以前写 wsl -d Ubuntu，换一台没有
rem   该发行版的机器时静默失败（窗口不出来、控制台也不报），现象就是"双击没反应"。
rem   默认用 WSL 默认发行版；确实要指定时设 DDCJ_WSL_DISTRO。
set "WSLDIST=%DDCJ_WSL_DISTRO%"
if defined WSLDIST (
    set "WSLCMD=wsl -d %WSLDIST%"
    echo [INFO] WSL distro: %WSLDIST%
) else (
    set "WSLCMD=wsl"
)
start "" /min cmd /c "%WSLCMD% -- bash -s %* < run_qt.sh"
timeout /t 10 /nobreak >nul
%WSLCMD% -e bash -c "pgrep -f ddcj[_]terminal >/dev/null 2>&1 && echo [OK] Qt app is running on your desktop || echo [FAIL] app did not start - check the minimized console"
timeout /t 3 /nobreak >nul
exit /b 0
