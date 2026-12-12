# Refresh only pinned taskbar shortcuts that target this application's Control Center.
# Run per-user from the installer after app.ico and control_center.exe have been replaced.
param(
    [Parameter(Mandatory=$true)]
    [string]$AppDir
)
$ErrorActionPreference = "Stop"

$exePath = [System.IO.Path]::GetFullPath((Join-Path $AppDir "control_center.exe"))
$iconPath = [System.IO.Path]::GetFullPath((Join-Path $AppDir "app.ico"))
if (-not (Test-Path -LiteralPath $exePath) -or -not (Test-Path -LiteralPath $iconPath)) {
    exit 0
}

$taskbarDir = Join-Path $env:APPDATA "Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar"
if (-not (Test-Path -LiteralPath $taskbarDir)) {
    exit 0
}

$wsh = New-Object -ComObject WScript.Shell
$updated = 0
foreach ($link in Get-ChildItem -LiteralPath $taskbarDir -Filter "*.lnk" -File -ErrorAction SilentlyContinue) {
    try {
        $shortcut = $wsh.CreateShortcut($link.FullName)
        if ([string]::IsNullOrWhiteSpace($shortcut.TargetPath)) { continue }

        $target = [System.IO.Path]::GetFullPath($shortcut.TargetPath)
        if ([string]::Equals($target,$exePath,[System.StringComparison]::OrdinalIgnoreCase)) {
            $shortcut.IconLocation = "$iconPath,0"
            $shortcut.Save()
            $updated++
        }
    } catch {
        # An unrelated or locked shortcut must not block installation.
        continue
    }
}

if ($updated -gt 0) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Vac3ShellNotify {
    [DllImport("shell32.dll", CharSet=CharSet.Unicode)]
    public static extern void SHChangeNotify(uint eventId, uint flags, string item1, IntPtr item2);
}
'@
    [Vac3ShellNotify]::SHChangeNotify(0x00002000,0x0005,$taskbarDir,[IntPtr]::Zero)
}
Write-Host "Updated $updated pinned Control Center taskbar shortcut(s)."
