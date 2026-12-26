# Purpose: build and run the dedicated ST-01 desktop supervisor
# Entry: -SelfTest or explicit -Run
# Scope: temporary foreground desktop in this interactive session
# Thread: serial build and one foreground run
# Ownership: .build/u4soak/runner, full ST-01 owns its own evidence
# Failure: propagate the supervisor or Python status
[CmdletBinding(DefaultParameterSetName='Check')]
param(
    [Parameter(ParameterSetName='Check')][switch]$SelfTest,
    [Parameter(Mandatory,ParameterSetName='Full')][switch]$Run,
    [Parameter(ParameterSetName='Full')][switch]$UseClipboard,
    [Parameter(Mandatory)][string]$Candidate,
    [Parameter(Mandatory)][string]$Baseline,
    [ValidateRange(10,86400)][int]$TimeoutSeconds = 7200
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
function Assert-SoakExitCode([int]$Code, [string]$Stage) {
    if ($Code -ne 0) {
        [Console]::Error.WriteLine("$Stage failed ($Code)")
        exit $Code
    }
}
$root = Split-Path -Parent $PSScriptRoot
$oldCandidate, $oldBaseline = $env:U4_SOAK_CANDIDATE, $env:U4_SOAK_BASELINE
Push-Location -LiteralPath $root
try {
    . "./scripts/env_msvc.ps1"
    $env:U4_SOAK_CANDIDATE = (Resolve-Path -LiteralPath $Candidate).Path
    $env:U4_SOAK_BASELINE = (Resolve-Path -LiteralPath $Baseline).Path
    & py -3 -B "./scripts/run_chaos_soak.py" --preflight
    Assert-SoakExitCode $LASTEXITCODE "six candidate PEs, resources and eight models"
    $out = Join-Path $root ".build/u4soak/runner"
    & cmake -S "tests/stability_soak/runner" -B $out -G Ninja "-DCMAKE_BUILD_TYPE=Release"
    Assert-SoakExitCode $LASTEXITCODE "desktop runner configuration"
    & cmake --build $out --target desktop_runner --parallel 1
    Assert-SoakExitCode $LASTEXITCODE "desktop runner build"
    if (!$Run) {
        & py -3 -B -m unittest discover -s tests/stability_soak -p "test_*.py"
        Assert-SoakExitCode $LASTEXITCODE "offline evidence tests"
        & py -3 -B -I "./tests/stability_soak/runner/test_receipt.py"
        Assert-SoakExitCode $LASTEXITCODE "offline clipboard receipts"
        Set-Location -LiteralPath $out
        & "./desktop_runner.exe" --clipboard-offline
        Assert-SoakExitCode $LASTEXITCODE "offline clipboard policy"
        return
    }
    $native = Join-Path $root ".build/u4soak/native"
    & cmake -S "tests/stability_soak" -B $native -G Ninja "-DCMAKE_BUILD_TYPE=Release"
    Assert-SoakExitCode $LASTEXITCODE "ST-01 configuration"
    & cmake --build $native --target st01 --parallel 1
    Assert-SoakExitCode $LASTEXITCODE "ST-01 build"
    $python = & py -3 -B -I -c "import sys; print(sys.executable.encode('utf-8').hex())"
    Assert-SoakExitCode $LASTEXITCODE "Python 3 discovery"
    if ($python -isnot [string] -or $python -notmatch '^(?:[a-fA-F0-9]{2})+$') { throw "Python 3 unavailable" }
    $bytes = for ($i = 0; $i -lt $python.Length; $i += 2) { [Convert]::ToByte($python.Substring($i,2),16) }
    $exe = [Text.Encoding]::UTF8.GetString([byte[]]$bytes)
    if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Python executable missing" }
    $mode = if ($UseClipboard) { "--run-with-clipboard" } else { "--run" }
    $arguments = @($mode, $TimeoutSeconds, $exe)
    Set-Location -LiteralPath $out
    & "./desktop_runner.exe" @arguments
    $result = $LASTEXITCODE
    if ($null -eq $result) { throw "desktop runner returned no exit code" }
} finally {
    $env:U4_SOAK_CANDIDATE, $env:U4_SOAK_BASELINE = $oldCandidate, $oldBaseline
    Pop-Location
}
exit $result
