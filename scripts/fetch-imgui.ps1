# Fetch and replace the complete Dear ImGui source set used by Project 5.1.
$ErrorActionPreference = "Stop"
$tag = "v1.93.1"
$destDir = Join-Path $PSScriptRoot "..\third_party\imgui"
$files = @(
    "imgui.h", "imconfig.h", "imgui_internal.h",
    "imstb_rectpack.h", "imstb_textedit.h", "imstb_truetype.h",
    "imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp",
    "backends/imgui_impl_win32.h", "backends/imgui_impl_win32.cpp",
    "backends/imgui_impl_dx11.h", "backends/imgui_impl_dx11.cpp"
)
foreach ($relativePath in $files) {
    $destination = Join-Path $destDir $relativePath
    $parent = Split-Path -Parent $destination
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    $uri = "https://raw.githubusercontent.com/ocornut/imgui/$tag/$($relativePath.Replace('\','/'))"
    Write-Host "Fetching Dear ImGui $tag : $relativePath"
    Invoke-WebRequest -Uri $uri -OutFile $destination -UseBasicParsing
}
$header = Get-Content -LiteralPath (Join-Path $destDir "imgui.h") -Raw
if ($header -notmatch '#define IMGUI_VERSION\s+"1\.93\.1"') {
    throw "Dear ImGui version verification failed; expected $tag."
}
$tag | Set-Content -LiteralPath (Join-Path $destDir "VERSION.txt") -Encoding ASCII
Write-Host "Dear ImGui $tag installed and verified."
