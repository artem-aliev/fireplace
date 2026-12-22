# Stage7-core scratch probe builder: compiles one tests/*.cpp against the already built
# obj/final_session.obj + obj/jolt/stage4_physics.obj into bin/<name>.exe.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File experiments\stage7-core\tools\build_probe.ps1 -Source tests\stage7_probe.cpp -Name stage7_probe
param([Parameter(Mandatory=$true)][string]$Source, [string]$Name = 'stage7_probe')
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$projFull = (Resolve-Path -LiteralPath $project).Path
$srcDir = Join-Path $projFull 'src'
$objDir = Join-Path $projFull 'obj'
$binDir = Join-Path $projFull 'bin'
$joltInc = Join-Path $projFull 'vendor\JoltPhysics-5.3.0'
$joltLib = Join-Path $projFull 'lib\Jolt.lib'
$srcFile = Join-Path $projFull $Source
if (-not (Test-Path -LiteralPath $srcFile)) { throw "missing $srcFile" }
$tmpDir = Join-Path $objDir 'probe_tmp'
New-Item -ItemType Directory -Force -Path $tmpDir, $binDir | Out-Null
$env:TMP = $tmpDir; $env:TEMP = $tmpDir
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
$envBat = Join-Path $tmpDir '_vcenv.bat'
Set-Content -LiteralPath $envBat -Encoding ASCII -Value @("@call `"$vcvars`" >nul", '@set')
$envLines = & cmd.exe /d /c $envBat
foreach ($line in $envLines) { $idx = $line.IndexOf('='); if ($idx -gt 0) { Set-Item -Path ("Env:" + $line.Substring(0, $idx)) -Value $line.Substring($idx + 1) } }
$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) { throw 'cl.exe not in PATH' }
$objOut = Join-Path $objDir ($Name + '.obj')
$exe = Join-Path $binDir ($Name + '.exe')
$flags = @('/nologo','/std:c++20','/utf-8','/EHsc','/O2','/MT','/W3','/Gm-','/fp:precise','/DUNICODE','/D_UNICODE','/D_CRT_SECURE_NO_WARNINGS','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
           "/I$srcDir", "/I$joltInc", "/c", "/Fo$objOut", $srcFile)
Push-Location $objDir
try { & $cl.Source @flags; if ($LASTEXITCODE -ne 0) { throw "compile failed $LASTEXITCODE" } } finally { Pop-Location }
$link = @('/nologo','/MT',"/Fe$exe",$objOut,(Join-Path $objDir 'final_session.obj'),(Join-Path $objDir 'jolt\stage4_physics.obj'),'/link','/SUBSYSTEM:CONSOLE',$joltLib)
Push-Location $objDir
try { & $cl.Source @link; if ($LASTEXITCODE -ne 0) { throw "link failed $LASTEXITCODE" } } finally { Pop-Location }
Write-Output "Built $exe"
