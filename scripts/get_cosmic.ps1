# Fetch the latest Cosmic ASM release bundle from GitHub Releases (v12.1).
# The repository only stores sources; binaries live in Releases.
#
#   powershell -ExecutionPolicy Bypass -File scripts\get_cosmic.ps1
#   powershell -ExecutionPolicy Bypass -File scripts\get_cosmic.ps1 -Dest C:\Tools\CosmicASM
param(
    [string]$Dest = "cosmic-toolchain",
    [string]$Repo = "HUOHONG-1234/Cosmic-ASM"
)

$ErrorActionPreference = "Stop"
$platform = "win-x64"

$release = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" `
    -Headers @{ "User-Agent" = "cosmic-get" }
$asset = $release.assets | Where-Object { $_.name -match "^cosmic-[0-9][^/]*-$platform\.zip$" } | Select-Object -First 1
if (-not $asset) {
    throw "get_cosmic: no $platform asset in the latest release of $Repo"
}

$tmp = Join-Path $env:TEMP ("cosmic-get-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $tmp | Out-Null
$zip = Join-Path $tmp "cosmic.zip"
Write-Host "get_cosmic: downloading $($asset.browser_download_url)"
Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $zip -UseBasicParsing

New-Item -ItemType Directory -Force -Path $Dest | Out-Null
Expand-Archive -Path $zip -DestinationPath $Dest -Force
Remove-Item -Recurse -Force $tmp

Write-Host "get_cosmic: extracted into $Dest"
Get-ChildItem $Dest | ForEach-Object { $_.Name }
Write-Host "Run: $Dest\cosmic.exe --version"
