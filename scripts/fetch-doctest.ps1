# Fetch and verify the pinned doctest single-header dependency.
$ErrorActionPreference = "Stop"
$tag = "v2.5.3"
$destination = Join-Path $PSScriptRoot "..\third_party\doctest\doctest.h"
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
$uri = "https://raw.githubusercontent.com/doctest/doctest/$tag/doctest/doctest.h"
Write-Host "Fetching doctest $tag..."
Invoke-WebRequest -Uri $uri -OutFile $destination -UseBasicParsing
$header = Get-Content -LiteralPath $destination -Raw
if ($header -notmatch '#define DOCTEST_VERSION_PATCH 3') {
    throw "doctest version verification failed; expected $tag."
}
$tag | Set-Content -LiteralPath (Join-Path (Split-Path -Parent $destination) "VERSION.txt") -Encoding ASCII
Write-Host "doctest $tag installed and verified."
