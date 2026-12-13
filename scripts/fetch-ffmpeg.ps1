<#
.SYNOPSIS
  Fetches the latest stable FFmpeg 9.1 x64 LGPL shared build from BtbN.
  Copies the runtime DLLs, headers, and MSVC import libraries to third_party/ffmpeg.
#>
[CmdletBinding()]
param(
  [string]$Prefer = 'n9.1',
  [string]$Variant = 'win64-lgpl-shared',
  [string]$DestDir = (Join-Path $PSScriptRoot '..\third_party\ffmpeg')
)

$ErrorActionPreference = 'Stop'
try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch {}

$DestDir = [IO.Path]::GetFullPath($DestDir)
$tmp = Join-Path $env:TEMP ("ffmpeg-fetch-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

Write-Host "Querying BtbN FFmpeg-Builds latest release for stable $Prefer ($Variant)..."
$release = Invoke-RestMethod -Uri 'https://api.github.com/repos/BtbN/FFmpeg-Builds/releases/tags/latest' -Headers @{ 'User-Agent' = 'Project-5.1-build' }

$versionSuffix = ''
if ($Prefer -match '^n(\d+\.\d+)$') {
  $versionSuffix = "-$($Matches[1])"
}
$assetPattern = "*$Variant$versionSuffix.zip"
$assets = @($release.assets | Where-Object { $_.name -like $assetPattern })
if ($assets.Count -eq 0) {
  throw "No BtbN asset matches '$assetPattern'. Check the stable FFmpeg branch and variant."
}

$asset = $assets | Where-Object { $_.name -like "*$Prefer-*" } | Select-Object -First 1
if (-not $asset) {
  $asset = $assets | Select-Object -First 1
}
Write-Host "Selected $($asset.name) ($([math]::Round($asset.size / 1MB, 1)) MiB)"

$zip = Join-Path $tmp $asset.name
Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip -Headers @{ 'User-Agent' = 'Project-5.1-build' }
Expand-Archive -Path $zip -DestinationPath $tmp -Force

$inner = Get-ChildItem -LiteralPath $tmp -Directory |
  Where-Object { $_.Name -like 'ffmpeg-*' } |
  Select-Object -First 1
if (-not $inner) { throw "Could not locate the extracted ffmpeg-* directory." }

New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
foreach ($sub in 'bin','include','lib') {
  $source = Join-Path $inner.FullName $sub
  if (-not (Test-Path -LiteralPath $source)) {
    throw "FFmpeg asset is missing required '$sub' directory."
  }
  $destination = Join-Path $DestDir $sub
  if (Test-Path -LiteralPath $destination) {
    Remove-Item -LiteralPath $destination -Recurse -Force
  }
  Copy-Item -LiteralPath $source -Destination $destination -Recurse -Force
}

@(
  "Asset=$($asset.name)"
  "Fetched=$(Get-Date -Format o)"
  "Variant=$Variant"
) | Set-Content -LiteralPath (Join-Path $DestDir 'FETCHED.txt') -Encoding ASCII

Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue
Write-Host "FFmpeg $Prefer LGPL shared headers, import libraries, and DLLs are ready at $DestDir."
