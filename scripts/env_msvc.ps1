# Purpose: import the x64 MSVC and project Rust environment.
# Entry: . .\scripts\env_msvc.ps1
# Scope: process environment only, no persisted settings.
# Ownership: the calling shell owns the resulting variables.
# Thread: run before spawning any build workers.
# Failure: missing compilers abort setup.
& {
    $ErrorActionPreference = 'Stop'
    $root = Split-Path -Parent $PSScriptRoot
    $build = Join-Path $root '.build'
    function Set-ProjectBuildPaths {
        $env:TEMP = $env:TMP = "$build\tmp"
        $env:CARGO_TARGET_DIR = "$root\.cargo_target"
        $env:CARGO_HOME = "$build\cargo"
        $env:RUSTUP_HOME = "$build\rustup"
        $env:VCPKG_DOWNLOADS = "$build\downloads"
        $env:VCPKG_DEFAULT_BINARY_CACHE = "$build\archives"
        $env:X_VCPKG_REGISTRIES_CACHE = "$build\vcpkg_registries"
        $env:VCPKG_DEFAULT_TRIPLET = 'x64-windows-static'
        $env:VCPKG_DISABLE_METRICS = '1'
        $env:VSCMD_SKIP_SENDTELEMETRY = '1'
        $env:DOTNET_CLI_HOME = "$build\dotnet"
        $env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
        $env:PYTHONDONTWRITEBYTECODE = '1'
        $env:PYTHONNOUSERSITE = '1'
    }
    Set-ProjectBuildPaths
    [void][IO.Directory]::CreateDirectory($env:TEMP)
    [void][IO.Directory]::CreateDirectory($env:CARGO_HOME)
    $tools = Join-Path ([IO.Path]::GetPathRoot($root)) '.toolchains'
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $locations = @("$tools\VSBuildTools", $env:VSINSTALLDIR)
    if (Test-Path -LiteralPath $vswhere) {
        $env:Path = "$(Split-Path -Parent $vswhere);$env:Path"
        $locations += & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    }
    $vs = $locations | Where-Object { $_ -and (Test-Path -LiteralPath "$_\VC\Auxiliary\Build\vcvars64.bat") } | Select-Object -First 1
    if (!$vs) { throw 'vcvars64.bat not found' }
    $vcvars = "$vs\VC\Auxiliary\Build\vcvars64.bat"
    if ($env:COOP_VCVARS -ne $vcvars -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
        $lines = & $env:ComSpec /d /c "call `"$vcvars`" >nul && set"
        if ($LASTEXITCODE) { throw "vcvars64 failed ($LASTEXITCODE)" }
        foreach ($line in $lines) {
            if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process') }
        }
        $env:COOP_VCVARS = $vcvars
    }
    Set-ProjectBuildPaths
    $cmake = "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake"
    $rust = Get-ChildItem "$env:RUSTUP_HOME\toolchains" -Directory -Filter '*-x86_64-pc-windows-msvc' |
        Where-Object { (Test-Path "$($_.FullName)\bin\cargo.exe") -and (Test-Path "$($_.FullName)\bin\rustc.exe") } |
        Sort-Object Name -Descending | Select-Object -First 1
    if (!$rust) { throw 'Missing local MSVC Rust toolchain' }
    $env:RUSTUP_TOOLCHAIN = $rust.Name
    $vcpkg = @("$build\vcpkg", "$tools\vcpkg", $env:VCPKG_ROOT, "$vs\VC\vcpkg") |
        Where-Object { $_ -and (Test-Path "$_\vcpkg.exe") } | Select-Object -First 1
    if ($vcpkg) { $env:VCPKG_ROOT = $vcpkg }
    $bins = @("$($rust.FullName)\bin", "$cmake\CMake\bin", "$cmake\Ninja", $vcpkg) | Where-Object { $_ -and (Test-Path $_) }
    $env:Path = (($bins + ($env:Path -split ';')) | Select-Object -Unique) -join ';'
    foreach ($tool in 'cl.exe','cmake.exe','ninja.exe','cargo.exe','rustc.exe') { [void](Get-Command $tool) }
}
