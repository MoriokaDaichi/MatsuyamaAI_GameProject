# Portability guard: makes sure the project does not depend on this specific development PC.
# - No dev-PC absolute paths (user profile folders, personal drive folders, dev username, etc.) in tracked docs/scripts/sources
# - No UTF-8 BOM in project text files (team rule: UTF-8 without BOM)
# - Required vendored / runtime files exist (Jolt Build/ CMake, locales, scenes, shaders, assets)
# Used locally (`tools\portability_check.bat`) and by CI before the build.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot          # .../AIEngine
$repo = Split-Path -Parent $root                  # repository root
$patterns = @(
  '[A-Za-z]:\\Users\\[A-Za-z0-9_.-]+\\',
  '[A-Za-z]:/Users/[A-Za-z0-9_.-]+/',
  ('0126' + '4021'),
  '[A-Za-z]:\\My\\'
)
$textRegex = '\.(cpp|h|hpp|c|hlsl|json|jsonl|txt|md|bat|ps1|psm1|yml|yaml|cmake|inl)$|\.gitignore$|CMakeLists\.txt$'
$bad = New-Object System.Collections.Generic.List[string]
$bom = New-Object System.Collections.Generic.List[string]
$scanned = 0
$files = Get-ChildItem -LiteralPath $repo -Recurse -File -ErrorAction SilentlyContinue
foreach ($f in $files) {
  $rel = $f.FullName.Substring($repo.Length).TrimStart('\').Replace('\', '/')
  if ($rel -like 'AIEngine/third_party/*' -or $rel -like '.git/*') { continue }
  if ($rel -match '(^|/)(build|dist|reports|shots|replays|saves|out|bin|obj|\.vs)(/|$)') { continue }
  if ($rel -notmatch $textRegex) { continue }
  $scanned++
  try {
    $bytes = [System.IO.File]::ReadAllBytes($f.FullName)
    if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { $bom.Add($rel) }
    $text = [System.Text.Encoding]::UTF8.GetString($bytes)
  } catch { continue }
  $lineNo = 0
  foreach ($line in ($text -split "`r?`n")) {
    $lineNo++
    foreach ($p in $patterns) {
      if ($line -match $p) {
        $bad.Add("${rel}:${lineNo}: $($line.Trim())")
        break
      }
    }
  }
}

$required = @(
  "AIEngine/third_party/JoltPhysics/Build/CMakeLists.txt",
  "AIEngine/third_party/JoltPhysics/Jolt/Jolt.h",
  "AIEngine/third_party/JoltPhysics/VENDORED.md",
  "AIEngine/third_party/imgui/imgui.cpp",
  "AIEngine/third_party/cgltf/cgltf.h",
  "AIEngine/CMakeLists.txt",
  "AIEngine/scenes/collector.json",
  "AIEngine/shaders/basic.hlsl",
  "AIEngine/locales/ja.json",
  "AIEngine/locales/en.json",
  "AIEngine/assets/sounds/bgm.wav",
  "AIEngine/assets/models/robot.glb",
  "AIEngine/assets/textures/crate.png",
  "AIEngine/tools/build.bat",
  "AIEngine/tools/playtest.bat",
  "AIEngine/src/main.cpp",
  "AIEngine/src/studio.cpp"
)
$missing = @()
foreach ($r in $required) {
  if (-not (Test-Path -LiteralPath (Join-Path $repo $r))) { $missing += $r }
}

$failed = $false
if ($bad.Count -gt 0) {
  $failed = $true
  $bad | Select-Object -First 20 | ForEach-Object { Write-Host "[portability] dev-PC absolute path: $_" }
}
if ($bom.Count -gt 0) {
  $failed = $true
  $bom | Select-Object -First 20 | ForEach-Object { Write-Host "[portability] UTF-8 BOM found: $_" }
}
if ($missing.Count -gt 0) {
  $failed = $true
  $missing | ForEach-Object { Write-Host "[portability] missing required file: $_" }
}
if ($failed) { exit 1 }
Write-Host "[portability] OK ($scanned text files checked: no dev-PC absolute paths, no BOM, required vendored/source files present)"
