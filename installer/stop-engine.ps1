# Stop Project 5.1 and legacy Virtual AC-3 instances before replacement or uninstall.
$ErrorActionPreference = "SilentlyContinue"
$legacyEngine = Join-Path $env:LOCALAPPDATA "virtual-ac3-encoder\engine.exe"
$knownEngine = Join-Path $PSScriptRoot "engine.exe"
$knownControlCenter = Join-Path $PSScriptRoot "control_center.exe"

Get-CimInstance Win32_Process -Filter "Name='engine.exe' OR Name='control_center.exe' OR Name='wscript.exe'" |
    ForEach-Object {
        $process = $_
        $stop = $false
        if ($process.Name -ieq "engine.exe") {
            $stop = [string]::Equals($process.ExecutablePath,$knownEngine,[StringComparison]::OrdinalIgnoreCase) -or
                    [string]::Equals($process.ExecutablePath,$legacyEngine,[StringComparison]::OrdinalIgnoreCase)
        } elseif ($process.Name -ieq "control_center.exe") {
            $stop = [string]::Equals($process.ExecutablePath,$knownControlCenter,[StringComparison]::OrdinalIgnoreCase)
        } elseif ($process.Name -ieq "wscript.exe") {
            $stop = $process.CommandLine -match 'VirtualAc3Encoder\.vbs|supervisor\.vbs'
        }
        if ($stop) { Stop-Process -Id $process.ProcessId -Force }
    }
