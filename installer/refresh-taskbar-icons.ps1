# Rebind legacy and pinned Project 5.1 shortcuts to the current EXE, icon, and AppUserModelID.
param([Parameter(Mandatory=$true)][string]$AppDir)
$ErrorActionPreference = "Stop"

$appDir = [IO.Path]::GetFullPath($AppDir)
$exePath = Join-Path $appDir "control_center.exe"
$iconPath = Join-Path $appDir "project51.ico"
if (-not (Test-Path -LiteralPath $exePath) -or -not (Test-Path -LiteralPath $iconPath)) {
    throw "Project 5.1 executable or icon is missing from $appDir."
}

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[StructLayout(LayoutKind.Sequential)]
public struct Project51PropertyKey {
    public Guid fmtid;
    public uint pid;
}
[StructLayout(LayoutKind.Sequential)]
public struct Project51PropVariant {
    public ushort vt;
    public ushort reserved1;
    public ushort reserved2;
    public ushort reserved3;
    public IntPtr pwszVal;
}
[ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"),
 InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
public interface Project51IPropertyStore {
    void GetCount(out uint count);
    void GetAt(uint index, out Project51PropertyKey key);
    void GetValue(ref Project51PropertyKey key, out Project51PropVariant value);
    void SetValue(ref Project51PropertyKey key, ref Project51PropVariant value);
    void Commit();
}
public static class Project51ShellInterop {
    [DllImport("shell32.dll", CharSet=CharSet.Unicode, PreserveSig=false)]
    public static extern void SHGetPropertyStoreFromParsingName(
        string path, IntPtr bindContext, uint flags, ref Guid iid,
        [MarshalAs(UnmanagedType.Interface)] out Project51IPropertyStore store);
    [DllImport("shell32.dll")]
    public static extern void SHChangeNotify(uint eventId, uint flags, IntPtr item1, IntPtr item2);
}
'@

function Set-Project51AppId([string]$ShortcutPath) {
    $iid = [Guid]"886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"
    $store = $null
    $valuePointer = [IntPtr]::Zero
    try {
        [Project51ShellInterop]::SHGetPropertyStoreFromParsingName(
            $ShortcutPath, [IntPtr]::Zero, 0x2, [ref]$iid, [ref]$store)
        $key = New-Object Project51PropertyKey
        $key.fmtid = [Guid]"9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3"
        $key.pid = 5
        $valuePointer = [Runtime.InteropServices.Marshal]::StringToCoTaskMemUni("Project51.ControlCenter")
        $value = New-Object Project51PropVariant
        $value.vt = 31 # VT_LPWSTR
        $value.pwszVal = $valuePointer
        $store.SetValue([ref]$key, [ref]$value)
        $store.Commit()
    } finally {
        if ($valuePointer -ne [IntPtr]::Zero) {
            [Runtime.InteropServices.Marshal]::FreeCoTaskMem($valuePointer)
        }
        if ($null -ne $store -and [Runtime.InteropServices.Marshal]::IsComObject($store)) {
            [void][Runtime.InteropServices.Marshal]::ReleaseComObject($store)
        }
    }
}

$wsh = New-Object -ComObject WScript.Shell
$updated = 0
$taskbarDir = Join-Path $env:APPDATA "Microsoft\Internet Explorer\Quick Launch\User Pinned\TaskBar"
$startupDir = [Environment]::GetFolderPath("Startup")
$startMenuDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Project 5.1"
$searchDirs = @($taskbarDir, $startupDir, $startMenuDir) | Where-Object {
    -not [string]::IsNullOrWhiteSpace($_) -and (Test-Path -LiteralPath $_)
}

foreach ($directory in $searchDirs) {
    foreach ($link in Get-ChildItem -LiteralPath $directory -Filter "*.lnk" -File -Recurse -ErrorAction SilentlyContinue) {
        try {
            $shortcut = $wsh.CreateShortcut($link.FullName)
            if ([IO.Path]::GetFileName($shortcut.TargetPath) -ine "control_center.exe") { continue }
            $shortcut.TargetPath = $exePath
            $shortcut.WorkingDirectory = $appDir
            $shortcut.IconLocation = "$iconPath,0"
            $shortcut.Description = "Project 5.1"
            $shortcut.Save()
            try { Set-Project51AppId $link.FullName }
            catch { Write-Warning "Could not set AppUserModelID on $($link.FullName): $_" }

            $pathPointer = [Runtime.InteropServices.Marshal]::StringToHGlobalUni($link.FullName)
            try {
                [Project51ShellInterop]::SHChangeNotify(0x00002000, 0x0005, $pathPointer, [IntPtr]::Zero)
            } finally {
                [Runtime.InteropServices.Marshal]::FreeHGlobal($pathPointer)
            }
            $updated++
        } catch {
            Write-Warning "Could not refresh shortcut $($link.FullName): $_"
        }
    }
}
[Project51ShellInterop]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)
Write-Host "Retargeted and refreshed $updated Project 5.1 shortcut(s)."
