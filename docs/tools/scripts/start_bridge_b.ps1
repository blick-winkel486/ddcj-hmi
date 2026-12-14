# =====================================================================
#  路线 B 桥接一键启动（easyeda-bridge，/execute）
#
#  以后所有 EDA 读写都走这条路（用户 2026-10-22 定案）：
#    · 桥接 = easyeda-api-skill/scripts/bridge-server.mjs
#    · 端口 = 49620-49629 自动选第一个空闲
#    · EDA 侧要装 run-api-gateway.eext，装好会自动连
#    · /execute 有 30s 硬超时 → 每批 <=10 器件 / <=40 导线
#
#  用法：  .\start_bridge_b.ps1
#          .\start_bridge_b.ps1 -Stop
#          .\start_bridge_b.ps1 -Port 49620        # 只查指定端口
#  ASCII-only：PS 5.1 读无 BOM 的 UTF-8 中文会乱码。
# =====================================================================
[CmdletBinding()]
param(
    [switch]$Stop,
    [int]$WaitSec = 45,
    [int]$Port = 0
)

$ErrorActionPreference = 'Stop'
$node   = "C:\Users\blickwinkel\.workbuddy\binaries\node\versions\22.22.2-6\node.exe"
$target = "C:\Users\blickwinkel\.workbuddy\skills\easyeda-api-skill"
$range  = if ($Port -gt 0) { @($Port) } else { 49620..49629 }

function Get-Health([int]$p) {
    try {
        $r = Invoke-RestMethod -Uri ("http://127.0.0.1:$p/health") -Method Get -TimeoutSec 2
        if ($r.service -eq 'easyeda-bridge') { return $r }
    }
    catch { }
    return $null
}

function Find-Bridge {
    foreach ($p in $range) {
        $h = Get-Health $p
        if ($h) { return @{ port = $p; health = $h } }
    }
    return $null
}

if ($Stop) {
    $found = Find-Bridge
    if (-not $found) { Write-Host '[stop] no bridge listening' }
    else {
        $conns = netstat -ano -p TCP | Select-String (':' + $found.port + '\s')
        foreach ($l in $conns) {
            if ([string]$l -match 'LISTENING') {
                $procId = ([string]$l).Trim() -split '\s+' | Select-Object -Last 1
                if ($procId -match '^\d+$') {
                    Write-Host ("[stop] kill PID " + $procId)
                    Stop-Process -Id ([int]$procId) -Force -ErrorAction SilentlyContinue
                }
            }
        }
    }
    exit 0
}

# ---- 1. already running? ----
$found = Find-Bridge
if ($found) {
    Write-Host ("[ok] bridge already listening on " + $found.port)
}
else {
    if (-not (Test-Path (Join-Path $target 'scripts\bridge-server.mjs'))) {
        Write-Host "[FAIL] bridge-server.mjs not found under $target"; exit 1
    }
    $cmdLine = "cmd.exe /c cd /d $target && `"$node`" scripts/bridge-server.mjs"
    $res = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{
        CommandLine      = $cmdLine
        CurrentDirectory = $target
    }
    if ($res.ReturnValue -ne 0) { Write-Host ("[FAIL] WMI create returned " + $res.ReturnValue); exit 2 }
    Write-Host ("[ok] spawned PID " + $res.ProcessId)
}

# ---- 2. wait for listen ----
$port = $null
$deadline = (Get-Date).AddSeconds(15)
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 500
    $found = Find-Bridge
    if ($found) { $port = $found.port; break }
}
if (-not $port) { Write-Host '[FAIL] bridge did not start listening'; exit 2 }
Write-Host ("[ok] listening on http://127.0.0.1:" + $port)

# ---- 3. wait for EDA attach ----
$deadline = (Get-Date).AddSeconds($WaitSec)
while ((Get-Date) -lt $deadline) {
    $h = Get-Health $port
    if ($h -and $h.edaConnected -eq $true) {
        Write-Host ("[ready] EDA attached: windows=" + $h.edaWindowCount + " active=" + $h.activeWindowId)
        Write-Host ("[note] /execute 30s hard timeout -> batch <=10 parts / <=40 wires")
        exit 0
    }
    Start-Sleep -Milliseconds 1000
}
Write-Host '[wait] bridge up but EDA not attached.'
Write-Host '       Make sure EasyEDA Pro is running with the run-api-gateway extension enabled.'
Write-Host ("       Then check: Invoke-RestMethod http://127.0.0.1:$port/health")
exit 0
