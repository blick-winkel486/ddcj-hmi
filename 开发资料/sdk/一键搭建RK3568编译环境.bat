@echo off
REM ============================================================================
REM  RK3568 SDK build environment - one-click launcher (Windows side)
REM  Double-click this file to run setup_rk3568_sdk_wsl.sh inside WSL Ubuntu.
REM ============================================================================
REM  Design notes (why it is written this way):
REM
REM  1) No Chinese path is ever hardcoded here. This .bat uses %~dp0 to obtain
REM     its own directory at runtime, so it works regardless of where you put
REM     the folder.
REM
REM  2) The script is fed to bash through STDIN redirection:
REM         bash -s < setup_rk3568_sdk_wsl.sh
REM     instead of passing its path as an argument. Reason: the project path
REM     contains NON-ASCII characters (Chinese). Keeping the path
REM     out of the WSL command line avoids all Windows-codepage / argument
REM     mangling problems - Windows resolves the redirect, bash only sees bytes.
REM
REM  3) All messages below are ASCII-only on purpose: a .bat written in UTF-8
REM     without BOM will garble Chinese under cmd.exe's default GBK codepage.
REM     English messages make this file encoding-proof.
REM
REM  Usage:
REM     double-click           -> full setup
REM     pass flags after it    -> xxx.bat --skip-apt
REM ============================================================================

chcp 65001 >nul 2>&1
setlocal enabledelayedexpansion

REM ---- Change this if your distro is named differently ----
set "DISTRO=Ubuntu"
set "SHNAME=setup_rk3568_sdk_wsl.sh"

set "HERE=%~dp0"
set "SCRIPT=%HERE%%SHNAME%"

if not exist "%SCRIPT%" (
    echo.
    echo [ERROR] Cannot find %SHNAME% next to this .bat
    echo Expected: %SCRIPT%
    echo.
    pause
    exit /b 1
)

REM ---- Sanity check: is WSL available at all? ----
wsl --list --quiet >nul 2>&1
if errorlevel 1 (
    echo.
    echo [ERROR] WSL does not seem to be available. Is it installed?
    echo.
    pause
    exit /b 1
)

echo.
echo ============================================================
echo  RK3568 SDK compile environment - one-click setup
echo ============================================================
echo  Distro : %DISTRO%
echo  Script : %SCRIPT%
echo  Mode   : piped into bash via stdin (no path issues)
echo  Home   : SDK will be extracted to ~/proj/rk356x-linux inside WSL
echo           (NOT under /mnt/d - see guide for the 3 hard reasons)
if not "%~1"=="" echo  Flags  : %*
echo ============================================================
echo.
echo This will take a while (extracting 5.5 GB + restoring 212,001 files).
echo Do not close the window until you see "DONE".
echo.
echo Starting in 3 seconds... (Ctrl+C to abort)
timeout /t 3 /nobreak >nul

REM ---- Run it ----
wsl -d %DISTRO% -- bash -s %* < "%SCRIPT%"
set "RC=%ERRORLEVEL%"

echo.
echo ============================================================
if "%RC%"=="0" (
    echo  DONE - exit code 0
    echo.
    echo  Next steps inside WSL:
    echo     cd ~/proj/rk356x-linux
    echo     ./build.sh lunch     ^(choose 1 for buildroot first^)
    echo     ./build.sh
) else (
    echo  FAILED - exit code %RC%
    echo.
    echo  Scroll up for the error. Common causes:
echo    - distro name mismatch: edit DISTRO at the top of this .bat
echo    - not enough disk space: needs about 55 GB free
echo    - missed the sudo password prompt (it may appear only briefly)
)
echo ============================================================
echo.
pause
endlocal
