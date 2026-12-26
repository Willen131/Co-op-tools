# Purpose: WU02 disposable UX capture and offline test
# Entry: -SelfTest or -Run, explicit candidate and baseline
# Scope: .build/wu02 only, requires an empty and unowned test clipboard even with -UseClipboard
# Thread: serial /MT build and one guarded desktop
# Ownership: every run stages new portable copies
# Failure: any child failure propagates
[CmdletBinding(DefaultParameterSetName='Check')]
param(
    [Parameter(Mandatory,ParameterSetName='Check')][switch]$SelfTest,
    [Parameter(Mandatory,ParameterSetName='Live')][switch]$Run,
    [Parameter(ParameterSetName='Live')][switch]$UseClipboard,
    [Parameter(Mandatory)][string]$Candidate,
    [Parameter(Mandatory)][string]$Baseline,
    [ValidateRange(30,3600)][int]$TimeoutSeconds = 900
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
function Assert-UxCaptureResult([int]$Code) {
    if ($Code -ne 0) { throw "UX capture stage failed ($Code)" }
}
Push-Location -LiteralPath (Split-Path -Parent $PSScriptRoot)
$previous = $env:WU02_RUN
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousTarget = $env:CARGO_TARGET_DIR
try {
    $env:TEMP=$env:TMP=Join-Path $PWD '.build/tmp'
    $env:CARGO_TARGET_DIR=Join-Path $PWD '.cargo_target'
    [void][IO.Directory]::CreateDirectory($env:TEMP)
    [void][IO.Directory]::CreateDirectory($env:CARGO_TARGET_DIR)
    . "./scripts/env_msvc.ps1"
    $env:WU02_RUN=[Guid]::NewGuid().ToString()
    $out=Join-Path $PWD '.build/wu02/native'
    $mode=if ($Run) {'--prepare'} else {'--self-test'}
    $entry='tests/ux_capture/capture.py'
    & py -3 -B -I $entry $mode --candidate $Candidate --baseline $Baseline
    Assert-UxCaptureResult $LASTEXITCODE
    & cmake -S tests/ux_capture -B $out -G Ninja '-DCMAKE_BUILD_TYPE=Release'
    Assert-UxCaptureResult $LASTEXITCODE
    & cmake --build $out --parallel 1
    Assert-UxCaptureResult $LASTEXITCODE
    if ($Run) {
        $pythonHex=& py -3 -B -I -c "import sys; print(sys.executable.encode().hex())"
        Assert-UxCaptureResult $LASTEXITCODE
        if ($pythonHex -notmatch '^(?:[a-fA-F0-9]{2})+$') { throw 'Invalid Python path' }
        $bytes=for ($i=0;$i -lt $pythonHex.Length;$i+=2) { [Convert]::ToByte($pythonHex.Substring($i,2),16) }
        $python=[Text.Encoding]::UTF8.GetString([byte[]]$bytes)
        Set-Location -LiteralPath $out
        $liveMode=if ($UseClipboard) {'--run-with-clipboard'} else {'--run'}
        & "./desktop_runner.exe" $liveMode $TimeoutSeconds $python
    } else {
        & py -3 -B -I "./tests/stability_soak/runner/test_receipt.py"
        Assert-UxCaptureResult $LASTEXITCODE
        Set-Location -LiteralPath $out
        & "./desktop_runner.exe" --clipboard-offline
    }
    Assert-UxCaptureResult $LASTEXITCODE
} finally {
    $env:WU02_RUN=$previous
    $env:TEMP=$previousTemp
    $env:TMP=$previousTmp
    $env:CARGO_TARGET_DIR=$previousTarget
    Pop-Location
}
