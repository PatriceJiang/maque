param(
    [string]$BuildDir = "build-wasm",
    [string]$Config = "Release",
    [string]$Game = "",
    [switch]$Serve,
    [int]$Port = 8080,
    [switch]$Open
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path

# Locate Emscripten SDK: $env:EMSDK -> .deps/emsdk -> PATH
$Emsdk = $env:EMSDK
if (-not $Emsdk -or -not (Test-Path (Join-Path $Emsdk "upstream\emscripten\emcc.bat"))) {
    $LocalEmsdk = Join-Path $RepoRoot ".deps\emsdk"
    if (Test-Path (Join-Path $LocalEmsdk "upstream\emscripten\emcc.bat")) {
        $Emsdk = $LocalEmsdk
    }
}
if ($Emsdk) {
    $env:EMSDK = $Emsdk
    $EmDir = Join-Path $Emsdk "upstream\emscripten"
    $NodeDir = Get-ChildItem (Join-Path $Emsdk "node") -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
    $ExtraPaths = @($Emsdk, $EmDir)
    if ($NodeDir) { $ExtraPaths += (Join-Path $NodeDir.FullName "bin") }
    $env:PATH = ($ExtraPaths -join ";") + ";" + $env:PATH
}

$BuildPath = Join-Path $RepoRoot $BuildDir
New-Item -ItemType Directory -Force -Path $BuildPath | Out-Null
$TmpDir = Join-Path $BuildPath ".tmp"
New-Item -ItemType Directory -Force -Path $TmpDir | Out-Null
$env:TEMP = $TmpDir
$env:TMP = $TmpDir

Write-Host "[maque-web] Configuring $BuildDir ($Config)..."
& emcmake cmake -S $RepoRoot -B $BuildPath -G Ninja "-DCMAKE_BUILD_TYPE=$Config" -DMAQUE_WASM=ON
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[maque-web] Building maque_web..."
& cmake --build $BuildPath --target maque_web --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if ($Serve) {
    $ServeArgs = @(
        (Join-Path $RepoRoot "tools\web\serve.mjs"),
        "--dir", (Join-Path $BuildPath "samples\web"),
        "--port", "$Port"
    )
    $OpenUrl = "http://127.0.0.1:$Port/"
    if ($Game) {
        $GamePath = if ([System.IO.Path]::IsPathRooted($Game)) { $Game } else { Join-Path $RepoRoot $Game }
        $ServeArgs += @("--game", $GamePath)
        if (Test-Path (Join-Path $GamePath "menu.scn")) {
            $OpenUrl = "http://127.0.0.1:$Port/menu.scn"
        }
    }
    if ($Open) {
        Start-Process $OpenUrl
    }
    & node @ServeArgs
}
