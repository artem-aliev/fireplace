# Build Firelight v0.2 (single exe: startup splash + borderless-fullscreen GUI shell,
# point-select and rack-refill gameplay, mass-sized per-log burn, embedded RCDATA
# runtime assets, D3D11 hardware-or-WARP rendering, JoltPhysics CPU).
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-Clean] [-TestsOnly] [-NoTests]
# Writes only <checkout>/{obj,bin}; does not touch any other experiment, the default build/release or any other dir.
param([switch]$Clean, [switch]$NoTests, [switch]$TestsOnly)
$ErrorActionPreference = 'Stop'
$project = $PSScriptRoot
$src = Join-Path $project 'src'
$bin = Join-Path $project 'bin'
$obj = Join-Path $project 'obj'
$joltInc = Join-Path $project 'vendor\JoltPhysics-5.3.0'
$joltLib = Join-Path $project 'lib\Jolt.lib'
if (-not (Test-Path -LiteralPath $joltLib)) { throw "Jolt.lib not found: $joltLib" }
if (-not (Test-Path -LiteralPath (Join-Path $src 'final_game.cpp')) -and -not $TestsOnly) { throw "missing game sources in $src" }

if ($Clean) {
    if (Test-Path -LiteralPath $obj) { Remove-Item -LiteralPath $obj -Recurse -Force }
}
New-Item -ItemType Directory -Force -Path $bin, $obj | Out-Null
$tmpDir = Join-Path $obj 'tmp'
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
$env:TMP = $tmpDir
$env:TEMP = $tmpDir

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'vswhere.exe not found' }
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found: $vcvars" }
$envBat = Join-Path $obj '_vcenv.bat'
Set-Content -LiteralPath $envBat -Encoding ASCII -Value @("@call `"$vcvars`" >nul", '@set')
$envLines = & cmd.exe /d /c $envBat
foreach ($line in $envLines) {
    $idx = $line.IndexOf('=')
    if ($idx -gt 0) { Set-Item -Path ("Env:" + $line.Substring(0, $idx)) -Value $line.Substring($idx + 1) }
}
$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) { throw 'cl.exe not in PATH after vcvars import' }
Write-Output ("cl: " + $cl.Source)
Write-Output ("Jolt lib: $joltLib")

# Jolt defines exactly as the CMake build of experiments/stage4-physics used.
$joltDefs = @('JPH_FLOATING_POINT_EXCEPTIONS_ENABLED', 'JPH_CROSS_PLATFORM_DETERMINISTIC', 'JPH_USE_AVX2', 'JPH_USE_AVX',
              'JPH_USE_SSE4_1', 'JPH_USE_SSE4_2', 'JPH_USE_LZCNT', 'JPH_USE_TZCNT', 'JPH_USE_F16C', 'NDEBUG', '_HAS_EXCEPTIONS=0')

function Invoke-Cl([string[]]$clArgs, [string]$cwd) {
    Push-Location $cwd
    try { & $cl.Source @clArgs; if ($LASTEXITCODE -ne 0) { throw "cl failed: $LASTEXITCODE" } } finally { Pop-Location }
}

# ---- 1. physics core + Jolt (Jolt headers need AVX2 defines; compile in obj/jolt) ----
$joltObj = Join-Path $obj 'jolt'
New-Item -ItemType Directory -Force -Path $joltObj | Out-Null
$physArgs = @('/nologo', '/std:c++20', '/utf-8', '/EHsc', '/O2', '/MT', '/W3', '/fp:precise', '/Gm-', '/c',
              '/DUNICODE', '/D_UNICODE', '/D_CRT_SECURE_NO_WARNINGS', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN') + ($joltDefs | ForEach-Object { "/D$_" }) + @(
              "/I$src", "/I$joltInc", "/Fo$joltObj\", (Join-Path $src 'stage4_physics.cpp'))
Write-Output '-- compiling stage4_physics.cpp (Jolt world, unmodified prototype core)'
Invoke-Cl $physArgs $joltObj
$physObj = Join-Path $joltObj 'stage4_physics.obj'
if (-not (Test-Path -LiteralPath $physObj)) { throw "stage4_physics.obj not produced" }

$commonInc = @("/I$src", "/I$obj")
$commonFlags = @('/nologo', '/std:c++20', '/utf-8', '/EHsc', '/O2', '/MT', '/W3', '/Gm-', '/fp:precise', '/DUNICODE', '/D_UNICODE', '/D_CRT_SECURE_NO_WARNINGS', '/DNOMINMAX')

if (-not $TestsOnly) {
    # ---- 1b. pack ALL runtime shaders/models/textures into one binary RCDATA archive ----
    Write-Output '-- packing embedded runtime assets (scripts/pack_assets.py)'
    $packPy = Join-Path $project 'scripts\pack_assets.py'
    $packOut = & py -3.12 $packPy 2>&1
    $packRc = $LASTEXITCODE
    $packOut | ForEach-Object { Write-Output $_ }
    if ($packRc -ne 0) { throw "pack_assets.py failed: $packRc" }
    $packId = Join-Path $obj 'embedded_pack_id.h'
    $packPak = Join-Path $obj 'assets.pak'
    $packRcFile = Join-Path $obj 'embedded_assets.rc'
    if (-not (Test-Path -LiteralPath $packId) -or -not (Test-Path -LiteralPath $packPak)) { throw 'pack_assets.py did not produce obj/embedded_pack_id.h / assets.pak' }
    Write-Output '-- compiling Windows RCDATA resource (rc.exe)'
    $rc = Get-Command rc.exe -ErrorAction SilentlyContinue
    if (-not $rc) { throw 'rc.exe not in PATH after vcvars import (Windows SDK resource compiler is required)' }
    Push-Location $obj
    try { & $rc.Source /nologo /fo 'embedded_pack.res' 'embedded_assets.rc'; if ($LASTEXITCODE -ne 0) { throw "rc.exe failed: $LASTEXITCODE" } } finally { Pop-Location }
    $resFile = Join-Path $obj 'embedded_pack.res'
    if (-not (Test-Path -LiteralPath $resFile)) { throw "resource object not produced: $resFile" }
    $resInfo = Get-Item -LiteralPath $resFile
    Write-Output ("embedded_pack.res: {0} bytes (contains assets.pak + resource directory)" -f $resInfo.Length)

    # ---- 1c. [shell] splash backdrop as a separate small RCDATA resource ----
    # It is deliberately NOT part of the runtime asset pack: the pack's file
    # inventory / pinned SHA-256 remain exactly those of the v0.1 source.
    $splashDir = Join-Path $project 'assets\splash'
    $splashJpg = Join-Path $splashDir 'splash_bg.jpg'
    $splashRc = Join-Path $splashDir 'splash.rc'
    if (-not (Test-Path -LiteralPath $splashJpg)) { throw "splash backdrop missing: $splashJpg" }
    if (-not (Test-Path -LiteralPath $splashRc)) { throw "splash resource script missing: $splashRc" }
    $splashRes = Join-Path $obj 'splash_bg.res'
    Push-Location $splashDir
    try {
        & $rc.Source /nologo /fo $splashRes 'splash.rc'
        if ($LASTEXITCODE -ne 0) { throw "rc.exe failed for splash: $LASTEXITCODE" }
    } finally { Pop-Location }
    if (-not (Test-Path -LiteralPath $splashRes)) { throw "splash resource object not produced: $splashRes" }
    Write-Output ("splash_bg.res: {0} bytes (RCDATA 201, embedded JPEG backdrop)" -f (Get-Item -LiteralPath $splashRes).Length)

    # assets.pak is embedded inside embedded_pack.res now; the raw archive is no
    # longer needed.  Drop it to keep the intermediate footprint (and the link)
    # within the space available on release build hosts.
    if (Test-Path -LiteralPath $packPak) { Remove-Item -LiteralPath $packPak -Force }

    # ---- 2. game exe (single file: objects + one resource object, static CRT, static Jolt) ----
    $exe = Join-Path $bin 'Firelight.exe'
    $gameSources = @('final_game.cpp', 'final_renderer.cpp', 'final_session.cpp', 'final_hud.cpp', 'embedded_assets.cpp', 'backend_probe.cpp', 'splash_screen.cpp', 'i18n.cpp') | ForEach-Object { Join-Path $src $_ }
    Write-Output '-- compiling game sources'
    $gameArgs = $commonFlags + @('/c') + $commonInc + @("/Fo$obj\", "/Fe$exe") + $gameSources
    Invoke-Cl $gameArgs $obj
    Write-Output '-- linking exe'
    $linkArgs = @('/nologo', '/MT', "/Fe$exe", "/Fo$obj\\") + @((Join-Path $obj 'final_game.obj'), (Join-Path $obj 'final_renderer.obj'), (Join-Path $obj 'final_session.obj'), (Join-Path $obj 'final_hud.obj'), (Join-Path $obj 'embedded_assets.obj'), (Join-Path $obj 'backend_probe.obj'), (Join-Path $obj 'splash_screen.obj'), (Join-Path $obj 'i18n.obj'), $physObj, $resFile, $splashRes) + @(
        '/link', '/SUBSYSTEM:WINDOWS', '/ENTRY:wWinMainCRTStartup',
        'd3d11.lib', 'dxgi.lib', 'd3dcompiler.lib', 'windowscodecs.lib', 'ole32.lib', 'user32.lib', 'gdi32.lib', 'gdiplus.lib', 'shell32.lib', $joltLib)
    Push-Location $obj
    try { & $cl.Source @linkArgs; if ($LASTEXITCODE -ne 0) { throw "link failed: $LASTEXITCODE" } } finally { Pop-Location }
    if (-not (Test-Path -LiteralPath $exe)) { throw "exe not produced: $exe" }
    $fi = Get-Item -LiteralPath $exe
    $hash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
    Write-Output ("Built {0} ({1} bytes, sha256 {2})" -f $exe, $fi.Length, $hash)
    # The two resource objects are baked into the exe; free the large
    # intermediates so test output and captures fit on the build volume.
    foreach ($res in @($resFile, $splashRes)) { if (Test-Path -LiteralPath $res) { Remove-Item -LiteralPath $res -Force } }
}

if (-not $NoTests) {
    # ---- 3. native session selftest (console suite; prints its own PASS count) ----
    $texe = Join-Path $bin 'FirelightSessionTests.exe'
    Write-Output '-- compiling native session selftest'
    $testArgs = $commonFlags + @('/c') + $commonInc + @("/Fo$obj\") + @((Join-Path $src 'final_session.cpp'), (Join-Path $src 'i18n.cpp'), (Join-Path $project 'tests\session_selftest.cpp'))
    # tests/session_selftest.cpp includes "../src/final_session.h"; compile with /I tests too
    Invoke-Cl $testArgs $obj
    $linkArgs2 = @('/nologo', '/MT', "/Fe$texe") + @((Join-Path $obj 'final_session.obj'), (Join-Path $obj 'i18n.obj'), (Join-Path $obj 'session_selftest.obj'), $physObj) + @('/link', '/SUBSYSTEM:CONSOLE', $joltLib)
    Push-Location $obj
    try { & $cl.Source @linkArgs2; if ($LASTEXITCODE -ne 0) { throw "test link failed: $LASTEXITCODE" } } finally { Pop-Location }
    if (-not (Test-Path -LiteralPath $texe)) { throw "test exe not produced: $texe" }
    $fi = Get-Item -LiteralPath $texe
    $hash = (Get-FileHash -LiteralPath $texe -Algorithm SHA256).Hash
    Write-Output ("Built {0} ({1} bytes, sha256 {2})" -f $texe, $fi.Length, $hash)
}
