# Development helper: compile one extra console tool from tests/<name>.cpp against
# the already-built final_session.obj + Jolt physics object (run build.ps1 first).
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File experiments\stage4-final\tools\build_tool.ps1 -Name throw_sweep [-OutName FirelightStage4ThrowSweep]
param([Parameter(Mandatory=$true)][string]$Name, [string]$OutName = '')
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$obj = Join-Path $project 'obj'
if (-not (Test-Path "$obj\_vcenv.bat")) { throw 'run experiments/stage4-final/build.ps1 first' }
$lines = & cmd.exe /d /c "$obj\_vcenv.bat"
foreach ($line in $lines) { $i = $line.IndexOf('='); if ($i -gt 0) { Set-Item -Path ("Env:" + $line.Substring(0, $i)) -Value $line.Substring($i + 1) } }
$env:TMP = "$obj\tmp"; $env:TEMP = "$obj\tmp"
if (-not $OutName) { $OutName = "FirelightStage4_$Name" }
Push-Location (Join-Path $obj 'jolt')
try {
    & cl.exe /nologo /c /std:c++20 /utf-8 /EHsc /O2 /MT /fp:precise /I"$project\src" "/Fo$obj\" "$project\tests\$Name.cpp"
    if ($LASTEXITCODE -ne 0) { throw 'compile failed' }
} finally { Pop-Location }
& link.exe /nologo "/OUT:$project\bin\$OutName.exe" "$obj\$Name.obj" "$obj\final_session.obj" "$obj\jolt\stage4_physics.obj" "$project\lib\Jolt.lib"
if ($LASTEXITCODE -ne 0) { throw 'link failed' }
Write-Output "built bin\$OutName.exe"
