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
    [Parameter(ParameterSetName='Live')][ValidateSet('clay-light','clay-dark','blue-light','blue-dark')][string]$DiagnosticTheme,
    [Parameter(ParameterSetName='Live')][ValidateSet('search-empty','search-results','ocr-first','ocr-after-search')][string]$DiagnosticPoint,
    [Parameter(ParameterSetName='Live')][ValidateSet('observe','associate')][string]$DiagnosticImeProbe,
    [Parameter(ParameterSetName='Live')][switch]$DiagnosticImeCompose,
    [Parameter(ParameterSetName='Live')][switch]$DiagnosticSearchProbe,
    [Parameter(ParameterSetName='Live')][switch]$DiagnosticWaitProbe,
    [Parameter(ParameterSetName='Live')][switch]$DiagnosticTsfProbe,
    [Parameter(Mandatory)][string]$Candidate,
    [Parameter(Mandatory)][string]$Baseline,
    [ValidateNotNullOrEmpty()][string]$PythonExe = 'python.exe',
    [ValidateRange(30,3600)][int]$TimeoutSeconds = 900
)
$ErrorActionPreference='Stop'
$PSNativeCommandUseErrorActionPreference=$false
function Assert-UxCaptureResult([int]$Code) {
    if ($Code -ne 0) { throw "UX capture stage failed ($Code)" }
}
Push-Location -LiteralPath (Split-Path -Parent $PSScriptRoot)
$previous = $env:WU02_RUN
$oldPickerDiag = $env:COOP_PICKER_DIAG
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousTarget = $env:CARGO_TARGET_DIR
$previousObserver = $env:WU02_OCR_OBSERVER_SHA256
$env:WU02_OCR_OBSERVER_SHA256=$null
$oldImeHash=$env:WU02_IME_NATIVE_SHA256
$oldImeRun=$env:WU02_IME_NATIVE_RUN
$env:WU02_IME_NATIVE_SHA256=$null
$env:WU02_IME_NATIVE_RUN=$null
try {
    if ($Run) { $env:COOP_PICKER_DIAG = '1' }
    $env:TEMP=$env:TMP=Join-Path $PWD '.build/tmp'
    $env:CARGO_TARGET_DIR=Join-Path $PWD '.cargo_target'
    [void][IO.Directory]::CreateDirectory($env:TEMP)
    [void][IO.Directory]::CreateDirectory($env:CARGO_TARGET_DIR)
    . "./scripts/env_msvc.ps1"
    # Pass the real interpreter path to children even if the selected application is a launcher.
    $selected = (Get-Command $PythonExe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
    $hex = & $selected -B -I -c "import sys; sys.exit(1) if sys.version_info.major != 3 else print(sys.executable.encode('utf-8').hex())"
    Assert-UxCaptureResult $LASTEXITCODE
    if ($hex -isnot [string] -or $hex -notmatch '^(?:[a-fA-F0-9]{2})+$') { throw 'Python 3 unavailable' }
    $bytes = for ($i = 0; $i -lt $hex.Length; $i += 2) { [Convert]::ToByte($hex.Substring($i,2),16) }
    $python = [Text.Encoding]::UTF8.GetString([byte[]]$bytes)
    if (!(Test-Path -LiteralPath $python -PathType Leaf)) { throw 'Python executable missing' }
    $env:WU02_RUN=[Guid]::NewGuid().ToString()
    $out=Join-Path $PWD '.build/wu02/native'
    $mode=if ($Run) {'--prepare'} else {'--self-test'}
    $entry='tests/ux_capture/capture.py'
    $scope=@()
    if ($PSBoundParameters.ContainsKey('DiagnosticTheme')) { $scope=@('--diagnostic-theme',$DiagnosticTheme.ToLowerInvariant()) }
    if ($PSBoundParameters.ContainsKey('DiagnosticPoint')) {
        if (!$PSBoundParameters.ContainsKey('DiagnosticTheme')) { throw 'DiagnosticPoint requires an explicit DiagnosticTheme' }
        $scope+=@('--diagnostic-point',$DiagnosticPoint.ToLowerInvariant())
    }
    if ($PSBoundParameters.ContainsKey('DiagnosticImeProbe')) {
        if (!$PSBoundParameters.ContainsKey('DiagnosticTheme') -or $DiagnosticPoint -notin @('search-empty','ocr-first')) {
            throw 'DiagnosticImeProbe requires an explicit search-empty or ocr-first diagnostic point and theme'
        }
        $scope+=@('--diagnostic-ime-probe',$DiagnosticImeProbe.ToLowerInvariant())
    }
    if ($DiagnosticImeCompose) {
        if (!$Run -or !$UseClipboard -or $DiagnosticTheme -cne 'clay-light' -or $DiagnosticPoint -cne 'search-empty' -or $DiagnosticImeProbe -cne 'observe' -or $DiagnosticSearchProbe -or $DiagnosticTsfProbe -or $DiagnosticWaitProbe) {
            throw 'Native IME composition requires explicit -Run -UseClipboard and only clay-light search-empty observe'
        }
        $imeDll=Join-Path $PWD '.build/wu02/ime-native/wu02_ime_fixed.dll'
        if (!(Test-Path -LiteralPath $imeDll -PathType Leaf)) { throw 'Fixed private IME diagnostic DLL has not been built' }
        $env:WU02_IME_NATIVE_SHA256=(Get-FileHash -LiteralPath $imeDll -Algorithm SHA256).Hash.ToLowerInvariant()
        $env:WU02_IME_NATIVE_RUN=$env:WU02_RUN
    }
    if ($DiagnosticTsfProbe) {
        if ($DiagnosticTheme -cne 'clay-light' -or $DiagnosticPoint -cne 'search-empty' -or $DiagnosticWaitProbe -or $DiagnosticSearchProbe -or $PSBoundParameters.ContainsKey('DiagnosticImeProbe')) {
            throw 'DiagnosticTsfProbe requires only an explicit clay-light search-empty point'
        }
        $scope+='--diagnostic-tsf-probe'
    }
    if ($DiagnosticWaitProbe) {
        if ($DiagnosticTheme -cne 'clay-light' -or $DiagnosticPoint -cne 'search-empty' -or $DiagnosticSearchProbe -or $PSBoundParameters.ContainsKey('DiagnosticImeProbe')) {
            throw 'DiagnosticWaitProbe requires only an explicit clay-light search-empty point'
        }
        $scope+='--diagnostic-wait-probe'
    }
    if ($DiagnosticSearchProbe) {
        if (!$PSBoundParameters.ContainsKey('DiagnosticTheme') -or $DiagnosticPoint -ne 'search-results') {
            throw 'DiagnosticSearchProbe requires explicit search-results diagnostic point and theme'
        }
        $scope+='--diagnostic-search-probe'
    }
    & $python -B -I $entry $mode --candidate $Candidate --baseline $Baseline @scope
    Assert-UxCaptureResult $LASTEXITCODE
    & cmake -S tests/ux_capture -B $out -G Ninja '-DCMAKE_BUILD_TYPE=Release' "-DPython3_EXECUTABLE=$python"
    Assert-UxCaptureResult $LASTEXITCODE
    & cmake --build $out --parallel 1
    Assert-UxCaptureResult $LASTEXITCODE
    if ($Run) {
        if ($DiagnosticPoint -eq 'ocr-after-search') {
            & cmake --build $out --target wu02_ocr_host_observer --parallel 1
            Assert-UxCaptureResult $LASTEXITCODE
            $dll=Join-Path $out 'wu02_ocr_host_observer.dll'
            if (!(Test-Path -LiteralPath $dll -PathType Leaf)) { throw 'Exact host observer DLL missing' }
            $env:WU02_OCR_OBSERVER_SHA256=(Get-FileHash -LiteralPath $dll -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        Set-Location -LiteralPath $out
        $liveMode=if ($UseClipboard) {'--run-with-clipboard'} else {'--run'}
        & "./desktop_runner.exe" $liveMode $TimeoutSeconds $python
    } else {
        & $python -B -I "./tests/ux_capture/test_c14_single.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c16_tsf.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c16_wait.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c15_point.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/stability_soak/runner/test_receipt.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c21_f1_magnifier.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c21_fixture_privacy.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c19_send_clock.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_c22_search_binding.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./modules/capture_snip/tests/test_snap_first_frame.py"
        Assert-UxCaptureResult $LASTEXITCODE
        & $python -B -I "./tests/ux_capture/test_picker_env_scope.py"
        Assert-UxCaptureResult $LASTEXITCODE
        Set-Location -LiteralPath $out
        & "./desktop_runner.exe" --clipboard-offline
    }
    Assert-UxCaptureResult $LASTEXITCODE
} finally {
    $env:WU02_RUN=$previous
    $env:COOP_PICKER_DIAG=$oldPickerDiag
    $env:TEMP=$previousTemp
    $env:TMP=$previousTmp
    $env:CARGO_TARGET_DIR=$previousTarget
    $env:WU02_OCR_OBSERVER_SHA256=$previousObserver
    $env:WU02_IME_NATIVE_SHA256=$oldImeHash
    $env:WU02_IME_NATIVE_RUN=$oldImeRun
    Pop-Location
}
