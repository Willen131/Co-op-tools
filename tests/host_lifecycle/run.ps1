# Purpose: test the current release against its frozen manifest
# Entry: ./tests/host_lifecycle/run.ps1 -BuildId release
# Scope: only a private non-input desktop, no keyboard injection
# Thread: one serial build, one product at a time
# Ownership: fresh copies under .build/ux-life
# Failure: 1 unmet checks, 2 incomplete or infrastructure error
param([ValidateSet('release')][string]$BuildId='release',
      [string]$PythonExe='python.exe',
      [ValidateSet('all','cold','tray','low')][string]$Mode='all')
$ErrorActionPreference='Stop'
$root=(Resolve-Path "$PSScriptRoot/../..").Path
$env:TEMP=$env:TMP="$root\.build\tmp"
$env:CARGO_TARGET_DIR="$root\.cargo_target"
. "$root/scripts/env_msvc.ps1"
$env:COLD_PY=(Get-Command "$PythonExe" -CommandType Application | Select-Object -First 1).Source
$bin="$root\.build\ux-life\bin"
$configure=@("-S","$PSScriptRoot","-B","$bin","-G","Ninja","-DCMAKE_BUILD_TYPE=Release")
& "cmake.exe" @configure
if ($LASTEXITCODE) { throw 'configure' }
$compile=@("--build","$bin","--target","ux_life","--parallel","1")
& "cmake.exe" @compile
if ($LASTEXITCODE) { throw 'compile' }
$negative=@("--test-dir","$bin","--output-on-failure","-j","1")
& "ctest.exe" @negative
if ($LASTEXITCODE) { throw 'negative argument tests' }
$cases=if ($Mode -eq 'all') { 'cold','tray','low' } else { $Mode }
$status=0
foreach ($case in $cases) {
    $verify=@("-B","$root\scripts\release_build.py","--verify")
    & "$env:COLD_PY" @verify
    if ($LASTEXITCODE) { throw 'release fingerprint mismatch' }
    $runArgs=@("$BuildId","$case")
    & "$bin/ux_life.exe" @runArgs
    $code=$LASTEXITCODE
    Write-Host "$case exit $code"
    if ($code -notin 0,1,2) { throw "observer failed ($code)" }
    $status=[Math]::Max($status,$code)
}
exit $status
