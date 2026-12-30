# Corre el protector a pantalla completa (/s) y captura el monitor a
# intervalos, para comparar versiones a ojo y con los scripts grid_*.py.
#
#   .\run_ab.ps1 -Exe <protector.exe> -Out <carpeta> [-Seconds 150]
#                [-Order "31"] [-IntervalMs 5000] [-Capture <screen_capture.exe>]
#
# Con una compilación de diagnóstico (-DFRACTAL_DIAG=ON) -Order fija los
# primeros objetivos del recorrido, así dos versiones pasan por los
# mismos lugares, y fractal_screensaver_error.log queda en -Out con las
# líneas DIAG. Al terminar mueve el mouse para cerrar el protector.
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Out,
    [int]$Seconds = 150,
    [string]$Order = "31",
    [int]$IntervalMs = 5000,
    [string]$Capture = (Join-Path $PSScriptRoot "..\..\build-tools\tools\screen_capture.exe")
)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class CursorAB { [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y); }
"@
$Exe = (Resolve-Path $Exe).Path
$Capture = (Resolve-Path $Capture).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path

$env:FRACTAL_DIAG_ORDER = $Order
$count = [math]::Floor($Seconds * 1000 / $IntervalMs)
$p = Start-Process -FilePath $Exe -ArgumentList "/s" -WorkingDirectory $Out -PassThru
$c = Start-Process -FilePath $Capture -ArgumentList $Out, "$count", "$IntervalMs", "$IntervalMs" `
    -RedirectStandardOutput (Join-Path $Out "capturas.txt") -NoNewWindow -PassThru
$c.WaitForExit(($Seconds + 60) * 1000) | Out-Null
$alive = -not $p.HasExited

$t = Get-Date
[CursorAB]::SetCursorPos(100, 100) | Out-Null; Start-Sleep -Milliseconds 150
[CursorAB]::SetCursorPos(400, 300) | Out-Null; Start-Sleep -Milliseconds 150
[CursorAB]::SetCursorPos(700, 500) | Out-Null
if (-not $p.WaitForExit(5000)) {
    "El protector no se cerró al mover el mouse; lo termino."
    Stop-Process -Id $p.Id
} else {
    "Vivo hasta el final: $alive; cerró {0:F2} s después de mover el mouse." -f ((Get-Date) - $t).TotalSeconds
}
