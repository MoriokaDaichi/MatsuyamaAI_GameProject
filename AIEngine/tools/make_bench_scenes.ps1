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

function Make-LightsScene([string]$path) {
  # Sprint 35: fixed-seed 128-light load scene (bench_lights.json). Existing bench_1k / bench_5k outputs stay unchanged.
  $script:rng = [uint64]3525
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.AppendLine("{")
  [void]$sb.AppendLine("  `"name`": `"Bench Lights 128`",")
  [void]$sb.AppendLine("  `"arenaHalf`": 30,")
  [void]$sb.AppendLine("  `"seed`": 1337,")
  [void]$sb.AppendLine("  `"camera`": { `"mode`": `"follow`", `"distance`": 14.5, `"height`": 10, `"lookY`": 0.6, `"lookZ`": -0.6, `"fovDeg`": 50 },")
  [void]$sb.AppendLine("  `"player`": { `"radius`": 0.5, `"moveSpeed`": 7, `"accel`": 42, `"decel`": 34, `"jumpSpeed`": 6, `"gravity`": -18 },")
  [void]$sb.AppendLine("  `"render`": { `"clearColor`": [0.012, 0.016, 0.028], `"fogColor`": [0.012, 0.016, 0.028], `"ambient`": [0.12, 0.14, 0.20], `"sunDir`": [0.45, 1, 0.35], `"sunColor`": [1, 0.9, 0.78], `"sunIntensity`": 0.8, `"fogDensity`": 0.01, `"fxaa`": true, `"bloom`": 0.25, `"bloomThreshold`": 0.85, `"exposure`": 1.1, `"saturation`": 1.08, `"contrast`": 1.05, `"ao`": 0.6, `"aoRadius`": 0.8, `"environmentMap`": true, `"environmentIntensity`": 0.45,")
  [void]$sb.AppendLine("    `"lights`": [")
  $palette = @(
    @(1.0, 0.55, 0.25),
    @(0.30, 0.65, 1.0),
    @(1.0, 0.85, 0.55),
    @(0.90, 0.35, 0.55),
    @(0.35, 1.0, 0.55),
    @(0.75, 0.55, 1.0)
  )
  for ($i = 0; $i -lt 128; $i++) {
    $col = $i % 16
    $row = [int][Math]::Floor($i / 16)
    $jx = (Next01 * 2.0 - 1.0) * 0.45
    $jz = (Next01 * 2.0 - 1.0) * 0.65
    $x = -12.0 + 1.6 * $col + $jx
    $z = -14.0 + (19.0 * $row / 7.0) + $jz
    $y = 0.9 + 4.0 * (Next01)
    $range = 4.5 + 3.0 * (Next01)
    $intensity = 0.55 + 0.55 * (Next01)
    $pal = $palette[(([int][Math]::Floor((Next01) * 6.0)) % 6)]
    $colText = "[" + (Fmt $pal[0]) + ", " + (Fmt $pal[1]) + ", " + (Fmt $pal[2]) + "]"
    $line = "      { `"pos`": [" + (Fmt $x) + ", " + (Fmt $y) + ", " + (Fmt $z) + "], `"color`": " + $colText + ", `"intensity`": " + (Fmt $intensity) + ", `"range`": " + (Fmt $range)
    if (($i % 4) -eq 3) {
      $dx = (Next01 * 2.0 - 1.0) * 0.55
      $dz = (Next01 * 2.0 - 1.0) * 0.55
      $inner = 14.0 + 6.0 * (Next01)
      $outer = $inner + 10.0 + 8.0 * (Next01)
      $line = "      { `"type`": `"spot`", " + $line.Substring(8) + ", `"dir`": [" + (Fmt $dx) + ", -1.0, " + (Fmt $dz) + "], `"innerConeDeg`": " + (Fmt $inner) + ", `"outerConeDeg`": " + (Fmt $outer) + " }"
    } else {
      $line = "      { `"type`": `"point`", " + $line.Substring(8) + " }"
    }
    if ($i -lt 127) { $line += "," }
    [void]$sb.AppendLine($line)
  }
  [void]$sb.AppendLine("    ]")
  [void]$sb.AppendLine("  },")
  [void]$sb.AppendLine("  `"entities`": [")
  [void]$sb.AppendLine("    { `"id`": `"player`", `"mesh`": `"cube`", `"transform`": { `"pos`": [0, 0.5, 0], `"scale`": [0.9, 1, 0.9] }, `"color`": [0.2, 0.85, 1], `"roughness`": 0.35 },")
  [void]$sb.AppendLine("    { `"id`": `"floor`", `"mesh`": `"plane`", `"transform`": { `"pos`": [0, 0, 0], `"scale`": [80, 1, 80] }, `"color`": [0.10, 0.12, 0.16], `"roughness`": 0.72 },")
  for ($c = 0; $c -lt 9; $c++) {
    $ang = 2.0 * [Math]::PI * $c / 9.0
    $ox = 7.5 * [Math]::Cos($ang)
    $oz = 7.5 * [Math]::Sin($ang)
    [void]$sb.AppendLine("    { `"id`": `"orb_$('{0:D2}' -f ($c + 1))`", `"mesh`": `"diamond`", `"transform`": { `"pos`": [" + (Fmt $ox) + ", 1.1, " + (Fmt $oz) + "], `"scale`": [0.55, 0.55, 0.55] }, `"color`": [1, 0.85, 0.25], `"emissive`": [0.5, 0.36, 0.08], `"collectible`": { `"radius`": 1.1 }, `"motion`": { `"bobAmp`": 0.2, `"bobFreq`": 1.7, `"spin`": 0.7 } },")
  }
  $props = @()
  for ($row = 0; $row -lt 3; $row++) {
    for ($col = 0; $col -lt 7; $col++) {
      $mesh = @("sphere", "cube", "diamond")[($row + $col) % 3]
      $x = -9.0 + 3.0 * $col
      $z = -11.0 + 4.0 * $row
      $s = 0.85 + 0.25 * (($row + $col) % 3)
      $crateHere = (($row -eq 0) -and ($col -eq 2))
      if ($crateHere) { $mesh = "cube" }
      $py = if ($mesh -eq "cube") { 0.5 * $s } else { $s }
      $r = 0.18 + 0.72 * (Next01)
      $g = 0.18 + 0.72 * (Next01)
      $b = 0.18 + 0.72 * (Next01)
      $metal = if ((($row + $col) % 4) -eq 0) { 0.85 } else { 0.1 }
      $rough = 0.18 + 0.62 * (Next01)
      $extra = ""
      if ($crateHere) {
        $extra = " `"texture`": `"assets/textures/crate.png`", `"normalTexture`": `"assets/textures/crate_normal.png`", `"ormTexture`": `"assets/textures/crate_orm.png`","
      }
      $line = "    { `"id`": `"prop_$('{0:D2}' -f ($row * 7 + $col + 1))`", `"mesh`": `"$mesh`"," + $extra + " `"transform`": { `"pos`": [" + (Fmt $x) + ", " + (Fmt $py) + ", " + (Fmt $z) + "], `"scale`": [" + (Fmt $s) + ", " + (Fmt $s) + ", " + (Fmt $s) + "] }, `"color`": [" + (Fmt $r) + ", " + (Fmt $g) + ", " + (Fmt $b) + "], `"metallic`": " + (Fmt $metal) + ", `"roughness`": " + (Fmt $rough) + " },"
      [void]$sb.AppendLine($line)
    }
  }
  [void]$sb.AppendLine("    { `"id`": `"glass_cube`", `"mesh`": `"cube`", `"transform`": { `"pos`": [0, 1.2, 1.5], `"scale`": [1.8, 1.8, 1.8] }, `"color`": [0.55, 0.85, 1], `"roughness`": 0.12, `"opacity`": 0.35 },")
  [void]$sb.AppendLine("    { `"id`": `"humanoid`", `"mesh`": `"cube`", `"model`": `"assets/models/humanoid.glb`", `"transform`": { `"pos`": [-4.5, 0, -5.5], `"scale`": [1, 1, 1] }, `"color`": [1, 1, 1], `"anim`": { `"clip`": `"Idle`", `"loop`": true } },")
  [void]$sb.AppendLine("    { `"id`": `"robot`", `"mesh`": `"cube`", `"model`": `"assets/models/robot.glb`", `"transform`": { `"pos`": [4.5, 0, -5.5], `"scale`": [1.2, 1.2, 1.2], `"yawDeg`": 20 }, `"color`": [1, 1, 1] }")
  [void]$sb.AppendLine("  ]")
  [void]$sb.AppendLine("}")
  [System.IO.File]::WriteAllText($path, $sb.ToString(), (New-Object System.Text.UTF8Encoding($false)))
}

function Make-AnimScene([int]$count, [string]$path) {
  # Sprint 36: fixed-seed skeletal-animation load scenes (bench_anim_1/10/50/100.json).
  # Each humanoid.glb entity plays Idle/Walk at its own start offset and speed; one character per grid cell.
  $script:rng = [uint64]3636
  $cols = [Math]::Min(10, $count)
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.AppendLine("{")
  [void]$sb.AppendLine("  `"name`": `"Bench Anim $count`",")
  [void]$sb.AppendLine("  `"arenaHalf`": 40,")
  [void]$sb.AppendLine("  `"seed`": 1337,")
  [void]$sb.AppendLine("  `"camera`": { `"mode`": `"follow`", `"distance`": 14.5, `"height`": 10, `"lookY`": 0.6, `"lookZ`": -0.6, `"fovDeg`": 50 },")
  [void]$sb.AppendLine("  `"player`": { `"radius`": 0.5, `"moveSpeed`": 7, `"accel`": 42, `"decel`": 34, `"jumpSpeed`": 6, `"gravity`": -18 },")
  [void]$sb.AppendLine("  `"render`": { `"clearColor`": [0.03, 0.04, 0.075], `"fogColor`": [0.03, 0.04, 0.075], `"ambient`": [0.28, 0.32, 0.42], `"sunDir`": [0.45, 1, 0.35], `"sunColor`": [1, 0.9, 0.78], `"sunIntensity`": 3.1, `"fogDensity`": 0.012, `"fxaa`": true, `"bloom`": 0.25, `"bloomThreshold`": 0.85, `"exposure`": 1.1, `"saturation`": 1.08, `"contrast`": 1.05, `"ao`": 0.6, `"aoRadius`": 0.8, `"environmentMap`": true, `"environmentIntensity`": 1.0 },")
  [void]$sb.AppendLine("  `"entities`": [")
  [void]$sb.AppendLine("    { `"id`": `"player`", `"mesh`": `"cube`", `"transform`": { `"pos`": [0, 0.5, 0], `"scale`": [0.9, 1, 0.9] }, `"color`": [0.2, 0.85, 1], `"roughness`": 0.35 },")
  [void]$sb.AppendLine("    { `"id`": `"floor`", `"mesh`": `"plane`", `"transform`": { `"pos`": [0, 0, 0], `"scale`": [80, 1, 80] }, `"color`": [0.10, 0.12, 0.16], `"roughness`": 0.72 },")
  for ($c = 0; $c -lt 9; $c++) {
    $ang = 2.0 * [Math]::PI * $c / 9.0
    $ox = 9.0 * [Math]::Cos($ang)
    $oz = 9.0 * [Math]::Sin($ang)
    [void]$sb.AppendLine("    { `"id`": `"orb_$('{0:D2}' -f ($c + 1))`", `"mesh`": `"diamond`", `"transform`": { `"pos`": [" + (Fmt $ox) + ", 1.1, " + (Fmt $oz) + "], `"scale`": [0.55, 0.55, 0.55] }, `"color`": [1, 0.85, 0.25], `"emissive`": [0.5, 0.36, 0.08], `"collectible`": { `"radius`": 1.1 }, `"motion`": { `"bobAmp`": 0.2, `"bobFreq`": 1.7, `"spin`": 0.7 } },")
  }
  for ($i = 0; $i -lt $count; $i++) {
    $row = [int][Math]::Floor($i / 10)
    $rowCount = [Math]::Min(10, $count - $row * 10)
    $col = $i - $row * 10
    $x = ($col - ($rowCount - 1) * 0.5) * 2.4 + (Next01 * 2.0 - 1.0) * 0.35
    $z = -6.5 - 2.6 * $row + (Next01 * 2.0 - 1.0) * 0.35
    $yaw = (Next01 * 2.0 - 1.0) * 180.0
    $clip = if (($i % 2) -eq 0) { "Idle" } else { "Walk" }
    $start = Next01 * 2.0
    $speed = 0.75 + 0.5 * (Next01)
    $r = 0.75 + 0.25 * (Next01)
    $g = 0.75 + 0.25 * (Next01)
    $b = 0.75 + 0.25 * (Next01)
    $line = "    { `"id`": `"hero_$('{0:D3}' -f ($i + 1))`", `"mesh`": `"cube`", `"model`": `"assets/models/humanoid.glb`", `"transform`": { `"pos`": [" + (Fmt $x) + ", 0, " + (Fmt $z) + "], `"scale`": [1, 1, 1], `"yawDeg`": " + (Fmt $yaw) + " }, `"color`": [" + (Fmt $r) + ", " + (Fmt $g) + ", " + (Fmt $b) + "], `"anim`": { `"clip`": `"$clip`", `"loop`": true, `"speed`": " + (Fmt $speed) + ", `"start`": " + (Fmt $start) + " } }"
    if ($i -lt $count - 1) { $line += "," }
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
Make-LightsScene (Join-Path $outFull "bench_lights.json")
foreach ($n in 1, 10, 50, 100) {
  Make-AnimScene $n (Join-Path $outFull "bench_anim_$n.json")
}
Write-Host "[bench-scenes] wrote $outFull\bench_1k.json (1000 entities), bench_5k.json (5000), bench_lights.json (128 lights) and bench_anim_{1,10,50,100}.json"
