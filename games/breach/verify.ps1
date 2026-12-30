# verify.ps1 - one-command acceptance for NEON BREACH (ASCII only for PowerShell 5.1)
#   powershell -NoProfile -ExecutionPolicy Bypass -File games\breach\verify.ps1
param()

$Root = 'D:\Github\maque'
$Game = Join-Path $Root 'games\breach'
$Exe  = Join-Path $Root 'build-win-release\samples\player\maque_player.exe'

if (-not (Test-Path $Exe)) { Write-Host "[FAIL] player not found: $Exe" -ForegroundColor Red; exit 2 }

Set-Location $Root

$env:MAQUE_WINDOW = '1280x720'
$env:MAQUE_PACE = '0'
$cleanVars = @(
  'MAQUE_SIM', 'MAQUE_SIM_POINTER_AT', 'MAQUE_SIM_KEY_AT', 'MAQUE_TRACE_STATS',
  'MAQUE_GAME_BOT', 'MAQUE_GAME_DEBUG', 'MAQUE_GAME_START_WAVE', 'MAQUE_GAME_SKIP_INTRO',
  'MAQUE_GAME_GOD', 'MAQUE_GAME_WEATHER', 'MAQUE_GAME_TIME',
  'BREACH_MANUAL', 'BREACH_PHOTO', 'BREACH_WEATHER', 'BREACH_TIME'
)
function ResetEnv {
  foreach ($v in $cleanVars) { Remove-Item ("Env:" + $v) -ErrorAction SilentlyContinue }
}
ResetEnv

$script:fails = 0
$script:lines = @()

function Say([string]$text, [string]$color) {
  Write-Host $text -ForegroundColor $color
  $script:lines += $text
}

function RunPlayer([string[]]$argsList) {
  return (& $Exe @argsList 2>&1 | Out-String)
}

$deny = @(
  '\[script\] exception',
  'EXC ',
  'loadScene\(.+\) failed',
  'cannot read scene',
  'shot .+ failed',
  'texture not found',
  'texture preload .+ not found'
)

function Check([string]$name, [string]$out, [string[]]$must) {
  $bad = $false
  foreach ($d in $deny) {
    if ($out -match $d) { Say ("  deny-match: " + $d) 'Yellow'; $bad = $true }
  }
  foreach ($m in $must) {
    if ($out -notmatch $m) { Say ("  missing: " + $m) 'Yellow'; $bad = $true }
  }
  if ($bad) { $script:fails++; Say ("[FAIL] " + $name) 'Red'; return $false }
  Say ("[ok]   " + $name) 'Green'
  return $true
}

$shotDir = Join-Path $Game 'shots'
New-Item -ItemType Directory -Force -Path $shotDir | Out-Null

Say '=== NEON BREACH: verify ===' 'Cyan'

# 1) menu smoke + screenshots
$menuPng = Join-Path $shotDir 'menu.png'
Remove-Item $menuPng -ErrorAction SilentlyContinue
$out = RunPlayer @('--frames', '90', '--shot', $menuPng, '--shot-frame', '60', (Join-Path $Game 'menu.scn'))
$null = Check 'menu smoke' $out @('breach menu ready')
if ((Test-Path $menuPng) -and ((Get-Item $menuPng).Length -gt 30000)) {
  Say ("[ok]   shot menu.png (" + (Get-Item $menuPng).Length + " bytes)") 'Green'
} else { $script:fails++; Say '[FAIL] shot menu.png' 'Red' }

$env:BREACH_MANUAL = '1'
$manualPng = Join-Path $shotDir 'menu_manual.png'
Remove-Item $manualPng -ErrorAction SilentlyContinue
$out = RunPlayer @('--frames', '60', '--shot', $manualPng, '--shot-frame', '40', (Join-Path $Game 'menu.scn'))
ResetEnv
$null = Check 'field manual overlay' $out @('breach manual open', 'breach menu ready')

# 2) menu -> arena transition
$env:MAQUE_SIM = Join-Path $Game 'sims\menu_start.json'
$out = RunPlayer @('--frames', '150', (Join-Path $Game 'menu.scn'))
ResetEnv
$null = Check 'menu -> arena transition' $out @('breach menu start -> arena\.scn', 'breach ready wave=1', 'weather=CLEAR', 'wave start wave=1')

# 3) pointer lock, relative mouse look, firing, weapon switch, pause/resume
$env:MAQUE_SIM = Join-Path $Game 'sims\combat_controls.json'
$env:MAQUE_SIM_POINTER_AT = '30:rel:110:-25;34:rel:90:-15;40:rel:-60:10'
$env:MAQUE_SIM_KEY_AT = '25:86,38:84'
$env:MAQUE_GAME_SKIP_INTRO = '1'
$env:MAQUE_GAME_DEBUG = '1'
$out = RunPlayer @('--frames', '200', (Join-Path $Game 'arena.scn'))
ResetEnv
$okLock = Check 'pointer lock + mouse look + weather keys + pause/resume' $out @(
  'breach ready wave=1 .* lock=1',
  'breach weather=CLOUDY',
  'breach time=13:00',
  'breach pause lock=0',
  'breach resume lock=1',
  'breach status frame=180 .* lock=1'
)
$yawMatch = [regex]::Match($out, 'breach status frame=180 .* yaw=([-0-9.]+)')
if ($yawMatch.Success -and ([math]::Abs([double]$yawMatch.Groups[1].Value) -gt 0.1)) {
  Say ("[ok]   relative mouse look yaw=" + $yawMatch.Groups[1].Value) 'Green'
} else {
  $script:fails++
  Say '[FAIL] relative mouse look yaw did not change' 'Red'
}

# 4) bot combat wave 1-2 + beauty shot (separate calls because --shot exits after capturing)
$env:MAQUE_GAME_BOT = '1'
$env:MAQUE_GAME_SKIP_INTRO = '1'
$combatPng = Join-Path $shotDir 'combat.png'
Remove-Item $combatPng -ErrorAction SilentlyContinue
$null = RunPlayer @('--shot', $combatPng, '--shot-frame', '330', (Join-Path $Game 'arena.scn'))
$out = RunPlayer @('--frames', '1100', (Join-Path $Game 'arena.scn'))
ResetEnv
$null = Check 'bot wave 1 clear -> wave 2' $out @('wave start wave=1', 'wave clear wave=1', 'wave start wave=2')
if ((Test-Path $combatPng) -and ((Get-Item $combatPng).Length -gt 30000)) {
  Say ("[ok]   shot combat.png (" + (Get-Item $combatPng).Length + " bytes)") 'Green'
} else { $script:fails++; Say '[FAIL] shot combat.png' 'Red' }

# 4b) dynamic weather rain shot (preset 3)
$env:MAQUE_GAME_BOT = '1'
$env:MAQUE_GAME_SKIP_INTRO = '1'
$env:MAQUE_GAME_WEATHER = '3'
$env:MAQUE_GAME_TIME = '15.8'
$rainPng = Join-Path $shotDir 'weather_rain.png'
Remove-Item $rainPng -ErrorAction SilentlyContinue
$out = RunPlayer @('--shot', $rainPng, '--shot-frame', '210', (Join-Path $Game 'arena.scn'))
ResetEnv
$null = Check 'weather rain preset' $out @('weather=RAIN')
if ((Test-Path $rainPng) -and ((Get-Item $rainPng).Length -gt 30000)) {
  Say ("[ok]   shot weather_rain.png (" + (Get-Item $rainPng).Length + " bytes)") 'Green'
} else { $script:fails++; Say '[FAIL] shot weather_rain.png' 'Red' }

# 5) boss wave 5 full victory + boss beauty shot
$env:MAQUE_GAME_BOT = '1'
$env:MAQUE_GAME_START_WAVE = '5'
$env:MAQUE_GAME_SKIP_INTRO = '1'
$bossPng = Join-Path $shotDir 'boss.png'
Remove-Item $bossPng -ErrorAction SilentlyContinue
$null = RunPlayer @('--shot', $bossPng, '--shot-frame', '360', (Join-Path $Game 'arena.scn'))
$out = RunPlayer @('--frames', '2400', (Join-Path $Game 'arena.scn'))
ResetEnv
$null = Check 'boss wave 5 victory (storm)' $out @('weather=STORM', 'boss spawn', 'boss phase=2', 'boss phase=3', 'boss defeated', 'victory ')
if ((Test-Path $bossPng) -and ((Get-Item $bossPng).Length -gt 30000)) {
  Say ("[ok]   shot boss.png (" + (Get-Item $bossPng).Length + " bytes)") 'Green'
} else { $script:fails++; Say '[FAIL] shot boss.png' 'Red' }

# 6) idle gameover flow
$env:MAQUE_GAME_START_WAVE = '3'
$env:MAQUE_GAME_SKIP_INTRO = '1'
$out = RunPlayer @('--frames', '1500', (Join-Path $Game 'arena.scn'))
ResetEnv
$null = Check 'idle gameover flow' $out @('wave start wave=3', 'gameover wave=3')

# 7) determinism: two identical bot runs -> identical hash at frame 360
$hs = @()
for ($i = 0; $i -lt 2; $i++) {
  $env:MAQUE_GAME_BOT = '1'
  $env:MAQUE_GAME_SKIP_INTRO = '1'
  $out = RunPlayer @('--frames', '390', (Join-Path $Game 'arena.scn'))
  ResetEnv
  $m = [regex]::Match($out, 'breach status frame=360 .* hash=([0-9a-fA-F]+)')
  if ($m.Success) { $hs += $m.Groups[1].Value } else { $hs += 'none' }
}
if ($hs[0] -ne 'none' -and $hs[0] -eq $hs[1]) {
  Say ("[ok]   determinism hash@360=" + $hs[0]) 'Green'
} else {
  $script:fails++
  Say ("[FAIL] determinism: " + ($hs -join ' vs ')) 'Red'
}

# 8) perf budget (steady-state frames 120..360)
$env:MAQUE_GAME_BOT = '1'
$env:MAQUE_GAME_SKIP_INTRO = '1'
$env:MAQUE_TRACE_STATS = '1'
$out = RunPlayer @('--frames', '420', (Join-Path $Game 'arena.scn'))
ResetEnv

$draws = 0; $d3 = 0; $tris = 0; $total = 0.0; $logic = 0.0; $n = 0
$rows = [regex]::Matches($out, '\[stats\] frame=(\d+) fps=[\d.]+ total=([\d.]+)ms logic=([\d.]+) render=[\d.]+ present=[\d.]+ draws=(\d+) ui_draws=(\d+) 3d_draws=(\d+) tris=(\d+)')
foreach ($r in $rows) {
  $f = [int]$r.Groups[1].Value
  if ($f -lt 120 -or $f -gt 360) { continue }
  $total += [double]$r.Groups[2].Value
  $logic += [double]$r.Groups[3].Value
  $draws += [int]$r.Groups[4].Value
  $d3 += [int]$r.Groups[6].Value
  $tris += [int]$r.Groups[7].Value
  $n++
}
if ($n -gt 0) {
  $total = [math]::Round($total / $n, 2)
  $logic = [math]::Round($logic / $n, 2)
  $draws = [int]($draws / $n)
  $d3 = [int]($d3 / $n)
  $tris = [int]($tris / $n)
  Say ("  stats (avg of " + $n + " samples): draws=" + $draws + " 3d=" + $d3 + " tris=" + $tris + " total=" + $total + "ms logic=" + $logic + "ms") 'Gray'
} else {
  Say '  stats: no samples captured' 'Yellow'
}

if ($d3 -gt 0 -and $d3 -le 200) { Say ("[ok]   draw budget 3d_draws=" + $d3 + " <= 200") 'Green' }
else { $script:fails++; Say ("[FAIL] draw budget 3d_draws=" + $d3) 'Red' }

if ($total -gt 0 -and $total -le 18.0) { Say ("[ok]   frame budget total=" + $total + "ms <= 18ms") 'Green' }
else { $script:fails++; Say ("[FAIL] frame budget total=" + $total + "ms") 'Red' }

# 9) write perf report
$report = Join-Path $Game 'reports\perf.md'
New-Item -ItemType Directory -Force -Path (Split-Path $report) | Out-Null
$stamp = Get-Date -Format 'yyyy-MM-dd HH:mm'
$md = @()
$md += '# NEON BREACH Perf (1280x720, Release)'
$md += ''
$md += 'Collected: ' + $stamp
$md += ''
$md += '| metric | measured | budget |'
$md += '|---|---:|---:|'
$md += '| 3D draws | ' + $d3 + ' | <= 200 |'
$md += '| draws total (incl. UI) | ' + $draws + ' | - |'
$md += '| triangles | ' + $tris + ' | <= 250k |'
$md += '| frame total (avg) | ' + $total + ' ms | <= 18.0 ms |'
$md += '| logic, script+sim (avg) | ' + $logic + ' ms | <= 4.0 ms |'
$md += ''
$md += '## verify.ps1 output'
$md += ''
$md += '```'
$md += $script:lines
$md += '```'
Set-Content -Path $report -Value ($md -join "`r`n") -Encoding UTF8
Say ("report: " + $report) 'Cyan'

if ($script:fails -gt 0) {
  Say ("=== FAIL: " + $script:fails + " check(s) ===") 'Red'
  exit 1
}
Say '=== ALL OK ===' 'Green'
exit 0
