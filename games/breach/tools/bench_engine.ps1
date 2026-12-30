# bench_engine.ps1 - Release frame-time / GPU-submission benchmark for NEON BREACH.
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File games\breach\tools\bench_engine.ps1
#   ... -Modes default,fifo -Scenarios arena_wave1,arena_boss -Reps 3 -Frames 480
param(
  [string]$Exe = '',
  [string]$OutDir = '',
  [int]$Frames = 480,
  [int]$Reps = 3,
  [string]$Modes = 'default,fifo',
  [string]$Scenarios = 'arena_wave1,arena_boss'
)

$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$Game = Join-Path $Root 'games\breach'
if (-not $Exe) { $Exe = Join-Path $Root 'build-win-release\samples\player\maque_player.exe' }
if (-not $OutDir) { $OutDir = Join-Path $Game 'reports\bench_final' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
Set-Location $Root

$modeList = @($Modes -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$scenarioList = @($Scenarios -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })

function Set-CleanEnv {
  foreach ($v in @('MAQUE_GAME_BOT','MAQUE_GAME_SKIP_INTRO','MAQUE_GAME_START_WAVE','MAQUE_GAME_GOD',
                   'MAQUE_PRESENT_MODE','MAQUE_VSYNC','MAQUE_STORAGE','MAQUE_TRACE_STATS','MAQUE_GFX_TRACE',
                   'MAQUE_FONT_PAGE','MAQUE_SKY_EARLYZ','MAQUE_SKIP_3D_CLEAR','MAQUE_REFRACTION_CACHE',
                   'MAQUE_UI_BATCH','MAQUE_PACE','MAQUE_WINDOW')) {
    Remove-Item ("Env:" + $v) -ErrorAction SilentlyContinue
  }
}

function Invoke-One([string]$mode, [string]$scenario) {
  Set-CleanEnv
  $env:MAQUE_WINDOW = '1280x720'
  $env:MAQUE_PACE = '0'
  $env:MAQUE_TRACE_STATS = '1'
  $env:MAQUE_GFX_TRACE = '1'
  $env:MAQUE_STORAGE = 'mem://'
  if ($mode -eq 'fifo') { $env:MAQUE_PRESENT_MODE = 'fifo' }
  elseif ($mode -eq 'mailbox') { $env:MAQUE_PRESENT_MODE = 'mailbox' }
  elseif ($mode -eq 'immediate') { $env:MAQUE_PRESENT_MODE = 'immediate' }
  # "default" leaves present mode unset -> engine default (Auto/Mailbox).
  $scene = 'games\breach\arena.scn'
  $n = $Frames
  $steadyLo = [int]($Frames * 0.4)
  $steadyHi = $Frames - 30
  if ($scenario -eq 'menu') {
    $scene = 'games\breach\menu.scn'
    $n = [Math]::Min($Frames, 240)
    $steadyLo = 90
    $steadyHi = $n - 20
  } elseif ($scenario -eq 'arena_wave1') {
    $env:MAQUE_GAME_BOT = '1'
    $env:MAQUE_GAME_SKIP_INTRO = '1'
  } elseif ($scenario -eq 'arena_boss') {
    $env:MAQUE_GAME_BOT = '1'
    $env:MAQUE_GAME_SKIP_INTRO = '1'
    $env:MAQUE_GAME_START_WAVE = '5'
    $env:MAQUE_GAME_GOD = '1'
  }
  $tag = ($mode + '_' + $scenario)
  $log = Join-Path $OutDir ($tag + '.log')
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $proc = Start-Process -FilePath $Exe -ArgumentList @('--frames', [string]$n, $scene) `
    -WorkingDirectory $Root -RedirectStandardOutput $log -RedirectStandardError ($log + '.err') -PassThru
  $proc.WaitForExit()
  $sw.Stop()
  $cpu = $proc.TotalProcessorTime.TotalSeconds
  $text = Get-Content $log -ErrorAction SilentlyContinue

  $rows = @()
  foreach ($line in $text) {
    $m = [regex]::Match($line, '\[stats\] frame=(\d+) fps=([\d.]+) total=([\d.]+)ms logic=([\d.]+) render=([\d.]+) present=([\d.]+) draws=(\d+) ui_draws=(\d+) 3d_draws=(\d+) tris=(\d+)')
    if (-not $m.Success) { continue }
    $f = [int]$m.Groups[1].Value
    if ($f -lt $steadyLo -or $f -gt $steadyHi) { continue }
    $rows += [pscustomobject]@{
      frame = $f; fps = [double]$m.Groups[2].Value; total = [double]$m.Groups[3].Value
      logic = [double]$m.Groups[4].Value; render = [double]$m.Groups[5].Value
      draws = [int]$m.Groups[7].Value; ui_draws = [int]$m.Groups[8].Value; d3 = [int]$m.Groups[9].Value
    }
  }
  $traces = @()
  foreach ($line in $text) {
    if ($line -notmatch '^\[gfx_trace\]') { continue }
    $tok = $line -replace '^\[gfx_trace\]\s+', ''
    $tr = @{}
    foreach ($t in ($tok -split '\s+')) {
      if ($t -match '^([^=]+)=([0-9.eE+\-]+)$') { $tr[$Matches[1]] = [double]$Matches[2] }
    }
    if ($tr.ContainsKey('frames') -and $tr['frames'] -ge $steadyLo -and $tr['frames'] -le $steadyHi) { $traces += $tr }
  }
  if ($traces.Count -gt 2) { $traces = @($traces | Select-Object -Last 2) }

  $avg = {
    param($list, [string]$key)
    if ($list.Count -eq 0) { return 0.0 }
    $s = 0.0; foreach ($x in $list) { $s += [double]$x.$key }
    return $s / $list.Count
  }
  $traceAvg = {
    param([string]$key)
    $s = 0.0; $c = 0
    foreach ($tr in $traces) { if ($tr.ContainsKey($key)) { $s += [double]$tr[$key]; $c++ } }
    if ($c -eq 0) { return 0.0 }
    return $s / $c
  }
  $res = [ordered]@{
    mode = $mode; scenario = $scenario; frames = $n; samples = $rows.Count
    total = (& $avg $rows 'total'); render = (& $avg $rows 'render'); logic = (& $avg $rows 'logic')
    fps = (& $avg $rows 'fps'); draws = (& $avg $rows 'draws'); ui_draws = (& $avg $rows 'ui_draws')
    d3_draws = (& $avg $rows 'd3')
    wall_s = $sw.Elapsed.TotalSeconds; cpu_s = $cpu
    gfx = [ordered]@{
      frame3d = (& $traceAvg 'frame3d'); layer3d = (& $traceAvg 'layer3d'); layer2d = (& $traceAvg 'layer2d')
      shadow = (& $traceAvg '3d.shadow'); main = (& $traceAvg '3d.main'); submit = (& $traceAvg '3d.submit')
      clear = (& $traceAvg '3d.clear'); ui_sort = (& $traceAvg 'ui.sort'); ui_items = (& $traceAvg 'ui.items')
      ui_batch = (& $traceAvg 'ui.batch'); ui_buffers = (& $traceAvg 'ui.buffers')
      ui_encode = (& $traceAvg 'ui.encode'); ui_submit = (& $traceAvg 'ui.submit')
      shadow_draws = (& $traceAvg 'shadow_draws'); main_draws = (& $traceAvg 'main_draws')
    }
  }
  return [pscustomobject]$res
}

function Get-Median($vals) {
  $s = @($vals | Sort-Object)
  if ($s.Count -eq 0) { return 0.0 }
  return [double]$s[[int][Math]::Floor(($s.Count - 1) / 2)]
}

$all = @()
foreach ($scenario in $scenarioList) {
  foreach ($mode in $modeList) {
    $repResults = @()
    for ($i = 0; $i -lt $Reps; $i++) {
      Write-Host ("[bench] {0} / {1} rep {2}/{3}" -f $mode, $scenario, ($i + 1), $Reps)
      $repResults += Invoke-One $mode $scenario
    }
    $summary = [ordered]@{
      mode = $mode; scenario = $scenario; frames = $Frames; reps = $Reps
      total_ms = Get-Median @($repResults | ForEach-Object { $_.total })
      render_ms = Get-Median @($repResults | ForEach-Object { $_.render })
      logic_ms = Get-Median @($repResults | ForEach-Object { $_.logic })
      throughput_fps = 0.0
      stat_fps = Get-Median @($repResults | ForEach-Object { $_.fps })
      draws = Get-Median @($repResults | ForEach-Object { $_.draws })
      ui_draws = Get-Median @($repResults | ForEach-Object { $_.ui_draws })
      d3_draws = Get-Median @($repResults | ForEach-Object { $_.d3_draws })
      gfx = [ordered]@{}
    }
    if ($summary.total_ms -gt 0) { $summary.throughput_fps = 1000.0 / $summary.total_ms }
    foreach ($k in $repResults[0].gfx.Keys) {
      $summary.gfx[$k] = Get-Median @($repResults | ForEach-Object { $_.gfx[$k] })
    }
    $all += [pscustomobject]$summary
  }
}
Set-CleanEnv

$jsonPath = Join-Path $OutDir 'results.json'
$all | ConvertTo-Json -Depth 6 | Set-Content -Path $jsonPath -Encoding UTF8

$md = @()
$md += '# NEON BREACH engine benchmark'
$md += ''
$md += ('Collected: ' + (Get-Date -Format 'yyyy-MM-dd HH:mm') + '; Release; 1280x720; MAQUE_PACE=0; MAQUE_STORAGE=mem://; median of ' + $Reps + ' reps.')
$md += ''
$md += '| mode | scenario | total ms | est. FPS | gfx frame3d | layer3d | 3d.shadow | 3d.main | 3d.submit | 3d.clear | layer2d | ui.batch | 3d/ui draws |'
$md += '|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|'
function F([double]$v) { return $v.ToString('0.00', [System.Globalization.CultureInfo]::InvariantCulture) }
foreach ($r in $all) {
  $md += ('| {0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} | {9} | {10} | {11} | {12}/{13} |' -f `
    $r.mode, $r.scenario, (F $r.total_ms), (F $r.throughput_fps), (F $r.gfx.frame3d), (F $r.gfx.layer3d),
    (F $r.gfx.shadow), (F $r.gfx.main), (F $r.gfx.submit), (F $r.gfx.clear), (F $r.gfx.layer2d),
    (F $r.gfx.ui_batch), [int]$r.d3_draws, [int]$r.ui_draws)
}
$md += ''
$md += 'Notes: `est. FPS = 1000 / averaged [stats] total`; `total` includes the render acquire/present wait, so'
$md += 'Fifo runs saturate at the display refresh (~16.6 ms here) while Auto/Mailbox expose real render throughput.'
$md += '`gfx *` phases are CPU-side averages from `MAQUE_GFX_TRACE=1` (opt-in timing, 60-frame windows).'
$mdPath = Join-Path $OutDir 'results.md'
Set-Content -Path $mdPath -Value ($md -join "`r`n") -Encoding UTF8
Write-Host ("[bench] wrote {0} and {1}" -f $mdPath, $jsonPath)
$md | ForEach-Object { Write-Host $_ }
