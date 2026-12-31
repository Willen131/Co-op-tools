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
    [Parameter(Mandatory,ParameterSetName='ReadOnlyTray')][switch]$DiagnoseTray,
    [Parameter(ParameterSetName='Full')][switch]$UseClipboard,
    [Parameter(Mandatory)][string]$Candidate,
    [Parameter(Mandatory)][string]$Baseline,
    [ValidateNotNullOrEmpty()][string]$PythonExe = 'python.exe',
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
$oldPickerDiag = $env:COOP_PICKER_DIAG
Push-Location -LiteralPath $root
try {
    . "./scripts/env_msvc.ps1"
    # Pass the real interpreter path to children even if the selected application is a launcher.
    $selected = (Get-Command $PythonExe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
    $hex = & $selected -B -I -c "import sys; sys.exit(1) if sys.version_info.major != 3 else print(sys.executable.encode('utf-8').hex())"
    Assert-SoakExitCode $LASTEXITCODE "Python 3 discovery"
    if ($hex -isnot [string] -or $hex -notmatch '^(?:[a-fA-F0-9]{2})+$') { throw 'Python 3 unavailable' }
    $bytes = for ($i = 0; $i -lt $hex.Length; $i += 2) { [Convert]::ToByte($hex.Substring($i,2),16) }
    $python = [Text.Encoding]::UTF8.GetString([byte[]]$bytes)
    if (!(Test-Path -LiteralPath $python -PathType Leaf)) { throw 'Python executable missing' }
    $env:U4_SOAK_CANDIDATE = (Resolve-Path -LiteralPath $Candidate).Path
    $env:U4_SOAK_BASELINE = (Resolve-Path -LiteralPath $Baseline).Path
    & $python -B "./scripts/run_chaos_soak.py" --preflight
    Assert-SoakExitCode $LASTEXITCODE "six candidate PEs, resources and eight models"
    $out = Join-Path $root ".build/u4soak/runner"
    & cmake -S "tests/stability_soak/runner" -B $out -G Ninja "-DCMAKE_BUILD_TYPE=Release"
    Assert-SoakExitCode $LASTEXITCODE "desktop runner configuration"
    & cmake --build $out --target desktop_runner --parallel 1
    Assert-SoakExitCode $LASTEXITCODE "desktop runner build"
    if (!$DiagnoseTray) {
        $physical = Join-Path $root '.build/u4soak/physical'
        & cmake -S 'tests/physical_e2e' -B $physical -G Ninja '-DCMAKE_BUILD_TYPE=Release'
        Assert-SoakExitCode $LASTEXITCODE 'ST01 fixed verifier configuration'
        & cmake --build $physical --target coop_physical_verifier st01_scope_offline_tests --parallel 1
        Assert-SoakExitCode $LASTEXITCODE 'ST01 fixed verifier build'
        & ctest --test-dir $physical -R '^st01_(scope_offline|bridge_offline|bridge_requires_consent|bridge_deny_invalid_scope)$' --no-tests=error --output-on-failure
        Assert-SoakExitCode $LASTEXITCODE 'ST01 isolated verifier offline contracts'
    }
    if (!$Run -and !$DiagnoseTray) {
        & $python -B -m unittest discover -s tests/stability_soak -p "test_*.py"
        Assert-SoakExitCode $LASTEXITCODE "offline evidence tests"
        & $python -B -I "./tests/stability_soak/runner/test_receipt.py"
        Assert-SoakExitCode $LASTEXITCODE "offline clipboard receipts"
        Set-Location -LiteralPath $out
        & "./desktop_runner.exe" --clipboard-offline
        Assert-SoakExitCode $LASTEXITCODE "offline clipboard policy"
        & "./desktop_runner.exe" --readonly-tray-offline
        Assert-SoakExitCode $LASTEXITCODE "offline read-only tray rejection"
        return
    }
    $native = Join-Path $root ".build/u4soak/native"
    & cmake -S "tests/stability_soak" -B $native -G Ninja "-DCMAKE_BUILD_TYPE=Release" "-DPython3_EXECUTABLE=$python"
    Assert-SoakExitCode $LASTEXITCODE "ST-01 configuration"
    & cmake --build $native --target st01 --parallel 1
    Assert-SoakExitCode $LASTEXITCODE "ST-01 build"
    $mode = if ($DiagnoseTray) { "--diagnose-tray-readonly" } elseif ($UseClipboard) { "--run-with-clipboard" } else { "--run" }
    $arguments = @($mode, $TimeoutSeconds, $python)
    if ($Run) { $env:COOP_PICKER_DIAG = '1' }
    else { $env:COOP_PICKER_DIAG = $null }
    Set-Location -LiteralPath $out
    & "./desktop_runner.exe" @arguments
    $result = $LASTEXITCODE
    if ($null -eq $result) { throw "desktop runner returned no exit code" }
} finally {
    $env:U4_SOAK_CANDIDATE, $env:U4_SOAK_BASELINE = $oldCandidate, $oldBaseline
    $env:COOP_PICKER_DIAG = $oldPickerDiag
    Pop-Location
}
exit $result
