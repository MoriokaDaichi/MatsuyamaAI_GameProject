param(
  [string]$OutDir = (Join-Path $PSScriptRoot "..\scenes")
)
# Generates deterministic load-test scenes (Sprint 21b): bench_1k.json (1,000 entities) and bench_5k.json (5,000).
# Mesh/color/size are mixed; roughly half of the entities are placed outside the default follow-camera view.
# Fixed LCG seed so the generated files are reproducible. No physics bodies / colliders / HUD / audio.
$ErrorActionPreference = "Stop"
$inv = [System.Globalization.CultureInfo]::InvariantCulture
$rng = [uint64]1337
function Next01 {
  $script:rng = ($script:rng * 1664525 + 1013904223) % 4294967296
  return [double]$script:rng / 4294967296.0
}
function Fmt([double]$v, [string]$fmt = "0.###") {
  return $v.ToString($fmt, $inv)
}
function Make-Scene([int]$count, [string]$name, [string]$path) {
  $meshes = @("sphere", "cube", "plane", "diamond")
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.AppendLine("{")
  [void]$sb.AppendLine("  `"name`": `"$name`",")
  [void]$sb.AppendLine("  `"arenaHalf`": 80,")
  [void]$sb.AppendLine("  `"seed`": 1337,")
  [void]$sb.AppendLine("  `"camera`": { `"mode`": `"follow`", `"distance`": 14.5, `"height`": 10, `"lookY`": 0.6, `"lookZ`": -0.6, `"fovDeg`": 50 },")
  [void]$sb.AppendLine("  `"player`": { `"radius`": 0.5, `"moveSpeed`": 7, `"accel`": 42, `"decel`": 34, `"jumpSpeed`": 6, `"gravity`": -18 },")
  [void]$sb.AppendLine("  `"render`": { `"clearColor`": [0.03, 0.04, 0.075], `"fogColor`": [0.03, 0.04, 0.075], `"ambient`": [0.28, 0.32, 0.42], `"sunDir`": [0.45, 1, 0.35], `"sunColor`": [1, 0.9, 0.78], `"sunIntensity`": 3.1, `"fogDensity`": 0.012, `"fxaa`": true, `"bloom`": 0.6, `"bloomThreshold`": 0.62, `"exposure`": 1.1, `"saturation`": 1.08, `"contrast`": 1.05 },")
  [void]$sb.AppendLine("  `"entities`": [")
  [void]$sb.AppendLine("    { `"id`": `"player`", `"mesh`": `"cube`", `"transform`": { `"pos`": [0, 0.5, 0], `"scale`": [0.9, 1, 0.9] }, `"color`": [0.2, 0.85, 1], `"roughness`": 0.35 },")
  # 9 collectibles keep validate --strict clean; bench_1k / bench_5k are measured with the idle bot (camera stays still).
  for ($c = 0; $c -lt 9; $c++) {
    $ang = 2.0 * [Math]::PI * $c / 9.0
    $ox = 6.0 * [Math]::Cos($ang)
    $oz = 6.0 * [Math]::Sin($ang)
    [void]$sb.AppendLine("    { `"id`": `"orb_$('{0:D2}' -f ($c + 1))`", `"mesh`": `"diamond`", `"transform`": { `"pos`": [" + (Fmt $ox) + ", 0.9, " + (Fmt $oz) + "], `"scale`": [0.6, 0.6, 0.6] }, `"color`": [1, 0.85, 0.25], `"emissive`": [0.6, 0.45, 0.1], `"collectible`": { `"radius`": 1.1 }, `"motion`": { `"bobAmp`": 0.25, `"bobFreq`": 2, `"spin`": 0.8 } },")
  }
  $propCount = $count - 10
  for ($i = 1; $i -le $propCount; $i++) {
    $mesh = $meshes[[int][Math]::Floor((Next01) * 4) % 4]
    $inside = (($i % 2) -eq 1)
    if ($inside) {
      $x = -13.0 + 26.0 * (Next01)
      $z = -9.0 + 18.0 * (Next01)
      $y = 0.5 + 4.0 * (Next01)
    } else {
      $zone = [int][Math]::Floor((Next01) * 4.0) % 4
      switch ($zone) {
        0 { $x = -(18.0 + 47.0 * (Next01)); $z = -45.0 + 90.0 * (Next01) }
        1 { $x = 18.0 + 47.0 * (Next01); $z = -45.0 + 90.0 * (Next01) }
        2 { $x = -45.0 + 90.0 * (Next01); $z = -(18.0 + 47.0 * (Next01)) }
        default { $x = -45.0 + 90.0 * (Next01); $z = 22.0 + 43.0 * (Next01) }
      }
      $y = 0.5 + 6.0 * (Next01)
    }
    $sx = 0.35 + 1.25 * (Next01)
    $sy = 0.35 + 1.25 * (Next01)
    $sz = 0.35 + 1.25 * (Next01)
    $r = 0.15 + 0.8 * (Next01)
    $g = 0.15 + 0.8 * (Next01)
    $b = 0.15 + 0.8 * (Next01)
    $extra = ""
    if (($i % 5) -eq 0) {
      $extra = " `"texture`": `"assets/textures/crate.png`", `"normalTexture`": `"assets/textures/crate_normal.png`", `"ormTexture`": `"assets/textures/crate_orm.png`","
    } elseif ((($i % 40) -eq 1) -or (($i % 40) -eq 22)) {
      $extra = " `"model`": `"assets/models/robot.glb`","
    } elseif ((($i % 40) -eq 3) -or (($i % 40) -eq 24)) {
      $extra = " `"opacity`": 0.4,"
    }
    $line = "    { `"id`": `"prop_$('{0:D4}' -f $i)`", `"mesh`": `"$mesh`"," + $extra + " `"transform`": { `"pos`": [" + (Fmt $x) + ", " + (Fmt $y) + ", " + (Fmt $z) + "], `"scale`": [" + (Fmt $sx) + ", " + (Fmt $sy) + ", " + (Fmt $sz) + "] }, `"color`": [" + (Fmt $r) + ", " + (Fmt $g) + ", " + (Fmt $b) + "] }"
    if ($i -lt $propCount) { $line += "," }
    [void]$sb.AppendLine($line)
  }
  [void]$sb.AppendLine("  ]")
  [void]$sb.AppendLine("}")
  [System.IO.File]::WriteAllText($path, $sb.ToString(), (New-Object System.Text.UTF8Encoding($false)))
}

$outFull = [System.IO.Path]::GetFullPath($OutDir)
New-Item -ItemType Directory -Force -Path $outFull | Out-Null
Make-Scene 1000 "Bench 1K" (Join-Path $outFull "bench_1k.json")
Make-Scene 5000 "Bench 5K" (Join-Path $outFull "bench_5k.json")
Write-Host "[bench-scenes] wrote $outFull\bench_1k.json (1000 entities) and bench_5k.json (5000 entities)"
