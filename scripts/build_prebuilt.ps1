# v15: build the local Windows win-x64 release packages into prebuilt/ (git-ignored).
param(
    [string]$Out = "prebuilt\v15",
    [string]$NativeDir = "native\build"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    python scripts\package_release.py --platform win-x64 --native-dir $NativeDir --out $Out
    if ($LASTEXITCODE -ne 0) { throw "package_release.py failed" }
    Copy-Item "RELEASE_NOTES.md" (Join-Path $Out "RELEASE_NOTES.md") -Force
    $dir = Join-Path $root $Out
    $lines = Get-ChildItem $dir -File | Where-Object { $_.Name -ne "SHA256SUMS.txt" } |
        Sort-Object Name |
        ForEach-Object { "{0}  {1}" -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name }
    [IO.File]::WriteAllLines((Join-Path $dir "SHA256SUMS.txt"), $lines, [Text.UTF8Encoding]::new($false))
    Write-Host "prebuilt -> $dir"
} finally {
    Pop-Location
}
