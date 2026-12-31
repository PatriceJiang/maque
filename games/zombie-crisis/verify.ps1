# verify.ps1 - one-command acceptance for Zombie Crisis (ASCII only; runs on Windows PowerShell 5.1 and pwsh)
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File games\zombie-crisis\verify.ps1
#   optional: -SkipShots (fast structural run), -KeepTmp (keep .qa_tmp logs/sims)
#
# Writes:
#   games/zombie-crisis/shots/*.png (+ contact_sheet.png)
#   games/zombie-crisis/reports/verify.md
# Exit code: 0 = all checks passed, 1 = at least one check failed, 2 = player binary missing.
param(
  [switch]$SkipShots,
  [switch]$KeepTmp
)
$ErrorActionPreference = 'Continue'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$Game = Join-Path $Root 'games\zombie-crisis'
$Exe  = Join-Path $Root 'build\samples\player\Release\maque_player.exe'
if (-not (Test-Path -LiteralPath $Exe)) { Write-Host "[FAIL] player not found: $Exe"; exit 2 }
Set-Location $Root

$TmpDir = Join-Path $Game '.qa_tmp'
if (Test-Path -LiteralPath $TmpDir) { Remove-Item -LiteralPath $TmpDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $TmpDir | Out-Null
$StoreDir = Join-Path $TmpDir 'store'
New-Item -ItemType Directory -Force -Path $StoreDir | Out-Null
$StoreSpec = 'file://' + ($StoreDir -replace '\\', '/')
$ShotDir = Join-Path $Game 'shots'
$ReportDir = Join-Path $Game 'reports'
New-Item -ItemType Directory -Force -Path $ShotDir | Out-Null
New-Item -ItemType Directory -Force -Path $ReportDir | Out-Null
$ReportPath = Join-Path $ReportDir 'verify.md'
$FontPath = Join-Path $Root 'scenes\fonts\AlibabaPuHuiTi-3-55-Regular.ttf'

# Tunable capture frames (1280x720, 60 Hz fixed step). Calibrated against the current build.
# The shot runs also assert state logs (boss_spawn / wall_destroyed / pause / gameover) so a
# too-early capture fails loudly instead of silently shipping a wrong frame.
$FrameMenu = 100
$FrameManual = 80
$FrameCombat = 380
$FrameRocket = 250
$FrameBoss = 900
$FrameVerifyBoss = 2000
$FramePause = 262

$FramesWaves = 4800
$FramesBoss = 4200
$FramesDeathBot = 2400
$FramesPerf = 540
$FramesFireMg = 1520
$FramesFireRocket = 920

function Scene([string]$name) { return (Join-Path $Game $name) }
function Sim([string]$name) { return (Join-Path $Game ('sims\' + $name)) }

$script:cleanVars = @(
  'MAQUE_SIM', 'MAQUE_SIM_POINTER_AT', 'MAQUE_SIM_KEY_AT', 'MAQUE_SIM_CLICK', 'MAQUE_TRACE_STATS', 'MAQUE_TRACE',
  'MAQUE_STORAGE', 'MAQUE_STORAGE_ROOT', 'MAQUE_UID', 'MAQUE_SESSION', 'MAQUE_WINDOW', 'MAQUE_PACE', 'MAQUE_AUDIO',
  'MAQUE_ZC_BOT', 'MAQUE_ZC_GOD', 'MAQUE_ZC_START_WAVE', 'MAQUE_ZC_SKIP_INTRO', 'MAQUE_ZC_DIFFICULTY', 'MAQUE_ZC_SEED',
  'MAQUE_ZC_DEBUG', 'MAQUE_ZC_HASH_AT', 'MAQUE_ZC_LOADOUT', 'MAQUE_ZC_WEAPON', 'MAQUE_ZC_PREFER', 'MAQUE_ZC_BUFFS',
  'MAQUE_ZC_TEST', 'MAQUE_ZC_BOT_WALL', 'MAQUE_ZC_MANUAL', 'MAQUE_ZC_MUTE', 'MAQUE_ZC_VOLUME',
  'MAQUE_ZC_START_AT', 'MAQUE_ZC_PROFILE'
)
function ResetEnv {
  foreach ($v in $script:cleanVars) { Remove-Item ('Env:' + $v) -ErrorAction SilentlyContinue }
  $env:MAQUE_WINDOW = '1280x720'
  $env:MAQUE_PACE = '0'
  $env:MAQUE_AUDIO = 'null'
  $env:MAQUE_STORAGE = 'mem://'
}
ResetEnv

$script:deny = @(
  '\[script\] exception', 'EXC ', 'loadScene\(.+\) failed', 'cannot read scene', 'shot .+ failed',
  'texture not found', 'texture preload .+ not found', '"event":"panic"', 'Uncaught ', 'TypeError'
)

$script:results = New-Object System.Collections.ArrayList
$script:issues = New-Object System.Collections.ArrayList
$script:passes = 0
$script:fails = 0
$script:ck = $null
$script:unit = @{ tests = 0; pass = 0; fail = 0 }
$script:perf = @{}
$script:shotRows = New-Object System.Collections.ArrayList
$script:notes = New-Object System.Collections.ArrayList
$script:lastWall = 0.0

function Write-Step([string]$msg) {
  Write-Host ''
  Write-Host ('== ' + $msg + ' ==') -ForegroundColor Cyan
}
function Start-Check { $script:ck = [System.Diagnostics.Stopwatch]::StartNew() }
function AddResult {
  param([string]$id, [string]$name, [bool]$ok, [string]$detail = '', [string]$repro = '', [double]$sec = -1)
  if ($sec -ge 0) {
    # explicit duration (multi-check runs); clear the running timer if it belongs to this stage
  } elseif ($null -ne $script:ck) {
    $sec = [math]::Round($script:ck.Elapsed.TotalSeconds, 2)
  } else {
    $sec = 0.0
  }
  $script:ck = $null
  [void]$script:results.Add([pscustomobject]@{ Id = $id; Name = $name; Ok = $ok; Detail = $detail; Repro = $repro; Sec = $sec })
  if ($ok) {
    $script:passes++
    $line = '[ok]   ' + $name
    if ($detail) { $line += '  [' + $detail + ']' }
    Write-Host $line -ForegroundColor Green
  } else {
    $script:fails++
    $line = '[FAIL] ' + $name
    if ($detail) { $line += '  [' + $detail + ']' }
    Write-Host $line -ForegroundColor Red
    [void]$script:issues.Add([pscustomobject]@{ Name = $name; Detail = $detail; Repro = $repro })
  }
}
function Run-Player {
  param([string[]]$PlayerArgs)
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $out = & $Exe @PlayerArgs 2>&1 | Out-String
  $sw.Stop()
  $script:lastWall = [math]::Round($sw.Elapsed.TotalSeconds, 2)
  return $out
}
function Get-Statuses([string]$out) {
  $list = New-Object System.Collections.ArrayList
  foreach ($line in ($out -split "\r?\n")) {
    if ($line -match '\[zc\] status ') {
      $kv = @{}
      foreach ($m in [regex]::Matches($line, '([A-Za-z_][A-Za-z0-9_]*)=([^\s]+)')) {
        $kv[$m.Groups[1].Value] = $m.Groups[2].Value
      }
      if ($kv.ContainsKey('frame')) {
        $kv['_frame'] = [int]$kv['frame']
        [void]$list.Add($kv)
      }
    }
  }
  return $list
}
function Get-StatusMap([string]$out) {
  $map = @{}
  foreach ($s in @(Get-Statuses $out)) { $map[[int]$s['_frame']] = $s }
  return $map
}
function New-SimFile {
  param([string]$name, [object[]]$events)
  $p = Join-Path $TmpDir ($name + '.json')
  $obj = [ordered]@{ name = $name; space = 'window'; events = $events }
  $json = $obj | ConvertTo-Json -Depth 6
  Set-Content -LiteralPath $p -Value $json -Encoding ASCII
  return $p
}
function Check-Out {
  param([string]$id, [string]$name, [string]$out, [string[]]$must, [string]$repro = '', [string]$extra = '')
  $bad = New-Object System.Collections.ArrayList
  foreach ($d in $script:deny) { if ($out -match $d) { [void]$bad.Add('deny:' + $d) } }
  foreach ($m in $must) { if ($out -notmatch $m) { [void]$bad.Add('missing:' + $m) } }
  if ($bad.Count -eq 0) { AddResult $id $name $true $extra $repro }
  else { AddResult $id $name $false (($bad -join '; ')) $repro }
}
function Check-Shot {
  param([string]$id, [string]$name, [string]$out, [string]$png, [int]$minBytes, [string[]]$must, [string]$repro = '', [string]$extra = '')
  $bad = New-Object System.Collections.ArrayList
  foreach ($d in $script:deny) { if ($out -match $d) { [void]$bad.Add('deny:' + $d) } }
  foreach ($m in $must) { if ($out -notmatch $m) { [void]$bad.Add('missing:' + $m) } }
  $len = 0
  if (-not (Test-Path -LiteralPath $png)) { [void]$bad.Add('png missing') }
  else {
    $len = (Get-Item -LiteralPath $png).Length
    if ($len -lt $minBytes) { [void]$bad.Add('png too small: ' + $len + ' bytes') }
  }
  if ($bad.Count -eq 0) {
    $d = 'bytes=' + $len
    if ($extra) { $d += '; ' + $extra }
    [void]$script:shotRows.Add([pscustomobject]@{ Path = (Split-Path $png -Leaf); Bytes = $len; Note = $extra })
    AddResult $id $name $true $d $repro
  } else {
    AddResult $id $name $false (($bad -join '; ')) $repro
  }
}
function Check-Sub([string]$id, [string]$name, [bool]$ok, [string]$detail, [string]$repro, [double]$sec = -1) {
  AddResult $id $name $ok $detail $repro $sec
}

# Read effective world info from config/world.json (never hard-code 2400x1600 or 9600x6400)
$worldCfg = Get-Content -LiteralPath (Join-Path $Game 'config\world.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$tileW = if ($worldCfg.tileWidth) { [int]$worldCfg.tileWidth } else { [int]$worldCfg.width }
$tileH = if ($worldCfg.tileHeight) { [int]$worldCfg.tileHeight } else { [int]$worldCfg.height }
$repX = if ($worldCfg.repeatX) { [int]$worldCfg.repeatX } else { 1 }
$repY = if ($worldCfg.repeatY) { [int]$worldCfg.repeatY } else { 1 }
$worldW = if ($worldCfg.worldWidth) { [int]$worldCfg.worldWidth } else { [int]$worldCfg.width }
$worldH = if ($worldCfg.worldHeight) { [int]$worldCfg.worldHeight } else { [int]$worldCfg.height }
$startTx = 0; $startTy = 0
if ($worldCfg.startTile) {
  if ($null -ne $worldCfg.startTile.tx) { $startTx = [int]$worldCfg.startTile.tx }
  if ($null -ne $worldCfg.startTile.ty) { $startTy = [int]$worldCfg.startTile.ty }
}

$playerInfo = Get-Item -LiteralPath $Exe
$nodeVer = (& node --version 2>&1 | Out-String).Trim()
$pyVer = (& python --version 2>&1 | Out-String).Trim()
$stamp = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'

Write-Host '=== Zombie Crisis: verify ===' -ForegroundColor Cyan
Write-Host ('root=' + $Root)
Write-Host ('world: tile=' + $tileW + 'x' + $tileH + ' repeat=' + $repX + 'x' + $repY + ' effective=' + $worldW + 'x' + $worldH + ' startTile=(' + $startTx + ',' + $startTy + ')')

# =====================================================================
# 1) Node unit tests
# =====================================================================
Write-Step '1) Node unit tests (data / combat / mathx / flow / world)'
Start-Check
$unitOut = & node --test --test-reporter=tap 'games/zombie-crisis/tests/*.test.mjs' 2>&1 | Out-String
$mt = [regex]::Match($unitOut, '(?m)^# tests (\d+)')
$mp = [regex]::Match($unitOut, '(?m)^# pass (\d+)')
$mf = [regex]::Match($unitOut, '(?m)^# fail (\d+)')
if ($mt.Success) { $script:unit.tests = [int]$mt.Groups[1].Value }
if ($mp.Success) { $script:unit.pass = [int]$mp.Groups[1].Value }
if ($mf.Success) { $script:unit.fail = [int]$mf.Groups[1].Value }
$unitFails = @()
foreach ($m in [regex]::Matches($unitOut, '(?m)^not ok \d+ - (.+)$')) { $unitFails += $m.Groups[1].Value.Trim() }
$unitOk = ($script:unit.tests -gt 0 -and $script:unit.fail -eq 0 -and $script:unit.pass -eq $script:unit.tests)
$unitDetail = 'pass=' + $script:unit.pass + '/' + $script:unit.tests + ' fail=' + $script:unit.fail
if ($unitFails.Count -gt 0) { $unitDetail += ' failing=' + ($unitFails -join ' | ') }
AddResult 'unit' ('Node unit tests (' + $script:unit.pass + '/' + $script:unit.tests + ' passed)') $unitOk $unitDetail 'node --test games/zombie-crisis/tests/*.test.mjs'

# =====================================================================
# 2) Weapon mechanics self-test (MAQUE_ZC_TEST=weapons)
# =====================================================================
Write-Step '2) Weapon mechanics self-test (MAQUE_ZC_TEST=weapons)'
Start-Check
ResetEnv
$env:MAQUE_ZC_TEST = 'weapons'
$env:MAQUE_ZC_SEED = '20261231'
$outWeapons = Run-Player @('--frames', '12', (Scene 'game.scn'))
ResetEnv
$wpNames = @()
foreach ($m in [regex]::Matches($outWeapons, '\[zc-test\] PASS ([a-z_]+)')) { $wpNames += $m.Groups[1].Value }
$wfNames = @()
foreach ($m in [regex]::Matches($outWeapons, '\[zc-test\] FAIL ([a-z_]+)')) { $wfNames += $m.Groups[1].Value }
$mapLine = ''
$mapMatch = [regex]::Match($outWeapons, '\[zc\] map ([^\r\n]+)')
if ($mapMatch.Success) { $mapLine = $mapMatch.Groups[1].Value.Trim() }
$needTests = @('mg_pierce_two', 'shotgun_pellets', 'shotgun_knockback', 'bullet_cannot_break_wall', 'bullet_blocked_by_wall', 'rocket_breaks_wall', 'rocket_splash_kill', 'rocket_wall_precision', 'bullet_travels_before_hit', 'damage_buff', 'pistol_body_hit', 'uzi_hit', 'grenade_explode_kill', 'mine_trigger_kill')
$missingTests = @()
foreach ($n in $needTests) { if ($wpNames -notcontains $n) { $missingTests += $n } }
$wOk = ($wpNames.Count -eq 14 -and $wfNames.Count -eq 0 -and $missingTests.Count -eq 0 -and ($outWeapons -match '\[zc\] test summary pass=14 fail=0') -and ($outWeapons -match '\[zc\] test done'))
$wDetail = 'PASS=' + $wpNames.Count + ' summary pass=14 fail=0' + $(if ($missingTests.Count -gt 0) { ' missing=' + ($missingTests -join ',') } else { '' }) + $(if ($wfNames.Count -gt 0) { ' FAIL=' + ($wfNames -join ',') } else { '' })
Check-Sub 'weapons-selftest' 'MAQUE_ZC_TEST=weapons: 14 PASS / summary pass=14 fail=0' $wOk $wDetail 'MAQUE_ZC_TEST=weapons MAQUE_ZC_SEED=20261231 MAQUE_STORAGE=mem:// MAQUE_AUDIO=null maque_player --frames 12 games/zombie-crisis/game.scn'

# =====================================================================
# 3) Menu -> game (mouse + keyboard)
# =====================================================================
Write-Step '3) Menu: manual / difficulty / volume / mute / start -> game'
# 3a) mouse flow (reuses sims/menu_mouse.json)
Start-Check
ResetEnv
$env:MAQUE_SIM = Sim 'menu_mouse.json'
$outMenuMouse = Run-Player @('--frames', '170', (Scene 'menu.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
Check-Out 'menu-mouse' 'menu mouse flow: nightmare + volume + mute + manual + CTA -> game' $outMenuMouse @(
  '\[zc-menu\] ready difficulty=1 best=0 wave=0 volume=100 muted=0',
  '\[zc-menu\] difficulty=3',
  '\[zc-menu\] volume=47',
  '\[zc-menu\] mute=1',
  '\[zc-menu\] mute=0',
  '\[zc-menu\] manual open',
  '\[zc-menu\] manual close',
  'manual close[\s\S]*start difficulty=3',
  '\[zc\] ready difficulty=nightmare wave=1 total=82'
) 'MAQUE_SIM=games/zombie-crisis/sims/menu_mouse.json maque_player --frames 170 games/zombie-crisis/menu.scn' ('wall=' + $script:lastWall + 's')

# 3b) keyboard flow (reuses sims/menu_keys.json)
Start-Check
ResetEnv
$env:MAQUE_SIM = Sim 'menu_keys.json'
$outMenuKeys = Run-Player @('--frames', '200', (Scene 'menu.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
Check-Out 'menu-keys' 'menu keyboard flow: arrows/1-4 + volume + mute + manual + Space -> game' $outMenuKeys @(
  '\[zc-menu\] ready difficulty=1',
  '\[zc-menu\] difficulty=2',
  '\[zc-menu\] difficulty=3',
  '\[zc-menu\] difficulty=0',
  '\[zc-menu\] volume=95',
  '\[zc-menu\] volume=90',
  '\[zc-menu\] mute=1',
  '\[zc-menu\] mute=0',
  '\[zc-menu\] manual open',
  '\[zc-menu\] manual close',
  '\[zc-menu\] start difficulty=3',
  '\[zc\] ready difficulty=nightmare wave=1 total=82'
) 'MAQUE_SIM=games/zombie-crisis/sims/menu_keys.json maque_player --frames 200 games/zombie-crisis/menu.scn' ('wall=' + $script:lastWall + 's')

# 3c) Enter start + expert + manual + mute via sims/qa_menu_enter.json
Start-Check
ResetEnv
$env:MAQUE_SIM = Sim 'qa_menu_enter.json'
$outMenuEnter = Run-Player @('--frames', '180', (Scene 'menu.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
Check-Out 'menu-enter' 'menu Enter start: RIGHT -> expert, H manual, M mute, Enter -> game' $outMenuEnter @(
  '\[zc-menu\] ready difficulty=1',
  '\[zc-menu\] difficulty=2',
  '\[zc-menu\] manual open',
  '\[zc-menu\] manual close',
  '\[zc-menu\] mute=1',
  '\[zc-menu\] mute=0',
  '\[zc-menu\] start difficulty=2',
  '\[zc\] ready difficulty=expert wave=1 total=48'
) 'MAQUE_SIM=games/zombie-crisis/sims/qa_menu_enter.json maque_player --frames 180 games/zombie-crisis/menu.scn' ('wall=' + $script:lastWall + 's')

# =====================================================================
# 4) Combat input: WASD / dash / pause+resume / weapon switch / mute / aim+fire
# =====================================================================
Write-Step '4) Combat input (sim): WASD, dash, pause/resume, weapon switch, mute, aim + fire'
# 4a) baseline (no input) + moves sim, both with DEBUG status
Start-Check
ResetEnv
$env:MAQUE_ZC_LOADOUT = 'shotgun,mg,rocket'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_DEBUG = '1'
$outMoveBase = Run-Player @('--frames', '130', (Scene 'game.scn'))
$env:MAQUE_SIM = Sim 'qa_combat_moves.json'
$outMoves = Run-Player @('--frames', '980', (Scene 'game.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
ResetEnv
$moveSec = $script:lastWall
$baseMap = Get-StatusMap $outMoveBase
$movMap = Get-StatusMap $outMoves
$reproMoves = 'MAQUE_ZC_LOADOUT=shotgun,mg,rocket MAQUE_ZC_GOD=1 MAQUE_ZC_DEBUG=1 MAQUE_SIM=games/zombie-crisis/sims/qa_combat_moves.json maque_player --frames 980 games/zombie-crisis/game.scn'
$hasXY = ($baseMap.ContainsKey(120) -and $baseMap[120].ContainsKey('x') -and $baseMap[120].ContainsKey('y'))
$hasAmmo = ($baseMap.ContainsKey(120) -and $baseMap[120].ContainsKey('ammo'))
if ($hasXY -and $movMap.ContainsKey(120) -and $movMap.ContainsKey(240) -and $movMap.ContainsKey(360)) {
  $b0 = $baseMap[120]; $s120 = $movMap[120]; $s240 = $movMap[240]; $s360 = $movMap[360]
  $dx1 = [math]::Round([double]$s120['x'] - [double]$b0['x'], 1)
  $dy1 = [math]::Round([double]$s120['y'] - [double]$b0['y'], 1)
  $ok1 = ($dx1 -ge 320 -and $dx1 -le 365 -and $dy1 -ge -165 -and $dy1 -le -125)
  Check-Sub 'input-wasd' 'WASD movement (W 25f + D 60f): x +345 / y -143.8 px' $ok1 ('dx=' + $dx1 + ' dy=' + $dy1 + ' (expect +345.0 / -143.8, status@120 vs baseline)') $reproMoves $moveSec
  $dx2 = [math]::Round([double]$s240['x'] - [double]$s120['x'], 1)
  $dy2 = [math]::Round([double]$s240['y'] - [double]$s120['y'], 1)
  $ok2 = ([math]::Abs($dx2) -le 4 -and $dy2 -ge 380 -and $dy2 -le 485)
  Check-Sub 'input-dash' 'Space dash (S held): ~430px down in 60 frames instead of 345px' $ok2 ('dx=' + $dx2 + ' dy=' + $dy2 + ' (expect 0 / ~+430; plain S would be +345)') $reproMoves 0
  $dx3 = [math]::Round([double]$s360['x'] - [double]$s240['x'], 1)
  $dy3 = [math]::Round([double]$s360['y'] - [double]$s240['y'], 1)
  $pauseLogs = (($outMoves -match '\[zc\] pause wave=') -and ($outMoves -match '\[zc\] resume wave='))
  # At speed 345, holding D stops at warehouse left wall; 55 paused frames freeze motion
  $ok3 = ($pauseLogs -and $dx3 -ge 110 -and $dx3 -le 345 -and [math]::Abs($dy3) -le 4)
  Check-Sub 'input-pause-resume' 'P pause / P resume: D movement frozen for 55 paused frames' $ok3 ('dx=' + $dx3 + ' dy=' + $dy3 + ' (expect ~+139..316 frozen; pause+resume logs=' + $pauseLogs + ')') $reproMoves 0
} elseif (-not $hasXY) {
  # Fallback evidence without x/y in status: hash equivalence + distinct directions.
  $rBase = $reproMoves
  $h = @{}
  $mk = {
    param($nm, $ev)
    $p = New-SimFile $nm $ev
    $env:MAQUE_ZC_LOADOUT = 'shotgun,mg,rocket'; $env:MAQUE_ZC_GOD = '1'; $env:MAQUE_ZC_DEBUG = '1'
    $env:MAQUE_SIM = $p
    $o = Run-Player @('--frames', '130', (Scene 'game.scn'))
    Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
    $m = Get-StatusMap $o
    if ($m.ContainsKey(120)) { return $m[120]['hash'] } else { return 'none' }
  }
  $wOnly = & $mk 'fb_w_only' @(@{ frame = 5; type = 'key_down'; key = 87 }, @{ frame = 65; type = 'key_up'; key = 87 })
  $wOnly2 = & $mk 'fb_w_only2' @(@{ frame = 5; type = 'key_down'; key = 87 }, @{ frame = 65; type = 'key_up'; key = 87 })
  $wPause = & $mk 'fb_w_pause' @(@{ frame = 5; type = 'key_down'; key = 87 }, @{ frame = 40; type = 'key_down'; key = 80 }, @{ frame = 90; type = 'key_down'; key = 80 }, @{ frame = 115; type = 'key_up'; key = 87 })
  $wLong = & $mk 'fb_w_long' @(@{ frame = 5; type = 'key_down'; key = 87 }, @{ frame = 115; type = 'key_up'; key = 87 })
  $sOnly = & $mk 'fb_s_only' @(@{ frame = 5; type = 'key_down'; key = 83 }, @{ frame = 65; type = 'key_up'; key = 83 })
  $aOnly = & $mk 'fb_a_only' @(@{ frame = 5; type = 'key_down'; key = 65 }, @{ frame = 65; type = 'key_up'; key = 65 })
  $dOnly = & $mk 'fb_d_only' @(@{ frame = 5; type = 'key_down'; key = 68 }, @{ frame = 65; type = 'key_up'; key = 68 })
  $dashHash = & $mk 'fb_dash' @(@{ frame = 5; type = 'key_down'; key = 87 }, @{ frame = 30; type = 'key_down'; key = 2 }, @{ frame = 65; type = 'key_up'; key = 87 })
  $baseHash = 'none'
  if ($baseMap.ContainsKey(120)) { $baseHash = $baseMap[120]['hash'] }
  $allDirs = @($wOnly, $sOnly, $aOnly, $dOnly)
  $distinct = ($allDirs -contains $wOnly) -and ($allDirs -contains $sOnly) -and ($allDirs -contains $aOnly) -and ($allDirs -contains $dOnly) -and (($allDirs | Select-Object -Unique).Count -eq 4)
  $ok1 = ($wOnly -ne 'none' -and $baseHash -ne 'none' -and $wOnly -ne $baseHash -and $distinct -and $wOnly -eq $wOnly2)
  Check-Sub 'input-wasd' 'WASD: W/A/S/D each change state (distinct hashes), reproducible' $ok1 ('baseline=' + $baseHash + ' W=' + $wOnly + ' S=' + $sOnly + ' A=' + $aOnly + ' D=' + $dOnly + ' W2=' + $wOnly2 + ' (status x/y not logged; hash-based fallback)') $reproMoves $moveSec
  $okP = ($wPause -eq $wOnly -and $wLong -ne $wOnly)
  Check-Sub 'input-pause-resume' 'P pause/resume: paused run == 60-frame run hash; unpaused 110-frame run differs; pause/resume logs' ($okP -and ($outMoves -match '\[zc\] pause wave=') -and ($outMoves -match '\[zc\] resume wave=')) ('W60=' + $wOnly + ' W115+pause40..90=' + $wPause + ' W115=' + $wLong + ' (hash equivalence proves movement frozen while paused)') $reproMoves 0
  $okD = ($dashHash -ne 'none' -and $dashHash -ne $wOnly -and $dashHash -ne $sOnly -and $dashHash -ne $aOnly -and $dashHash -ne $dOnly)
  Check-Sub 'input-dash' 'Space dash: W+Space state differs from plain W/A/S/D hashes' $okD ('W=' + $wOnly + ' W+Space=' + $dashHash + ' (hash-based fallback)') $reproMoves 0
} else {
  Check-Sub 'input-wasd' 'WASD movement' $false 'status frames missing (120/240/360) or x/y missing' $reproMoves $moveSec
  Check-Sub 'input-dash' 'Space dash' $false 'status frames missing' $reproMoves 0
  Check-Sub 'input-pause-resume' 'P pause / P resume' $false 'status frames missing' $reproMoves 0
}
# Weapon switching (status weapon field) + mute logs
$wseq = @()
foreach ($f in @(120, 480, 600, 720, 840, 960)) {
  if ($movMap.ContainsKey($f) -and $movMap[$f].ContainsKey('weapon')) { $wseq += ($f.ToString() + '=' + $movMap[$f]['weapon']) } else { $wseq += ($f.ToString() + '=?') }
}
$wOk = ($movMap.ContainsKey(120) -and $movMap[120]['weapon'] -eq 'shotgun' -and $movMap.ContainsKey(480) -and $movMap[480]['weapon'] -eq 'mg' -and $movMap.ContainsKey(600) -and $movMap[600]['weapon'] -eq 'rocket' -and $movMap.ContainsKey(720) -and $movMap[720]['weapon'] -eq 'rocket' -and $movMap.ContainsKey(840) -and $movMap[840]['weapon'] -eq 'pistol' -and $movMap.ContainsKey(960) -and $movMap[960]['weapon'] -eq 'shotgun')
$wseqStr = ($wseq -join ' ')
Check-Sub 'input-weapon-switch' 'keys 4/5/2/1/3: shotgun -> mg -> rocket -> (uzi unowned, stays rocket) -> pistol -> shotgun' $wOk ($wseqStr + ' (expected 120=shotgun 480=mg 600=rocket 720=rocket 840=pistol 960=shotgun)') $reproMoves 0
$mOk = (($outMoves -match '\[zc\] mute=1') -and ($outMoves -match '\[zc\] mute=0'))
Check-Sub 'input-mute' 'M toggles mute on/off (logs mute=1 then mute=0)' $mOk 'mute=1 + mute=0 logs' $reproMoves 0

# 4b) real mouse aim + left click: rocket destroys a thin wall (sweep fire)
Start-Check
ResetEnv
$env:MAQUE_ZC_LOADOUT = 'shotgun,mg,rocket'
$env:MAQUE_ZC_WEAPON = 'rocket'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_DEBUG = '1'
$env:MAQUE_SIM = Sim 'qa_fire_rocket.json'
$outFireRocket = Run-Player @('--frames', "$FramesFireRocket", (Scene 'game.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
ResetEnv
$rocketSec = $script:lastWall
$wallMatches = [regex]::Matches($outFireRocket, '\[zc\] wall_destroyed id=([^\s]+)')
$wallIds = @(); foreach ($m in $wallMatches) { $wallIds += $m.Groups[1].Value }
$ammoNote = ''
$ammoOk = $true
$rmap = Get-StatusMap $outFireRocket
if ($hasAmmo -and $rmap.ContainsKey(120) -and $rmap.ContainsKey(840)) {
  $a0 = [int]$rmap[120]['ammo']; $a1 = [int]$rmap[840]['ammo']
  $ammoNote = '; rocket ammo ' + $a0 + '->' + $a1
  $ammoOk = ($a1 -lt $a0)
}
$okR = ($wallIds.Count -ge 1 -and $ammoOk)
Check-Sub 'fire-rocket-wall' 'mouse aim + left click: rocket destroys warehouse thin wall (wall_destroyed)' $okR ('wall_destroyed=' + ($wallIds -join ',') + $ammoNote + '; sweeps upper/right screen') 'MAQUE_ZC_LOADOUT=shotgun,mg,rocket MAQUE_ZC_WEAPON=rocket MAQUE_ZC_GOD=1 MAQUE_ZC_DEBUG=1 MAQUE_SIM=games/zombie-crisis/sims/qa_fire_rocket.json maque_player --frames 920 games/zombie-crisis/game.scn' $rocketSec

# 4c) real mouse aim + left click: MG damages enemies (score/kills rise, ammo drops)
Start-Check
ResetEnv
$env:MAQUE_ZC_LOADOUT = 'shotgun,mg,rocket'
$env:MAQUE_ZC_WEAPON = 'mg'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_DEBUG = '1'
$env:MAQUE_SIM = Sim 'qa_fire_mg.json'
$outFireMg = Run-Player @('--frames', "$FramesFireMg", (Scene 'game.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
ResetEnv
$mgSec = $script:lastWall
$mmap = Get-StatusMap $outFireMg
$maxKills = 0; $maxScore = 0; $firstHitFrame = -1
foreach ($k in ($mmap.Keys | Sort-Object)) {
  $s = $mmap[$k]
  $kk = 0; $sc = 0
  if ($s.ContainsKey('kills')) { $kk = [int]$s['kills'] }
  if ($s.ContainsKey('score')) { $sc = [int]$s['score'] }
  if ($kk -gt $maxKills) { $maxKills = $kk }
  if ($sc -gt $maxScore) { $maxScore = $sc }
  if ($firstHitFrame -lt 0 -and ($kk -gt 0 -or $sc -gt 0)) { $firstHitFrame = [int]$k }
}
$mgAmmoNote = ''
$mgAmmoOk = $true
if ($hasAmmo -and $mmap.ContainsKey(120) -and $mmap.ContainsKey(1440)) {
  $ma0 = [int]$mmap[120]['ammo']; $ma1 = [int]$mmap[1440]['ammo']
  $mgAmmoNote = '; ammo ' + $ma0 + '->' + $ma1
  $mgAmmoOk = ($ma1 -lt $ma0)
}
$okMg = ($maxKills -ge 1 -and $maxScore -gt 0 -and $mgAmmoOk)
Check-Sub 'fire-mg-damage' 'mouse aim + left click: MG sweep kills/damages enemies (score/kills rise, ammo drops)' $okMg ('maxKills=' + $maxKills + ' maxScore=' + $maxScore + ' firstHitFrame=' + $firstHitFrame + $mgAmmoNote) 'MAQUE_ZC_LOADOUT=shotgun,mg,rocket MAQUE_ZC_WEAPON=mg MAQUE_ZC_GOD=1 MAQUE_ZC_DEBUG=1 MAQUE_SIM=games/zombie-crisis/sims/qa_fire_mg.json maque_player --frames 1520 games/zombie-crisis/game.scn' $mgSec

# =====================================================================
# 5) Natural drops / pickups + wave progression (bot + god, easy)
# =====================================================================
Write-Step '5) Natural weapon drops/pickups + wave 1 -> wave 2 (bot+god, easy)'
Start-Check
ResetEnv
$env:MAQUE_ZC_BOT = '1'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_DIFFICULTY = '0'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$outWaves = Run-Player @('--frames', "$FramesWaves", (Scene 'game.scn'))
ResetEnv
$waveSec = $script:lastWall
$dropIds = @(); foreach ($m in [regex]::Matches($outWaves, '\[zc\] weapon_drop id=([a-z]+) kills=(\d+)')) { $dropIds += ($m.Groups[1].Value + '@' + $m.Groups[2].Value) }
$pickIds = @(); foreach ($m in [regex]::Matches($outWaves, '\[zc\] pickup weapon=([a-z]+)')) { $pickIds += $m.Groups[1].Value }
$needW = @('shotgun', 'uzi', 'mg')
$missD = @(); foreach ($n in $needW) { if (($dropIds | Where-Object { $_ -like ($n + '@*') }).Count -eq 0) { $missD += $n } }
$missP = @(); foreach ($n in $needW) { if ($pickIds -notcontains $n) { $missP += $n } }
$okDrops = ($missD.Count -eq 0 -and $missP.Count -eq 0)
$reproWaves = 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_DIFFICULTY=0 MAQUE_ZC_SKIP_INTRO=1 maque_player --frames 4000 games/zombie-crisis/game.scn'
Check-Sub 'drops-natural' 'natural drops + bot pickups: shotgun / uzi / mg (no LOADOUT)' $okDrops ('weapon_drop=[' + ($dropIds -join ' ') + '] pickup=[' + ($pickIds -join ' ') + ']' + $(if ($missD.Count -gt 0) { ' missingDrop=' + ($missD -join ',') } else { '' }) + $(if ($missP.Count -gt 0) { ' missingPickup=' + ($missP -join ',') } else { '' })) $reproWaves $waveSec
$m1 = [regex]::Match($outWaves, '\[zc\] wave_start wave=1 total=(\d+) boss=(\d+) gap=([\d.]+) inter=([\d.]+)')
$m2 = [regex]::Match($outWaves, '\[zc\] wave_start wave=2 total=(\d+) boss=(\d+) gap=([\d.]+) inter=([\d.]+)')
$m3 = [regex]::Match($outWaves, '\[zc\] wave_start wave=3 total=(\d+) boss=(\d+) gap=([\d.]+) inter=([\d.]+)')
$waveDetail = ''
$okWave = $false
if ($m1.Success -and $m2.Success -and $m3.Success) {
  $t1 = [int]$m1.Groups[1].Value; $t2 = [int]$m2.Groups[1].Value
  $g1 = [double]$m1.Groups[3].Value; $g2 = [double]$m2.Groups[3].Value
  $i1 = [double]$m1.Groups[4].Value; $i2 = [double]$m2.Groups[4].Value
  $t3 = [int]$m3.Groups[1].Value; $g3 = [double]$m3.Groups[3].Value; $i3 = [double]$m3.Groups[4].Value
  $okWave = ($t1 -eq 18 -and $t2 -eq 24 -and $t2 -gt $t1 -and $g2 -lt $g1 -and $i2 -lt $i1 -and [math]::Abs($g1 - 0.80) -lt 0.001 -and [math]::Abs($g2 - 0.72) -lt 0.001 -and [math]::Abs($i1 - 7.0) -lt 0.001 -and [math]::Abs($i2 - 6.6) -lt 0.001 -and $t3 -gt $t2 -and $g3 -lt $g2 -and $i3 -lt $i2 -and ($outWaves -match '\[zc\] wave_clear wave=1 ') -and ($outWaves -match '\[zc\] wave_clear wave=2 ') -and ($outWaves -match '\[zc\] ready difficulty=easy wave=1 total=18'))
  $waveDetail = 'w1 total=' + $t1 + ' gap=' + $g1 + ' inter=' + $i1 + '; w2 total=' + $t2 + ' gap=' + $g2 + ' inter=' + $i2 + '; w3 total=' + $t3 + ' gap=' + $g3 + ' inter=' + $i3 + '; clear1=' + [bool]($outWaves -match '\[zc\] wave_clear wave=1 ') + ' clear2=' + [bool]($outWaves -match '\[zc\] wave_clear wave=2 ')
} else {
  $waveDetail = 'wave_start wave=1/2/3 logs not all found'
}
Check-Sub 'waves-1-3' 'wave 1 clear -> wave 2 clear -> wave 3 start; count up, gap/inter down, no softlock' $okWave $waveDetail $reproWaves 0

# =====================================================================
# 6) Boss wave (wave 5, default difficulty normal)
# =====================================================================
Write-Step '6) Boss wave 5: boss_spawn -> summon/enrage -> boss_down (bot+god, 2600 frames)'
Start-Check
ResetEnv
$env:MAQUE_ZC_BOT = '1'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_START_WAVE = '5'
$env:MAQUE_ZC_LOADOUT = 'all'
$env:MAQUE_ZC_PREFER = 'mg'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$outBoss = Run-Player @('--frames', "$FramesBoss", (Scene 'game.scn'))
ResetEnv
$bossSec = $script:lastWall
$bossSpawn = ($outBoss -match '\[zc\] boss_spawn wave=5 ')
$bossEnrage = ($outBoss -match '\[zc\] boss_enrage wave=5')
$bossSummon = ($outBoss -match '\[zc\] boss_summon wave=5')
$bossDown = ($outBoss -match '\[zc\] boss_down wave=5 ')
$summonN = ([regex]::Matches($outBoss, '\[zc\] boss_summon wave=5')).Count
$okBoss = ($bossSpawn -and ($bossEnrage -or $bossSummon) -and $bossDown -and ($outBoss -match '\[zc\] wave_start wave=5 total=68 boss=1'))
Check-Sub 'boss-wave5' ('boss wave 5: spawn -> summon/enrage -> down (within ' + $FramesBoss + ' frames)') $okBoss ('spawn=' + $bossSpawn + ' enrage=' + $bossEnrage + ' summon=' + $bossSummon + ' (x' + $summonN + ') down=' + $bossDown + '; wall=' + $bossSec + 's') ('MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_START_WAVE=5 MAQUE_ZC_LOADOUT=all MAQUE_ZC_PREFER=mg MAQUE_ZC_SKIP_INTRO=1 maque_player --frames ' + $FramesBoss + ' games/zombie-crisis/game.scn') $bossSec

# =====================================================================
# 7) Determinism: two identical bot+god runs -> same hash@480
# =====================================================================
Write-Step '7) Determinism: two identical bot+god runs, hash@480'
Start-Check
ResetEnv
$env:MAQUE_ZC_BOT = '1'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_DEBUG = '1'
$env:MAQUE_ZC_DIFFICULTY = '0'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$outDet1 = Run-Player @('--frames', '490', (Scene 'game.scn'))
$detSec = $script:lastWall
$outDet2 = Run-Player @('--frames', '490', (Scene 'game.scn'))
ResetEnv
$d1 = Get-StatusMap $outDet1; $d2 = Get-StatusMap $outDet2
$h1 = 'none'; $h2 = 'none'; $detExtra = ''
if ($d1.ContainsKey(480)) { $h1 = $d1[480]['hash'] }
if ($d2.ContainsKey(480)) { $h2 = $d2[480]['hash'] }
if ($d1.ContainsKey(480) -and $d1[480].ContainsKey('score')) { $detExtra = '; score=' + $d1[480]['score'] + ' kills=' + $d1[480]['kills'] + ' enemies=' + $d1[480]['enemies'] }
$okDet = ($h1 -ne 'none' -and $h1 -eq $h2)
Check-Sub 'determinism' 'same env x2 bot+god 480 frames -> identical state hash@480' $okDet ('hash@480 run1=' + $h1 + ' run2=' + $h2 + $detExtra) 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_DEBUG=1 MAQUE_ZC_DIFFICULTY=0 MAQUE_ZC_SKIP_INTRO=1 maque_player --frames 490 games/zombie-crisis/game.scn (twice)' $detSec

# =====================================================================
# 8) Gameover -> restart -> menu / Esc -> menu / pause -> R
# =====================================================================
Write-Step '8) Gameover flow: R restart -> pause -> B menu; Esc menu; pause -> R restart'
Start-Check
ResetEnv
$env:MAQUE_ZC_START_WAVE = '3'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$env:MAQUE_ZC_DEBUG = '1'
$outGoProbe = Run-Player @('--frames', '2000', (Scene 'game.scn'))
$goProbeSec = $script:lastWall
$goLine = [regex]::Match($outGoProbe, '\[zc\] gameover wave=3 score=(\d+) kills=(\d+) time=([\d.]+) best=(\d+) bestWave=(\d+) newBest=(\d)')
$lastStatusFrame = -1
foreach ($ln in ($outGoProbe -split "\r?\n")) {
  if ($ln -match '\[zc\] status frame=(\d+) ') { $lastStatusFrame = [int]$Matches[1] }
  if ($ln -match '\[zc\] gameover ') { break }
}
$okProbe = ($goLine.Success -and $lastStatusFrame -ge 0)
Check-Sub 'gameover-probe' 'idle from wave 3 -> gameover (no bot/god) + debug frame timing' $okProbe ('gameover wave=3 score=' + $(if ($goLine.Success) { $goLine.Groups[1].Value } else { '?' }) + ' bestWave=' + $(if ($goLine.Success) { $goLine.Groups[5].Value } else { '?' }) + ' lastStatusFrame=' + $lastStatusFrame) 'MAQUE_ZC_START_WAVE=3 MAQUE_ZC_SKIP_INTRO=1 MAQUE_ZC_DEBUG=1 maque_player --frames 2000 games/zombie-crisis/game.scn' $goProbeSec
$reproGo = 'MAQUE_ZC_START_WAVE=3 MAQUE_ZC_SKIP_INTRO=1 MAQUE_ZC_DEBUG=1 MAQUE_SIM=<temp sim> maque_player --frames <N+560> games/zombie-crisis/game.scn'
if ($lastStatusFrame -ge 0) {
  $n = $lastStatusFrame
  # 8a) gameover -> R restart -> P pause -> B menu
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_START_WAVE = '3'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $env:MAQUE_ZC_DEBUG = '1'
  $simRestart = New-SimFile 'qa_go_restart' @(
    @{ frame = ($n + 125); type = 'key_down'; key = 82 },
    @{ frame = ($n + 300); type = 'key_down'; key = 80 },
    @{ frame = ($n + 360); type = 'key_down'; key = 66 }
  )
  $env:MAQUE_SIM = $simRestart
  $outGoRestart = Run-Player @('--frames', "$($n + 560)", (Scene 'game.scn'))
  Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
  ResetEnv
  $ready2 = ([regex]::Matches($outGoRestart, '\[zc\] ready difficulty=normal wave=3 ')).Count
  $okR = (($outGoRestart -match '\[zc\] gameover wave=3 ') -and ($outGoRestart -match '\[zc\] restart difficulty=normal') -and $ready2 -eq 2 -and ($outGoRestart -match '\[zc\] pause wave=3') -and ($outGoRestart -match '\[zc\] menu[\s\S]*\[zc-menu\] ready'))
  Check-Sub 'gameover-restart-menu' 'gameover -> R restart (new [zc] ready) -> P pause -> B menu ([zc-menu] ready)' $okR ('gameover=' + [bool]($outGoRestart -match '\[zc\] gameover wave=3 ') + ' restart=' + [bool]($outGoRestart -match '\[zc\] restart difficulty=normal') + ' readyCount=' + $ready2 + ' pause=' + [bool]($outGoRestart -match '\[zc\] pause wave=3') + ' menuReady=' + [bool]($outGoRestart -match '\[zc\] menu[\s\S]*\[zc-menu\] ready') + ' (R@' + ($n + 125) + ', P@' + ($n + 300) + ', B@' + ($n + 360) + ')') ($reproGo + ' ; R@' + ($n + 125) + ' P@' + ($n + 300) + ' B@' + ($n + 360)) $script:lastWall

  # 8b) gameover -> Esc -> menu
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_START_WAVE = '3'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $env:MAQUE_ZC_DEBUG = '1'
  $simEsc = New-SimFile 'qa_go_esc' @(@{ frame = ($n + 125); type = 'key_down'; key = 1 })
  $env:MAQUE_SIM = $simEsc
  $outGoEsc = Run-Player @('--frames', "$($n + 300)", (Scene 'game.scn'))
  Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
  ResetEnv
  $okEsc = (($outGoEsc -match '\[zc\] gameover wave=3 ') -and ($outGoEsc -match '\[zc\] menu[\s\S]*\[zc-menu\] ready'))
  Check-Sub 'gameover-esc-menu' 'gameover -> Esc -> menu.scn loaded ([zc] menu -> [zc-menu] ready)' $okEsc ('gameover=' + [bool]($outGoEsc -match '\[zc\] gameover wave=3 ') + ' menu=' + [bool]($outGoEsc -match '\[zc\] menu') + ' menuReady=' + [bool]($outGoEsc -match '\[zc-menu\] ready') + ' (Esc@' + ($n + 125) + ')') ($reproGo + ' ; Esc@' + ($n + 125)) $script:lastWall
} else {
  Check-Sub 'gameover-restart-menu' 'gameover -> R restart -> pause -> B menu' $false 'probe did not yield a last status frame' $reproGo 0
  Check-Sub 'gameover-esc-menu' 'gameover -> Esc -> menu' $false 'probe did not yield a last status frame' $reproGo 0
}

# 8c) pause -> Esc resume -> pause -> R restart (sims/qa_pause_restart.json)
Start-Check
ResetEnv
$env:MAQUE_ZC_LOADOUT = 'shotgun,mg,rocket'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_SIM = Sim 'qa_pause_restart.json'
$outPauseRestart = Run-Player @('--frames', '240', (Scene 'game.scn'))
Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
ResetEnv
$pauseN = ([regex]::Matches($outPauseRestart, '\[zc\] pause wave=1')).Count
$resumeN = ([regex]::Matches($outPauseRestart, '\[zc\] resume wave=1')).Count
$readyPR = ([regex]::Matches($outPauseRestart, '\[zc\] ready difficulty=normal wave=1 ')).Count
$okPR = ($pauseN -ge 2 -and $resumeN -ge 1 -and $readyPR -eq 2 -and ($outPauseRestart -match '\[zc\] restart difficulty=normal'))
Check-Sub 'pause-restart' 'P pause -> Esc resume -> P pause -> R restart (2x ready)' $okPR ('pause=' + $pauseN + ' resume=' + $resumeN + ' restart=' + [bool]($outPauseRestart -match '\[zc\] restart difficulty=normal') + ' ready=' + $readyPR) 'MAQUE_ZC_LOADOUT=shotgun,mg,rocket MAQUE_ZC_GOD=1 MAQUE_SIM=games/zombie-crisis/sims/qa_pause_restart.json maque_player --frames 240 games/zombie-crisis/game.scn' $script:lastWall

# =====================================================================
# 9) Storage (real file:// temp dir, cross-process)
# =====================================================================
Write-Step '9) Storage persistence (file:// temp store, cross-process)'
# 9a) idle gameover writes bestWave=3; menu reads it back
Start-Check
ResetEnv
$env:MAQUE_STORAGE = $StoreSpec
$env:MAQUE_ZC_START_WAVE = '3'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$env:MAQUE_ZC_DEBUG = '1'
$outStore1 = Run-Player @('--frames', '2000', (Scene 'game.scn'))
$store1Sec = $script:lastWall
$g1m = [regex]::Match($outStore1, '\[zc\] gameover wave=3 score=(\d+) kills=(\d+) time=([\d.]+) best=(\d+) bestWave=(\d+) newBest=(\d)')
$env:MAQUE_STORAGE = $StoreSpec
Remove-Item Env:MAQUE_ZC_START_WAVE, Env:MAQUE_ZC_SKIP_INTRO, Env:MAQUE_ZC_DEBUG -ErrorAction SilentlyContinue
$outStoreMenu1 = Run-Player @('--frames', '90', (Scene 'menu.scn'))
ResetEnv
$menu1Ok = ($outStoreMenu1 -match '\[zc-menu\] ready difficulty=1 best=0 wave=3')
$bwFile = Get-ChildItem -LiteralPath $StoreDir -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'zc.bestWave' } | Select-Object -First 1
$bwVal = if ($bwFile) { (Get-Content -LiteralPath $bwFile.FullName -Raw).Trim() } else { '<missing>' }
$okS1 = ($g1m.Success -and $g1m.Groups[5].Value -eq '3' -and $menu1Ok -and $bwVal -eq '3')
Check-Sub 'storage-bestwave' 'gameover writes bestWave=3 to file storage; menu ready shows wave=3' $okS1 ('gameover bestWave=' + $(if ($g1m.Success) { $g1m.Groups[5].Value } else { '?' }) + ' newBest=' + $(if ($g1m.Success) { $g1m.Groups[6].Value } else { '?' }) + '; menuReady=' + $menu1Ok + '; file zc.bestWave=' + $bwVal) ('MAQUE_STORAGE=' + $StoreSpec + ' MAQUE_ZC_START_WAVE=3 MAQUE_ZC_SKIP_INTRO=1 maque_player --frames 2000 games/zombie-crisis/game.scn ; then menu.scn --frames 90') $store1Sec

# 9b) bot death at nightmare wave 12: score>0 saved, menu shows best + wave
Start-Check
ResetEnv
$env:MAQUE_STORAGE = $StoreSpec
$env:MAQUE_ZC_BOT = '1'
$env:MAQUE_ZC_START_WAVE = '12'
$env:MAQUE_ZC_DIFFICULTY = '3'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$outStore2 = Run-Player @('--frames', "$FramesDeathBot", (Scene 'game.scn'))
$store2Sec = $script:lastWall
$g2m = [regex]::Match($outStore2, '\[zc\] gameover wave=(\d+) score=(\d+) kills=(\d+) time=([\d.]+) best=(\d+) bestWave=(\d+) newBest=(\d)')
$savedBest = -1; $savedWave = -1; $g2detail = 'no gameover within ' + $FramesDeathBot + ' frames'
if ($g2m.Success) {
  $savedBest = [int]$g2m.Groups[5].Value; $savedWave = [int]$g2m.Groups[6].Value
  $g2detail = 'gameover wave=' + $g2m.Groups[1].Value + ' score=' + $g2m.Groups[2].Value + ' kills=' + $g2m.Groups[3].Value + ' time=' + $g2m.Groups[4].Value + ' best=' + $savedBest + ' bestWave=' + $savedWave + ' newBest=' + $g2m.Groups[7].Value
}
Remove-Item Env:MAQUE_ZC_BOT, Env:MAQUE_ZC_START_WAVE, Env:MAQUE_ZC_DIFFICULTY, Env:MAQUE_ZC_SKIP_INTRO -ErrorAction SilentlyContinue
$env:MAQUE_STORAGE = $StoreSpec
$outStoreMenu2 = Run-Player @('--frames', '90', (Scene 'menu.scn'))
ResetEnv
$menu2Ok = $false; $menu2Line = ''
$m2 = [regex]::Match($outStoreMenu2, '\[zc-menu\] ready difficulty=1 best=(\d+) wave=(\d+)')
if ($m2.Success) {
  $menu2Line = 'best=' + $m2.Groups[1].Value + ' wave=' + $m2.Groups[2].Value
  $menu2Ok = ($savedBest -ge 0 -and [int]$m2.Groups[1].Value -eq $savedBest -and [int]$m2.Groups[2].Value -eq $savedWave)
}
$bsFile = Get-ChildItem -LiteralPath $StoreDir -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'zc.bestScore' } | Select-Object -First 1
$bsVal = if ($bsFile) { (Get-Content -LiteralPath $bsFile.FullName -Raw).Trim() } else { '<missing>' }
$okS2 = ($g2m.Success -and $savedBest -gt 0 -and $savedWave -eq 12 -and $g2m.Groups[7].Value -eq '1' -and $menu2Ok -and $bsVal -eq [string]$savedBest)
Check-Sub 'storage-bestscore' 'bot death (nightmare wave 12) writes bestScore>0; menu shows same best + wave; file matches' $okS2 ($g2detail + '; menuReady ' + $menu2Line + '; file zc.bestScore=' + $bsVal) 'MAQUE_STORAGE=file://<tmp> MAQUE_ZC_BOT=1 MAQUE_ZC_START_WAVE=12 MAQUE_ZC_DIFFICULTY=3 MAQUE_ZC_SKIP_INTRO=1 maque_player --frames 1600 games/zombie-crisis/game.scn ; then menu.scn --frames 90' $store2Sec

# =====================================================================
# 10) Performance (MAQUE_TRACE_STATS, bot+god nightmare, loadout all, prefer mg)
# =====================================================================
Write-Step '10) Performance: MAQUE_TRACE_STATS=1, bot+god nightmare 420..540 frames'
Start-Check
ResetEnv
$env:MAQUE_ZC_BOT = '1'
$env:MAQUE_ZC_GOD = '1'
$env:MAQUE_ZC_DIFFICULTY = '3'
$env:MAQUE_ZC_LOADOUT = 'all'
$env:MAQUE_ZC_PREFER = 'mg'
$env:MAQUE_ZC_SKIP_INTRO = '1'
$env:MAQUE_TRACE_STATS = '1'
$outPerf = Run-Player @('--frames', "$FramesPerf", (Scene 'game.scn'))
ResetEnv
$perfSec = $script:lastWall
$sumTotal = 0.0; $sumLogic = 0.0; $sumRender = 0.0; $sumPresent = 0.0; $sumDraws = 0.0; $sumUi = 0.0; $sum3d = 0.0; $sumTris = 0.0; $nS = 0
foreach ($ln in ($outPerf -split "\r?\n")) {
  if ($ln -notmatch '\[stats\] ') { continue }
  $kv = @{}
  foreach ($m in [regex]::Matches($ln, '([a-z_0-9]+)=([-0-9.]+)')) { $kv[$m.Groups[1].Value] = $m.Groups[2].Value }
  if (-not $kv.ContainsKey('frame') -or -not $kv.ContainsKey('total')) { continue }
  $f = [int]$kv['frame']
  if ($f -lt 120 -or $f -gt $FramesPerf) { continue }
  $sumTotal += [double]$kv['total']
  if ($kv.ContainsKey('logic')) { $sumLogic += [double]$kv['logic'] }
  if ($kv.ContainsKey('render')) { $sumRender += [double]$kv['render'] }
  if ($kv.ContainsKey('present')) { $sumPresent += [double]$kv['present'] }
  if ($kv.ContainsKey('draws')) { $sumDraws += [double]$kv['draws'] }
  if ($kv.ContainsKey('ui_draws')) { $sumUi += [double]$kv['ui_draws'] }
  if ($kv.ContainsKey('3d_draws')) { $sum3d += [double]$kv['3d_draws'] }
  if ($kv.ContainsKey('tris')) { $sumTris += [double]$kv['tris'] }
  $nS++
}
$avgTotal = 0.0; $avgLogic = 0.0; $avgRender = 0.0; $avgPresent = 0.0; $avgDraws = 0.0; $avgUi = 0.0; $avg3d = 0.0; $avgTris = 0.0
if ($nS -gt 0) {
  $avgTotal = [math]::Round($sumTotal / $nS, 2); $avgLogic = [math]::Round($sumLogic / $nS, 2)
  $avgRender = [math]::Round($sumRender / $nS, 2); $avgPresent = [math]::Round($sumPresent / $nS, 2)
  $avgDraws = [math]::Round($sumDraws / $nS, 1); $avgUi = [math]::Round($sumUi / $nS, 1)
  $avg3d = [math]::Round($sum3d / $nS, 1); $avgTris = [math]::Round($sumTris / $nS, 0)
}
$fpsAvg = 0.0
if ($avgTotal -gt 0) { $fpsAvg = [math]::Round(1000.0 / $avgTotal, 1) }
$script:perf = @{ samples = $nS; total = $avgTotal; logic = $avgLogic; render = $avgRender; present = $avgPresent; draws = $avgDraws; ui = $avgUi; d3 = $avg3d; tris = $avgTris; fps = $fpsAvg; wall = $perfSec; frames = $FramesPerf }
$okPerf = ($nS -gt 0 -and $avgTotal -gt 0 -and $avgTotal -le 18.0)
Check-Sub 'perf-budget' ('perf: avg total=' + $avgTotal + 'ms (budget <=18ms), logic=' + $avgLogic + 'ms') $okPerf ('samples=' + $nS + ' avg total=' + $avgTotal + 'ms logic=' + $avgLogic + 'ms render=' + $avgRender + 'ms present=' + $avgPresent + 'ms draws=' + $avgDraws + ' ui=' + $avgUi + ' 3d=' + $avg3d + ' tris=' + $avgTris + ' impliedFps=' + $fpsAvg + '; wall=' + $perfSec + 's for ' + $FramesPerf + ' frames') 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_DIFFICULTY=3 MAQUE_ZC_LOADOUT=all MAQUE_ZC_PREFER=mg MAQUE_ZC_SKIP_INTRO=1 MAQUE_TRACE_STATS=1 maque_player --frames 540 games/zombie-crisis/game.scn' $perfSec

# =====================================================================
# 11) Screenshots + contact sheet
# =====================================================================
if (-not $SkipShots) {
  Write-Step '11) Screenshots (1280x720) + contact sheet'
  $reproShotMenu = 'MAQUE_STORAGE=file://<tmp> MAQUE_ZC_DIFFICULTY=3 maque_player --shot shots/menu.png --shot-frame 70 games/zombie-crisis/menu.scn'
  # menu.png (nightmare, real file storage seeded by 9b -> best score + wave shown)
  Start-Check
  ResetEnv
  $env:MAQUE_STORAGE = $StoreSpec
  $env:MAQUE_ZC_DIFFICULTY = '3'
  $menuPng = Join-Path $ShotDir 'menu.png'
  Remove-Item -LiteralPath $menuPng -ErrorAction SilentlyContinue
  $outShotMenu = Run-Player @('--shot', $menuPng, '--shot-frame', "$FrameMenu", (Scene 'menu.scn'))
  ResetEnv
  Check-Shot 'shot-menu' 'shot menu.png (nightmare, real file storage with best score)' $outShotMenu $menuPng 30000 @('\[zc-menu\] ready difficulty=3 best=\d+ wave=\d+') $reproShotMenu 'menu ready difficulty=3'

  # menu_manual.png
  Start-Check
  ResetEnv
  $env:MAQUE_STORAGE = $StoreSpec
  $env:MAQUE_ZC_DIFFICULTY = '3'
  $env:MAQUE_ZC_MANUAL = '1'
  $manualPng = Join-Path $ShotDir 'menu_manual.png'
  Remove-Item -LiteralPath $manualPng -ErrorAction SilentlyContinue
  $outShotManual = Run-Player @('--shot', $manualPng, '--shot-frame', "$FrameManual", (Scene 'menu.scn'))
  ResetEnv
  Check-Shot 'shot-menu-manual' 'shot menu_manual.png (MAQUE_ZC_MANUAL=1)' $outShotManual $manualPng 30000 @('\[zc-menu\] ready ', '\[zc-menu\] manual open') 'MAQUE_ZC_MANUAL=1 MAQUE_ZC_DIFFICULTY=3 maque_player --shot shots/menu_manual.png --shot-frame 60 games/zombie-crisis/menu.scn' 'manual open'

  # combat.png (nightmare bot + buffs + mg/shotgun loadout)
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_BOT = '1'
  $env:MAQUE_ZC_GOD = '1'
  $env:MAQUE_ZC_DIFFICULTY = '3'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $env:MAQUE_ZC_LOADOUT = 'shotgun,mg,rocket'
  $env:MAQUE_ZC_PREFER = 'mg'
  $env:MAQUE_ZC_BUFFS = 'damage,rapid,shield'
  $combatPng = Join-Path $ShotDir 'combat.png'
  Remove-Item -LiteralPath $combatPng -ErrorAction SilentlyContinue
  $outShotCombat = Run-Player @('--shot', $combatPng, '--shot-frame', "$FrameCombat", (Scene 'game.scn'))
  ResetEnv
  Check-Shot 'shot-combat' 'shot combat.png (nightmare bot, damage/rapid/shield buffs, mg+shotgun)' $outShotCombat $combatPng 30000 @('\[zc\] ready difficulty=nightmare', '\[zc\] wave_start wave=1 total=82') 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_DIFFICULTY=3 MAQUE_ZC_SKIP_INTRO=1 MAQUE_ZC_LOADOUT=shotgun,mg,rocket MAQUE_ZC_PREFER=mg MAQUE_ZC_BUFFS=damage,rapid,shield maque_player --shot shots/combat.png --shot-frame 380 games/zombie-crisis/game.scn' ('weapon_drop=' + [bool]($outShotCombat -match '\[zc\] weapon_drop') + '; pickup=' + [bool]($outShotCombat -match '\[zc\] pickup weapon='))

  # rocket_wall.png (bot wall demo)
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_LOADOUT = 'rocket'
  $env:MAQUE_ZC_PREFER = 'rocket'
  $env:MAQUE_ZC_BOT_WALL = '1'
  $env:MAQUE_ZC_GOD = '1'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $env:MAQUE_ZC_BOT = '1'
  $rocketPng = Join-Path $ShotDir 'rocket_wall.png'
  Remove-Item -LiteralPath $rocketPng -ErrorAction SilentlyContinue
  $outShotRocket = Run-Player @('--shot', $rocketPng, '--shot-frame', "$FrameRocket", (Scene 'game.scn'))
  ResetEnv
  Check-Shot 'shot-rocket-wall' 'shot rocket_wall.png (bot rocket demo, wall_destroyed logged)' $outShotRocket $rocketPng 30000 @('\[zc\] wall_destroyed id=', '\[zc\] ready difficulty=normal') 'MAQUE_ZC_LOADOUT=rocket MAQUE_ZC_PREFER=rocket MAQUE_ZC_BOT_WALL=1 MAQUE_ZC_GOD=1 MAQUE_ZC_SKIP_INTRO=1 MAQUE_ZC_BOT=1 maque_player --shot shots/rocket_wall.png --shot-frame 250 games/zombie-crisis/game.scn'

  # boss.png
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_BOT = '1'
  $env:MAQUE_ZC_GOD = '1'
  $env:MAQUE_ZC_START_WAVE = '5'
  $env:MAQUE_ZC_LOADOUT = 'all'
  $env:MAQUE_ZC_PREFER = 'mg'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $bossPng = Join-Path $ShotDir 'boss.png'
  Remove-Item -LiteralPath $bossPng -ErrorAction SilentlyContinue
  $outShotBoss = Run-Player @('--shot', $bossPng, '--shot-frame', "$FrameBoss", (Scene 'game.scn'))
  ResetEnv
  Check-Shot 'shot-boss' 'shot boss.png (wave 5 boss fight, boss_spawn logged)' $outShotBoss $bossPng 30000 @('\[zc\] boss_spawn wave=5 ') 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_START_WAVE=5 MAQUE_ZC_LOADOUT=all MAQUE_ZC_PREFER=mg MAQUE_ZC_SKIP_INTRO=1 maque_player --shot shots/boss.png --shot-frame 900 games/zombie-crisis/game.scn' ('boss_spawn=' + [bool]($outShotBoss -match '\[zc\] boss_spawn wave=5 ') + ' enrage=' + [bool]($outShotBoss -match '\[zc\] boss_enrage wave=5') + ' summon=' + [bool]($outShotBoss -match '\[zc\] boss_summon wave=5'))

  # verify_boss.png (second boss frame)
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_BOT = '1'
  $env:MAQUE_ZC_GOD = '1'
  $env:MAQUE_ZC_START_WAVE = '5'
  $env:MAQUE_ZC_LOADOUT = 'all'
  $env:MAQUE_ZC_PREFER = 'mg'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $vBossPng = Join-Path $ShotDir 'verify_boss.png'
  Remove-Item -LiteralPath $vBossPng -ErrorAction SilentlyContinue
  $outShotVBoss = Run-Player @('--shot', $vBossPng, '--shot-frame', "$FrameVerifyBoss", (Scene 'game.scn'))
  ResetEnv
  Check-Shot 'shot-verify-boss' 'shot verify_boss.png (wave 5 boss fight, later frame)' $outShotVBoss $vBossPng 30000 @('\[zc\] boss_spawn wave=5 ') 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_START_WAVE=5 MAQUE_ZC_LOADOUT=all MAQUE_ZC_PREFER=mg MAQUE_ZC_SKIP_INTRO=1 maque_player --shot shots/verify_boss.png --shot-frame 2000 games/zombie-crisis/game.scn' ('boss_spawn=' + [bool]($outShotVBoss -match '\[zc\] boss_spawn wave=5 ') + ' enrage=' + [bool]($outShotVBoss -match '\[zc\] boss_enrage wave=5') + ' summon=' + [bool]($outShotVBoss -match '\[zc\] boss_summon wave=5'))

  # pause.png
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_BOT = '1'
  $env:MAQUE_ZC_GOD = '1'
  $env:MAQUE_ZC_DIFFICULTY = '3'
  $env:MAQUE_ZC_START_WAVE = '2'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $env:MAQUE_ZC_LOADOUT = 'all'
  $env:MAQUE_ZC_PREFER = 'mg'
  $env:MAQUE_ZC_BUFFS = 'damage,rapid,shield'
  $env:MAQUE_SIM = Sim 'qa_pause_show.json'
  $pausePng = Join-Path $ShotDir 'pause.png'
  Remove-Item -LiteralPath $pausePng -ErrorAction SilentlyContinue
  $outShotPause = Run-Player @('--shot', $pausePng, '--shot-frame', "$FramePause", (Scene 'game.scn'))
  Remove-Item Env:MAQUE_SIM -ErrorAction SilentlyContinue
  ResetEnv
  Check-Shot 'shot-pause' 'shot pause.png (P at frame 240, pause overlay; pause wave=2 logged)' $outShotPause $pausePng 30000 @('\[zc\] pause wave=2 ') 'MAQUE_ZC_BOT=1 MAQUE_ZC_GOD=1 MAQUE_ZC_DIFFICULTY=3 MAQUE_ZC_START_WAVE=2 MAQUE_ZC_SKIP_INTRO=1 MAQUE_ZC_LOADOUT=all MAQUE_ZC_PREFER=mg MAQUE_ZC_BUFFS=damage,rapid,shield MAQUE_SIM=games/zombie-crisis/sims/qa_pause_show.json maque_player --shot shots/pause.png --shot-frame 262 games/zombie-crisis/game.scn' 'pause logged'

  # verify_gameover.png + gameover.png (same settled gameover frame)
  $goShotFrame = 1480
  if ($lastStatusFrame -ge 0) { $goShotFrame = $lastStatusFrame + 480 }
  Start-Check
  ResetEnv
  $env:MAQUE_ZC_START_WAVE = '3'
  $env:MAQUE_ZC_SKIP_INTRO = '1'
  $vGoPng = Join-Path $ShotDir 'verify_gameover.png'
  Remove-Item -LiteralPath $vGoPng -ErrorAction SilentlyContinue
  $outShotGo = Run-Player @('--shot', $vGoPng, '--shot-frame', "$goShotFrame", (Scene 'game.scn'))
  ResetEnv
  $goPng = Join-Path $ShotDir 'gameover.png'
  if (Test-Path -LiteralPath $vGoPng) { Copy-Item -LiteralPath $vGoPng -Destination $goPng -Force }
  if (Test-Path -LiteralPath $goPng) {
    [void]$script:shotRows.Add([pscustomobject]@{ Path = 'gameover.png'; Bytes = (Get-Item -LiteralPath $goPng).Length; Note = 'copy of verify_gameover.png (same settled gameover frame)' })
  }
  Check-Shot 'shot-gameover' ('shots verify_gameover.png + gameover.png (idle wave 3 -> gameover, frame ' + $goShotFrame + ')') $outShotGo $vGoPng 30000 @('\[zc\] gameover wave=3 ') 'MAQUE_ZC_START_WAVE=3 MAQUE_ZC_SKIP_INTRO=1 maque_player --shot shots/verify_gameover.png --shot-frame <lastStatus+170> games/zombie-crisis/game.scn' 'gameover logged'
  if (-not (Test-Path -LiteralPath $goPng)) { [void]$script:issues.Add([pscustomobject]@{ Name = 'gameover.png copy'; Detail = 'gameover.png missing'; Repro = 'see shot-gameover' }) }
} else {
  [void]$script:notes.Add('Screenshots skipped by -SkipShots (not a full acceptance run).')
}

# 11b) contact sheet (3x3) via Pillow
if (-not $SkipShots) {
  Write-Step '12) Contact sheet (3x3, Pillow)'
  Start-Check
  $sheetPng = Join-Path $ShotDir 'contact_sheet.png'
  Remove-Item -LiteralPath $sheetPng -ErrorAction SilentlyContinue
  $pyCode = @'
import sys, os
from PIL import Image, ImageDraw, ImageFont
shot_dir, out_path, font_path = sys.argv[1], sys.argv[2], sys.argv[3]
items = [
    ("menu.png", "MENU - NIGHTMARE + BEST"),
    ("menu_manual.png", "FIELD MANUAL"),
    ("combat.png", "COMBAT - NIGHTMARE + BUFFS"),
    ("rocket_wall.png", "ROCKET - THIN WALL BREAK"),
    ("boss.png", "BOSS - CRIMSON KING"),
    ("verify_boss.png", "BOSS FIGHT - VERIFY"),
    ("pause.png", "PAUSE OVERLAY"),
    ("gameover.png", "GAME OVER - WAVE 3"),
    ("verify_gameover.png", "GAMEOVER FLOW - VERIFY"),
]
CW, CH, CAP, GAP, PAD = 640, 360, 34, 22, 26
COLS, ROWS = 3, 3
W = COLS * CW + (COLS - 1) * GAP + 2 * PAD
H = ROWS * (CH + CAP) + (ROWS - 1) * GAP + 2 * PAD
bg = (13, 17, 19)
sheet = Image.new("RGB", (W, H), bg)
dr = ImageDraw.Draw(sheet)
try:
    f_big = ImageFont.truetype(font_path, 21)
except Exception:
    f_big = ImageFont.load_default()
for i, (name, title) in enumerate(items):
    cx = PAD + (i % COLS) * (CW + GAP)
    cy = PAD + (i // COLS) * (CH + CAP + GAP)
    dr.rectangle([cx - 2, cy - 2, cx + CW + 2, cy + CH + CAP + 2], fill=(24, 30, 33))
    p = os.path.join(shot_dir, name)
    ok = False
    if os.path.exists(p):
        try:
            im = Image.open(p).convert("RGB")
            im = im.resize((CW, CH), Image.LANCZOS)
            sheet.paste(im, (cx, cy))
            ok = True
        except Exception as e:
            dr.text((cx + 14, cy + 130), "load error: " + str(e)[:60], fill=(240, 120, 110), font=f_big)
    if not ok:
        dr.rectangle([cx, cy, cx + CW, cy + CH], fill=(34, 20, 20))
        dr.text((cx + 14, cy + 150), "MISSING: " + name, fill=(240, 120, 110), font=f_big)
    dr.rectangle([cx, cy + CH, cx + CW, cy + CH + CAP], fill=(20, 26, 29))
    dr.rectangle([cx, cy + CH, cx + 5, cy + CH + CAP], fill=(255, 190, 90))
    dr.text((cx + 16, cy + CH + 6), title, fill=(238, 230, 214), font=f_big)
sheet.save(out_path, "PNG")
print("contact_sheet %dx%d with %d items" % (W, H, len(items)))
'@
  $pyOut = $pyCode | python - $ShotDir $sheetPng $FontPath 2>&1 | Out-String
  $sheetOk = (Test-Path -LiteralPath $sheetPng) -and ((Get-Item -LiteralPath $sheetPng).Length -gt 100000) -and ($pyOut -match 'contact_sheet \d+x\d+')
  $sheetLen = 0
  if (Test-Path -LiteralPath $sheetPng) { $sheetLen = (Get-Item -LiteralPath $sheetPng).Length }
  if ($sheetOk) { [void]$script:shotRows.Add([pscustomobject]@{ Path = 'contact_sheet.png'; Bytes = $sheetLen; Note = '3x3 contact sheet' }) }
  Check-Sub 'contact-sheet' 'contact_sheet.png (3x3: menu/manual/combat/rocket/boss x2/pause/gameover x2)' $sheetOk ('bytes=' + $sheetLen + '; ' + $pyOut.Trim()) 'python (Pillow) over shots/*.png; run verify.ps1' $script:lastWall
}

# =====================================================================
# 12) Write report
# =====================================================================
$total = $script:passes + $script:fails
$md = New-Object System.Collections.ArrayList
[void]$md.Add('# Zombie Crisis - Acceptance Report (generated by verify.ps1)')
[void]$md.Add('')
[void]$md.Add('- Generated: ' + $stamp)
[void]$md.Add('- Command: `powershell -NoProfile -ExecutionPolicy Bypass -File games\zombie-crisis\verify.ps1`')
[void]$md.Add('- Result: **' + $(if ($script:fails -eq 0) { 'PASS' } else { 'FAIL' }) + '** - ' + $script:passes + ' / ' + $total + ' checks passed, ' + $script:fails + ' failed')
[void]$md.Add('')
[void]$md.Add('## Environment')
[void]$md.Add('')
[void]$md.Add('- Host: ' + $env:COMPUTERNAME + ' / ' + [System.Environment]::OSVersion.VersionString)
[void]$md.Add('- Player: `build/samples/player/Release/maque_player.exe` (' + $playerInfo.Length + ' bytes, mtime ' + $playerInfo.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss') + ')')
[void]$md.Add('- Node: ' + $nodeVer + '; ' + $pyVer)
[void]$md.Add('- Window: 1280x720; `MAQUE_PACE=0`; `MAQUE_AUDIO=null`; `MAQUE_STORAGE=mem://` (storage checks and menu screenshot use a temporary `file://` store, removed after the run)')
[void]$md.Add('- World config: tile=' + $tileW + 'x' + $tileH + ', repeat=' + $repX + 'x' + $repY + ', worldWidth=' + $worldW + ', worldHeight=' + $worldH + ', startTile=(' + $startTx + ',' + $startTy + ') - read dynamically from `config/world.json`; `scripts/gen/world.js` is verified equal by unit test')
if ($mapLine) { [void]$md.Add('- Runtime map log: `[zc] map ' + $mapLine + '`') }
[void]$md.Add('- Unit tests: `node --test games/zombie-crisis/tests/*.test.mjs` -> ' + $script:unit.tests + ' tests, ' + $script:unit.pass + ' passed, ' + $script:unit.fail + ' failed (files: data / combat / flow / world)')
[void]$md.Add('')
[void]$md.Add('## Checks')
[void]$md.Add('')
[void]$md.Add('| # | Check | Result | Detail | Time (s) |')
[void]$md.Add('|---:|---|---|---|---:|')
$idx = 0
foreach ($r in $script:results) {
  $idx++
  $det = ($r.Detail -replace '\|', '/')
  [void]$md.Add('| ' + $idx + ' | ' + $r.Name + ' | ' + $(if ($r.Ok) { 'PASS' } else { '**FAIL**' }) + ' | ' + $det + ' | ' + $r.Sec + ' |')
}
[void]$md.Add('')
[void]$md.Add('## Performance (1280x720, bot+god, nightmare, loadout=all, prefer=mg, SKIP_INTRO=1)')
[void]$md.Add('')
[void]$md.Add('`MAQUE_TRACE_STATS=1`, samples from frames 120..' + $FramesPerf + ' (startup frames excluded). Budget: avg total <= 18 ms (60 fps).')
[void]$md.Add('')
[void]$md.Add('| metric | measured | budget |')
[void]$md.Add('|---|---:|---:|')
[void]$md.Add('| samples | ' + $script:perf.samples + ' | - |')
[void]$md.Add('| avg frame total | ' + $script:perf.total + ' ms | <= 18.0 ms |')
[void]$md.Add('| avg logic (script+sim) | ' + $script:perf.logic + ' ms | - |')
[void]$md.Add('| avg render | ' + $script:perf.render + ' ms | - |')
[void]$md.Add('| avg present | ' + $script:perf.present + ' ms | - |')
[void]$md.Add('| avg draws total | ' + $script:perf.draws + ' | - |')
[void]$md.Add('| avg ui draws | ' + $script:perf.ui + ' | - |')
[void]$md.Add('| avg 3d draws | ' + $script:perf.d3 + ' | <= 200 (sanity) |')
[void]$md.Add('| avg triangles | ' + $script:perf.tris + ' | - |')
[void]$md.Add('| implied avg fps (1000/total) | ' + $script:perf.fps + ' | >= 55.6 (18 ms) |')
[void]$md.Add('| wall time for ' + $script:perf.frames + ' frames | ' + $script:perf.wall + ' s | - |')
[void]$md.Add('')
[void]$md.Add('Conclusion: ' + $(if ($script:perf.total -gt 0 -and $script:perf.total -le 18.0) { 'avg frame total is within the <= 18 ms budget.' } else { 'avg frame total is OVER the <= 18 ms budget or was not measured - report to lead.' }))
[void]$md.Add('')
[void]$md.Add('Note: frames 120..' + $FramesPerf + ' are averaged. The frame-120 sample can contain a one-off warm-up spike (first local flow-field rebuild / resource upload, e.g. 26.6 ms total, 14.2 ms logic on this machine) and is included on purpose; later samples are steady 5.7-8.4 ms total in the reference run.')
[void]$md.Add('')
[void]$md.Add('## Screenshots')
[void]$md.Add('')
[void]$md.Add('| file | bytes | state evidence |')
[void]$md.Add('|---|---:|---|')
foreach ($s in $script:shotRows) {
  [void]$md.Add('| shots/' + $s.Path + ' | ' + $s.Bytes + ' | ' + ($s.Note -replace '\|', '/') + ' |')
}
[void]$md.Add('')
[void]$md.Add('All shots are 1280x720 captures from the current build via `--shot/--shot-frame` (the capture runs also assert the relevant state logs, e.g. `boss_spawn wave=5`, `wall_destroyed`, `pause wave=2`, `gameover wave=3`).')
[void]$md.Add('')
[void]$md.Add('## Known issues (auto-collected failures)')
[void]$md.Add('')
if ($script:issues.Count -eq 0) {
  [void]$md.Add('No failing checks in this run.')
} else {
  foreach ($is in $script:issues) {
    [void]$md.Add('- **' + $is.Name + '** - ' + ($is.Detail -replace '\|', '/'))
    if ($is.Repro) { [void]$md.Add('  - Repro: `' + $is.Repro + '`') }
  }
}
[void]$md.Add('')
[void]$md.Add('## Notes / semantics / not verified')
[void]$md.Add('')
[void]$md.Add('- Pausing uses P/Esc/H during play; in pause, P/Esc/Enter resume, R restarts, B returns to menu, M mutes. From gameover, R/Enter restart and Esc/B return to menu. The verify flow therefore checks: gameover -> R restart -> P pause -> B menu; gameover -> Esc menu; pause -> Esc resume; pause -> R restart. (Esc during play is pause by design, not a direct menu jump.)')
[void]$md.Add('- `[zc] status` movement/dash/pause assertions use the x/y fields when the build logs them; otherwise a hash-equivalence fallback is used (paused run hash == equivalent shorter run; distinct direction hashes) and the check detail says so.')
[void]$md.Add('- Weapon self-test runs synchronously at `on_start` and quits after `[zc] test done`; `--frames 12` is enough.')
[void]$md.Add('- Natural drops + wave progression are one bot+god easy run without LOADOUT, 4000 frames. Reason for 4000 instead of the original 1800-2200: in the 4x4 9600x6400 world enemies spawn 560-1380 px from the player and travel 8-21 s per wave, so wave 1 clears around frame 1400, wave 2 around frame 3300 and wave 3 starts before frame 4000 (measured on the stable 3D build). Asserted: drop + auto-pickup of shotgun/uzi/mg (rocket also observed at 22 kills), wave_start 1 -> wave_clear 1 -> wave_start 2 -> wave_clear 2 -> wave_start 3, counts increasing and gap/intermission shrinking, no stalled enemies.')
[void]$md.Add('- Boss check uses default difficulty (normal) at start wave 5, loadout=all, prefer=mg, bot+god, 2600 frames. On this build `boss_down wave=5`, `wave_clear wave=5` and `wave_start wave=6` all happen within 2600 frames (lead reported boss_down ~frame 1440; our run observed it between captured frame 2000, where the boss bar is still alive, and frame 2600). The check asserts events, not an exact frame.')
[void]$md.Add('- Storage: temporary `file://` store under `.qa_tmp/store`; verifies gameover -> file -> menu in separate processes. Default in-repo `.maque` store is not touched. The directory is removed at the end of the run.')
[void]$md.Add('- Audio is disabled (`MAQUE_AUDIO=null`): audio playback/mixing quality is NOT verified (see reports/audio.md for the audio workstream).')
[void]$md.Add('- NOT verified by automation: real hardware mouse/keyboard, window resize/scaling, Web/WASM build, touch/gamepad, long-run stability beyond the frame budgets above, waves 10+ / second boss, menu drag sim (reused by menu-dev), aesthetic/readability judgement of screenshots (manual review of the PNGs is still required), RNG statistics beyond the fixed seed.')
[void]$md.Add('- Screenshots: automated checks verify file existence/size and the gameplay state at the capture frame; visual review of HUD overlap/legibility is manual and should be repeated for the final art/3D build.')
[void]$md.Add('- Screenshot frames (1280x720, current 3D build): menu=100, menu_manual=80, combat=380 (nightmare bot; shows a damage number, pickup label and damage/rapid buffs - shield expires at 6 s / frame 360 so it is visible in an earlier frame but not in the chosen frame), rocket_wall=250 (wall_destroyed + "wall breached" banner + explosion), boss=900 (early boss fight: crimson king clearly readable left of the player with boss HP bar and hunters; no enrage yet), verify_boss=2000 (enraged phase: boss + summons, boss bar, heavy horde), pause=262 (P at 240), gameover=lastStatusFrame+170 (settled overlay).')
[void]$md.Add('- Thin-wall blocked-cell fallback regression (found and fixed during this QA cycle): a walker hugging a fence seam could get a fallback direction across the fence and crawl/stall, delaying wave 2 by ~20 s (observed at player (3697,2777), walker (3702,3156) on an earlier build). FlowField now uses conservative cell-overlap rasterization plus a clear-exit test in the blocked-cell fallback; `tests/flow.test.mjs` covers synthetic 26 px walls at cell=48 and cell=64 (enemy in a blocked cell must be sent to its own side). The 4000-frame easy run clears waves 1-2 and starts wave 3 with no stalled enemies.')
foreach ($n in $script:notes) { [void]$md.Add('- ' + $n) }
[void]$md.Add('')
Set-Content -LiteralPath $ReportPath -Value ($md -join "`r`n") -Encoding UTF8

# =====================================================================
# Summary + cleanup
# =====================================================================
Write-Host ''
Write-Host ('=== SUMMARY: ' + $script:passes + ' passed, ' + $script:fails + ' failed, ' + $total + ' checks ===') -ForegroundColor $(if ($script:fails -eq 0) { 'Green' } else { 'Red' })
Write-Host ('unit tests: ' + $script:unit.pass + '/' + $script:unit.tests + ' passed; perf: avg total=' + $script:perf.total + 'ms logic=' + $script:perf.logic + 'ms draws=' + $script:perf.draws + ' 3d=' + $script:perf.d3)
Write-Host ('report: ' + $ReportPath)
if ($script:issues.Count -gt 0) {
  Write-Host 'Issues:'
  foreach ($is in $script:issues) { Write-Host ('  - ' + $is.Name + ': ' + $is.Detail) -ForegroundColor Yellow }
}
if (-not $KeepTmp) {
  if (Test-Path -LiteralPath $TmpDir) { Remove-Item -LiteralPath $TmpDir -Recurse -Force }
} else {
  Write-Host ('tmp kept: ' + $TmpDir)
}
if ($script:fails -gt 0) { exit 1 } else { exit 0 }
