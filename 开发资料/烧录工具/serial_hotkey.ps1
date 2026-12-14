# RK3568 hotkey sender -> download mode (rockusb / MASKROM)
#
# NOTE: this file is intentionally ASCII-only.
#   Windows PowerShell 5.1 reads .ps1 as ANSI unless the file has a BOM.
#   A UTF-8-no-BOM file with Chinese comments gets mangled and throws parser errors
#   (quotes/backticks break). Keep this file ASCII. Chinese docs live in README.md.
#
# Two hotkeys, completely different paths (verified 2026-10-30, re-checked 2026-11-04):
#
#   Ctrl+B (0x02)  SPL stage, u-boot/arch/arm/mach-rockchip/spl.c -> brom_download()
#                  writel(BOOT_BROM_DOWNLOAD, BOOT_MODE_REG) + do_reset -> BootROM MASKROM
#                  Does NOT need VBUS. PC shows VID_2207&PID_350A.
#                  RKDevTool shows "found one MASKROM device".  <-- DEFAULT, RELIABLE
#
#   Ctrl+D (0x04)  U-Boot setup_download_mode() -> rockchip_u2phy_vbus_detect()
#                  Only enters download when vbus > 0, otherwise "entering recovery mode".
#                  Dev board uses a USB-A socket and never detects VBUS -> useless here.
#
#   Ctrl+A (0x01)  U-Boot command line (debug only).
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File serial_hotkey.ps1 -Com COM3
#   powershell -ExecutionPolicy Bypass -File serial_hotkey.ps1 -Com COM3 -Key CtrlD
#   powershell -ExecutionPolicy Bypass -File serial_hotkey.ps1 -Com COM3 -Seconds 120
#
# SAFETY RULE (learned the hard way 2026-11-04):
#   NEVER send 0x04 (or 0x01/0x02) into a RUNNING Linux console.
#   ttyFIQ0 is printk console + getty + systemd log sink. Flooding EOF during
#   shutdown killed init:
#     Kernel panic - not syncing: Attempted to kill init! exitcode=0x0000000b
#   This script therefore runs a PRE-CHECK: listen 3 s first; if ANY character
#   arrives, the board is still alive -> refuse to send and exit with code 2.
#
# Wiring (J9502, 4-pin PH2.0 header; use a PH2.0-to-2.54 adapter, do NOT force dupont):
#   board pin1 VCC_3V3  -> DO NOT CONNECT (never connect USB-TTL VCC)
#   board pin2 TX       -> adapter RXD
#   board pin3 RX       -> adapter TXD
#   board pin4 GND      -> adapter GND
# Baud: 1500000 8N1, no flow control.
#
# Procedure:
#   1. Power OFF the board (unplug DC) and wait until LEDs are dark.
#   2. Run this script. Pre-check passes because serial is silent.
#   3. When you see "NOW APPLY POWER", plug DC back in.
#   4. The key is already sitting in the UART FIFO -> SPL tstc() sees it immediately.

param(
    [string]$Com = "COM3",
    [ValidateSet("CtrlB", "CtrlD", "CtrlA")]
    [string]$Key = "CtrlB",
    [int]$Seconds = 90,
    [int]$IntervalMs = 80,
    [switch]$SkipPrecheck
)

$keyByte = 2
if ($Key -eq "CtrlD") { $keyByte = 4 }
if ($Key -eq "CtrlA") { $keyByte = 1 }

$keyDesc = "Ctrl+B -> MASKROM (BootROM download), no VBUS needed, recommended"
if ($Key -eq "CtrlD") { $keyDesc = "Ctrl+D -> rockusb (requires OTG VBUS > 0, usually fails on this board)" }
if ($Key -eq "CtrlA") { $keyDesc = "Ctrl+A -> U-Boot command line" }

$ErrorActionPreference = "Stop"

try {
    $sp = New-Object System.IO.Ports.SerialPort(
        $Com,
        1500000,
        [System.IO.Ports.Parity]::None,
        8,
        [System.IO.Ports.StopBits]::One
    )
    $sp.ReadTimeout = 200
    $sp.WriteTimeout = 300
    $sp.Open()
}
catch {
    Write-Host "OPEN FAILED on $Com : $($_.Exception.Message)" -ForegroundColor Red
    Write-Host ""
    Write-Host "Check:" -ForegroundColor Yellow
    Write-Host "  1. Is the COM port number right? (Device Manager - Ports)"
    Write-Host "  2. Is another terminal software holding the port?"
    Write-Host "  3. Is the USB-TTL adapter plugged in?"
    exit 1
}

Write-Host "Opened $Com @ 1500000 8N1" -ForegroundColor Green
Write-Host "Key: $keyDesc" -ForegroundColor Cyan
Write-Host ""

# ---------------------------------------------------------------- pre-check
if (-not $SkipPrecheck) {
    Write-Host "Precheck: listening 3 s to make sure the board is POWERED OFF ..." -ForegroundColor Yellow
    $probe = New-Object System.Text.StringBuilder
    $probeEnd = (Get-Date).AddSeconds(3)
    while ((Get-Date) -lt $probeEnd) {
        try {
            $d = $sp.ReadExisting()
            if ($d.Length -gt 0) { [void]$probe.Append($d) }
        } catch { }
        Start-Sleep -Milliseconds 150
    }
    $seen = $probe.ToString()
    if ($seen.Length -gt 0) {
        Write-Host ""
        Write-Host "*** ABORTED: board is still ALIVE (serial is talking) ***" -ForegroundColor Red
        Write-Host ("Received " + $seen.Length + " chars. Sample:") -ForegroundColor Red
        $sample = $seen.Substring(0, [Math]::Min(160, $seen.Length))
        $sample = $sample -replace "\s+", " "
        Write-Host ("    " + $sample)
        Write-Host ""
        Write-Host "WHY THIS MATTERS:" -ForegroundColor Yellow
        Write-Host "  Sending 0x04 into a running Linux console kills init," -ForegroundColor Yellow
        Write-Host "  see 'Attempted to kill init! exitcode=0x0000000b'." -ForegroundColor Yellow
        Write-Host ""
        Write-Host "DO THIS: unplug the board DC power, wait 3 s, run this script again." -ForegroundColor Green
        $sp.Close()
        exit 2
    }
    Write-Host "Precheck OK: serial is silent, board is powered off." -ForegroundColor Green
    Write-Host ""
}

$hexKey = "0x" + $keyByte.ToString("x2")
Write-Host "Sending $hexKey every $IntervalMs ms for $Seconds s ..." -ForegroundColor Cyan
Write-Host ""
Write-Host "*** NOW APPLY POWER to the board (plug DC back in) ***" -ForegroundColor Yellow
Write-Host ""
Write-Host "--- board serial output ---"

$end = (Get-Date).AddSeconds($Seconds)
$buf = New-Object System.Text.StringBuilder
$sent = 0

while ((Get-Date) -lt $end) {
    try {
        $sp.Write([char]$keyByte)
        $sent++
    } catch { }

    Start-Sleep -Milliseconds $IntervalMs

    try {
        $data = $sp.ReadExisting()
        if ($data.Length -gt 0) {
            Write-Host $data -NoNewline
            [void]$buf.Append($data)
        }
    } catch { }
}

$sp.Close()

$text = $buf.ToString()
Write-Host ""
Write-Host "--- finished: sent $sent bytes ($hexKey), received $($text.Length) chars ---" -ForegroundColor Cyan

# ---------------------------------------------------------------- verdict
$hitB = ($text -match "Hotkey: ctrl\+b") -or ($text -match "Bootrom download")
$hitD = ($text -match "Hotkey: ctrl\+d")
$hitA = ($text -match "Hotkey: ctrl\+a")

if ($hitB -or $hitD -or $hitA) {
    Write-Host ""
    Write-Host "SUCCESS: hotkey acknowledged by SPL/U-Boot." -ForegroundColor Green
    if ($hitB) {
        Write-Host "  ctrl+b seen -> BootROM MASKROM." -ForegroundColor Green
        Write-Host "  RKDevTool should show 'found one MASKROM device' (VID_2207 PID_350A)." -ForegroundColor Green
    }
    if ($hitD) {
        Write-Host "  ctrl+d seen -> download mode, RKDevTool should show a LOADER device." -ForegroundColor Green
    }
    if ($hitA) {
        Write-Host "  ctrl+a seen -> U-Boot command line." -ForegroundColor Green
    }
}
elseif ($text.Length -eq 0) {
    Write-Host ""
    Write-Host "NO DATA RECEIVED. Possible causes:" -ForegroundColor Yellow
    Write-Host "  - Board was never powered on during the window"
    Write-Host "  - TX/RX swapped, or GND not connected"
    Write-Host "  - USB-TTL cannot do 1500000 baud"
}
else {
    Write-Host ""
    Write-Host "Got output but no hotkey ack. Possible:" -ForegroundColor Yellow
    Write-Host "  - Key arrived too late (window is only ~0.5-1.5 s after power-on)"
    Write-Host "  - Key sent during Linux boot instead of SPL stage"
    Write-Host "Look for 'SPL Hotkey' / 'Bootrom download' in the raw output above."
}
