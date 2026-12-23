# Link bin/drop_probe-baseline.exe against the UNMODIFIED stage8-jitterfix physics source
# (same probe object + final_session.obj as the current drop probe).  Only used to obtain the
# before/after baseline with the identical probe code.
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$obj = Join-Path $project 'obj'
$bin = Join-Path $project 'bin'
$stage8 = Join-Path (Split-Path -Parent $project) 'stage8-jitterfix\src'
$joltInc = Join-Path $project 'vendor\JoltPhysics-5.3.0'
$joltLib = Join-Path $project 'lib\Jolt.lib'
$baseObj = Join-Path $obj 'baseline'; New-Item -ItemType Directory -Force -Path $baseObj | Out-Null
$tmpDir = Join-Path $obj 'tmp_fast'; $env:TMP = $tmpDir; $env:TEMP = $tmpDir
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
$envBat = Join-Path $tmpDir '_vcenv.bat'
Set-Content -LiteralPath $envBat -Encoding ASCII -Value @("@call `"$vcvars`" >nul", '@set')
$envLines = & cmd.exe /d /c $envBat
foreach ($line in $envLines) { $idx = $line.IndexOf('='); if ($idx -gt 0) { Set-Item -Path ("Env:" + $line.Substring(0, $idx)) -Value $line.Substring($idx + 1) } }
$cl = (Get-Command cl.exe -ErrorAction SilentlyContinue).Source
$joltDefs = @('JPH_FLOATING_POINT_EXCEPTIONS_ENABLED','JPH_CROSS_PLATFORM_DETERMINISTIC','JPH_USE_AVX2','JPH_USE_AVX','JPH_USE_SSE4_1','JPH_USE_SSE4_2','JPH_USE_LZCNT','JPH_USE_TZCNT','JPH_USE_F16C','NDEBUG','_HAS_EXCEPTIONS=0')
$physArgs = @('/nologo','/std:c++20','/utf-8','/EHsc','/O2','/MT','/W3','/fp:precise','/Gm-','/c','/DUNICODE','/D_UNICODE','/D_CRT_SECURE_NO_WARNINGS','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN') + ($joltDefs | ForEach-Object { "/D$_" }) + @("/I$stage8", "/I$joltInc", "/Fo$baseObj\", (Join-Path $stage8 'stage4_physics.cpp'))
Push-Location $baseObj
try { & $cl @physArgs; if ($LASTEXITCODE -ne 0) { throw "baseline physics compile failed $LASTEXITCODE" } } finally { Pop-Location }
$exe = Join-Path $bin 'drop_probe-baseline.exe'
$link = @('/nologo','/MT',"/Fe$exe",(Join-Path $obj 'drop_probe.obj'),(Join-Path $obj 'final_session.obj'),(Join-Path $baseObj 'stage4_physics.obj'),'/link','/SUBSYSTEM:CONSOLE',$joltLib)
Push-Location $baseObj
try { & $cl @link; if ($LASTEXITCODE -ne 0) { throw "baseline probe link failed $LASTEXITCODE" } } finally { Pop-Location }
Write-Output ("rebuilt " + $exe + " sha256 " + (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash)
