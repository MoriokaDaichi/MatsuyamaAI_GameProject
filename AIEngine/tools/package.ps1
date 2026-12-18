param([string]$Version = "0.4.0")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root "build\bin"
$exe = Join-Path $bin "AIEngine.exe"
$studio = Join-Path $bin "AIEngineStudio.exe"
if (-not (Test-Path $exe) -or -not (Test-Path $studio)) {
  throw "AIEngine.exe / AIEngineStudio.exe not found. Run tools\build.bat first."
}
$dist = Join-Path $root "dist"
$stageName = "AIEngine-$Version-win64"
$stage = Join-Path $dist $stageName
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item $exe $stage
Copy-Item $studio $stage
foreach ($d in @("shaders", "scenes", "assets", "locales", "docs")) {
  $src = Join-Path $root $d
  if (Test-Path $src) { Copy-Item $src (Join-Path $stage $d) -Recurse }
}
Copy-Item (Join-Path $root "README.md") $stage
Set-Content -Path (Join-Path $stage "VERSION.txt") -Encoding UTF8 -Value ("AIEngine " + $Version + "`nBuilt: " + (Get-Date -Format "yyyy-MM-dd HH:mm:ss") + "`nContents: AIEngine.exe (play/watch/sim/validate/image-diff/mcp), AIEngineStudio.exe, shaders/, scenes/, assets/, locales/, docs/, README.md")
$zip = Join-Path $dist ($stageName + ".zip")
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal
$mb = [Math]::Round((Get-Item $zip).Length / 1MB, 2)
Write-Host "[package] OK: $zip ($mb MB, folder: $stage)"