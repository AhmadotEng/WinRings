param(
    [switch]$AllowExplorerInjection
)

$ErrorActionPreference = 'Stop'
[void]$AllowExplorerInjection

$root = Split-Path -Parent $PSScriptRoot
$hostExe = "$root\build\stage\WinRings\WinRingsHost.exe"
$shellDll = "$root\build\stage\WinRings\WinRingsShell.dll"
if (-not (Test-Path $hostExe) -or -not (Test-Path $shellDll)) {
    throw "Staged binaries missing. Run Build-WinRings.ps1 first."
}

$origExplorer = Get-Process -Name 'explorer' -ErrorAction SilentlyContinue | Select-Object -First 1
$origExplorerPid = if ($origExplorer) { $origExplorer.Id } else { 0 }

Write-Host "==> Starting standalone WinRingsHost.exe (zero Explorer injection)"
$proc = Start-Process -FilePath $hostExe -ArgumentList '--no-tray' -PassThru
$ready = $false
try {
    for ($i = 0; $i -lt 40; $i++) {
        Start-Sleep -Milliseconds 100
        & $hostExe --status | Out-Null
        if ($LASTEXITCODE -eq 0) {
            $ready = $true
            break
        }
    }
    if (-not $ready) { throw "WinRingsHost did not reach READY state within 4s" }
    Write-Host '  Status: ready (standalone)'

    foreach ($cmd in @('--toggle', '--toggle', '--reload')) {
        & $hostExe $cmd
        if ($LASTEXITCODE -ne 0) { throw "Command $cmd failed ($LASTEXITCODE)" }
        Start-Sleep -Milliseconds 250
    }

    & $hostExe --exit
    if (-not $proc.WaitForExit(4000)) {
        throw "WinRingsHost did not exit within 4s after --exit"
    }
    Write-Host '  Exited cleanly'
}
finally {
    if ($proc -and -not $proc.HasExited) {
        & $hostExe --exit 2>$null
        $proc.WaitForExit(3000) | Out-Null
    }
}

if ($origExplorerPid -gt 0) {
    $afterExplorer = Get-Process -Id $origExplorerPid -ErrorAction SilentlyContinue
    if (-not $afterExplorer -or $afterExplorer.HasExited) {
        throw "explorer.exe PID $origExplorerPid exited unexpectedly!"
    }
    $mapped = $afterExplorer.Modules | Where-Object { $_.ModuleName -ieq 'WinRingsShell.dll' } | Select-Object -First 1
    if ($mapped -and ($mapped.FileName -ieq $shellDll)) {
        throw "Unexpected: standalone WinRingsHost injected $shellDll into explorer.exe!"
    }
    Write-Host "Test-WinRingsLifecycle: PASSED (standalone, zero injection into explorer.exe PID $origExplorerPid)"
}
else {
    Write-Host "Test-WinRingsLifecycle: PASSED (standalone, custom/no explorer.exe shell)"
}
