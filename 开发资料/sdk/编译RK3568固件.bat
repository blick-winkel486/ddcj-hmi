@echo off
REM ============================================================================
REM  RK3568 firmware builder - one-click launcher (Windows side)
REM  IMPORTANT: this .bat must have the same base name as its .sh partner
REM  (e.g. xxx.bat + xxx.sh). It locates the script with "%~n0.sh",
REM  so no non-ASCII text ever has to be written inside this file.
REM ============================================================================
REM  Same anti-garble rules as the setup launcher:
REM    - %~dp0 for the folder, %~n0 for the script name (NO hardcoded path)
REM    - feed the script to bash via stdin: bash -s < xxx.sh
REM    - ASCII-only content + CRLF + no BOM
REM    - chcp 65001 so Chinese output from bash displays correctly
REM ============================================================================

chcp 65001 >nul 2>&1
setlocal

REM ---- Change if your distro is named differently ----
set "DISTRO=Ubuntu"

REM This resolves to "<this folder>\<this file's name>.sh"
set "SCRIPT=%~dp0%~n0.sh"

if not exist "%SCRIPT%" (
    echo.
    echo [ERROR] Cannot find the shell script next to this .bat
    echo Expected: %SCRIPT%
    echo Hint: the .bat and the .sh must share the same base name.
    echo.
    pause
    exit /b 1
)

REM ---- Allow running without the menu: xxx.bat debian ----
if not "%~1"=="" (
    set "ARG=%~1"
    goto RUN
)

echo.
echo ============================================================
echo  RK3568 firmware builder
echo ============================================================
echo  Distro : %DISTRO%
echo  Script : %SCRIPT%
echo  Dir    : ~/proj/rk356x-linux inside WSL
echo.
echo  NOTE: per the vendor tutorial, Debian REQUIRES a complete
echo        Buildroot build first. Option 1 does that automatically.
echo.
echo  [1] Buildroot + Debian   (default, recommended)
echo  [2] Buildroot only
echo  [3] Debian only  (auto-runs Buildroot first)
echo  [4] Ubuntu 20.04
echo  [5] U-Boot only
echo  [6] Kernel only
echo ============================================================
set "SEL="
set /p "SEL=Select [1]: "
if "%SEL%"=="" set "SEL=1"

if "%SEL%"=="1" set "ARG=all"
if "%SEL%"=="2" set "ARG=buildroot"
if "%SEL%"=="3" set "ARG=debian"
if "%SEL%"=="4" set "ARG=ubuntu"
if "%SEL%"=="5" set "ARG=uboot"
if "%SEL%"=="6" set "ARG=kernel"

if "%ARG%"=="" (
    echo.
    echo [ERROR] Invalid selection: %SEL%
    pause
    exit /b 1
)
goto RUN

:RUN
echo.
echo Target : %ARG%
echo This takes a LONG time (hours). Do not close the window.
echo Log will be written inside WSL at ~/rk3568_build_*.log
echo.
echo Starting in 3 seconds... (Ctrl+C to abort)
timeout /t 3 /nobreak >nul

wsl -d %DISTRO% -- bash -s %ARG% < "%SCRIPT%"
set "RC=%ERRORLEVEL%"

echo.
echo ============================================================
if "%RC%"=="0" (
    echo  DONE - exit code 0
    echo  Images are in: ~/proj/rk356x-linux/rockdev/
) else (
    echo  FAILED - exit code %RC%
    echo.
    echo  Check the log inside WSL:
    echo     less ~/rk3568_build_*.log
    echo.
    echo  Two known errors from the tutorial:
    echo    - LZ4 missing : build/install lz4, then rerun
    echo    - u-boot auto.conf : cd u-boot ^&^& make distclean, then rerun
)
echo ============================================================
echo.
pause
endlocal
