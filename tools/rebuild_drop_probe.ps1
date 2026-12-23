# stage9-collapse fast iteration helper: recompile src/stage4_physics.cpp (Jolt defs as in
# build.ps1) + tests/drop_probe.cpp and relink them with the existing obj/final_session.obj into
# bin/drop_probe.exe.  The shipped deliverable is always produced by build.ps1 (clean).
param([switch]$NoPhysics, [switch]$NoProbe)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$src = Join-Path $project 'src'
$obj = Join-Path $project 'obj'
$bin = Join-Path $project 'bin'
$joltInc = Join-Path $project 'vendor\JoltPhysics-5.3.0'
$joltLib = Join-Path $project 'lib\Jolt.lib'
New-Item -ItemType Directory -Force -Path $obj, $bin | Out-Null
$tmpDir = Join-Path $obj 'tmp_fast'
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
$env:TMP = $tmpDir; $env:TEMP = $tmpDir
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
$envBat = Join-Path $tmpDir '_vcenv.bat'
Set-Content -LiteralPath $envBat -Encoding ASCII -Value @("@call `"$vcvars`" >nul", '@set')
$envLines = & cmd.exe /d /c $envBat
foreach ($line in $envLines) { $idx = $line.IndexOf('='); if ($idx -gt 0) { Set-Item -Path ("Env:" + $line.Substring(0, $idx)) -Value $line.Substring($idx + 1) } }
$cl = (Get-Command cl.exe -ErrorAction SilentlyContinue).Source
if (-not $cl) { throw 'cl.exe not in PATH' }
$joltDefs = @('JPH_FLOATING_POINT_EXCEPTIONS_ENABLED','JPH_CROSS_PLATFORM_DETERMINISTIC','JPH_USE_AVX2','JPH_USE_AVX','JPH_USE_SSE4_1','JPH_USE_SSE4_2','JPH_USE_LZCNT','JPH_USE_TZCNT','JPH_USE_F16C','NDEBUG','_HAS_EXCEPTIONS=0')
$joltObj = Join-Path $obj 'jolt'; New-Item -ItemType Directory -Force -Path $joltObj | Out-Null
if (-not $NoPhysics) {
    $physArgs = @('/nologo','/std:c++20','/utf-8','/EHsc','/O2','/MT','/W3','/fp:precise','/Gm-','/c','/DUNICODE','/D_UNICODE','/D_CRT_SECURE_NO_WARNINGS','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN') + ($joltDefs | ForEach-Object { "/D$_" }) + @("/I$src", "/I$joltInc", "/Fo$joltObj\", (Join-Path $src 'stage4_physics.cpp'))
    Push-Location $joltObj
    try { & $cl @physArgs; if ($LASTEXITCODE -ne 0) { throw "physics compile failed $LASTEXITCODE" } } finally { Pop-Location }
}
if (-not $NoProbe) {
    $flags = @('/nologo','/std:c++20','/utf-8','/EHsc','/O2','/MT','/W3','/Gm-','/fp:precise','/DUNICODE','/D_UNICODE','/D_CRT_SECURE_NO_WARNINGS','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',"/I$src","/c","/Fo$(Join-Path $obj 'drop_probe.obj')",(Join-Path $project 'tests\drop_probe.cpp'))
    Push-Location $obj
    try { & $cl @flags; if ($LASTEXITCODE -ne 0) { throw "probe compile failed $LASTEXITCODE" } } finally { Pop-Location }
}
$exe = Join-Path $bin 'drop_probe.exe'
$link = @('/nologo','/MT',"/Fe$exe",(Join-Path $obj 'drop_probe.obj'),(Join-Path $obj 'final_session.obj'),(Join-Path $joltObj 'stage4_physics.obj'),'/link','/SUBSYSTEM:CONSOLE',$joltLib)
Push-Location $obj
try { & $cl @link; if ($LASTEXITCODE -ne 0) { throw "probe link failed $LASTEXITCODE" } } finally { Pop-Location }
Write-Output "rebuilt $exe"
$hash = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
Write-Output ("sha256 " + $hash)
