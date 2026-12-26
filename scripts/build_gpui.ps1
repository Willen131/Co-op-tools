# Purpose: Build the locked GPUI release with static MSVC CRT and verify its PE metadata.
# Entry: powershell -NoProfile -File scripts/build_gpui.ps1
# Scope: Local Rust and registry caches provisioned by the project, no downloads.
# Ownership: Cargo owns .cargo_target, merged release is private to .build/integrated/gpui.
# Thread: One Cargo job, single-lane thin LTO. Check commit headroom before starting.
# Failure: Fail on missing tools, low memory, build failure or unexpected runtime imports.
[CmdletBinding()]
param([ValidatePattern('^[0-9a-f]{64}-[0-9a-f]{32}$')][string]$ReleaseId)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$env:TEMP = $env:TMP = "$root\.build\tmp"
$env:CARGO_TARGET_DIR = "$root\.cargo_target"
. "$PSScriptRoot\env_msvc.ps1"
$out = "$root\.build\integrated\gpui"
[void][IO.Directory]::CreateDirectory($out)
$target = 'x86_64-pc-windows-msvc'
$workspace = "$root\ui_host\gpui_shell"
$pin = (Select-String -Path "$workspace\rust-toolchain.toml" -Pattern '^channel\s*=\s*"([^"]+)"').Matches.Groups[1].Value
$toolchain = "$env:RUSTUP_HOME\toolchains\$pin-$target\bin"
if (!(Test-Path -LiteralPath "$toolchain\cargo.exe")) { throw "Missing local Rust $pin-$target" }
$env:Path = "$toolchain;$env:Path"
$env:RUSTC = "$toolchain\rustc.exe"
$env:RUSTUP_TOOLCHAIN = "$pin-$target"
$env:CARGO_NET_OFFLINE = 'true'
if (!$env:CARGO_BUILD_JOBS) { $env:CARGO_BUILD_JOBS = '1' }
$env:CARGO_INCREMENTAL = '0'
$env:CARGO_PROFILE_RELEASE_LTO = 'thin'
$env:CARGO_PROFILE_RELEASE_CODEGEN_UNITS = '1'
$env:CARGO_PROFILE_RELEASE_STRIP = 'symbols'
$env:CARGO_PROFILE_RELEASE_PANIC = 'unwind'
$env:CARGO_ENCODED_RUSTFLAGS = $null
# Explicit --target keeps +crt-static off host proc macros.
$env:RUSTFLAGS = '-C target-feature=+crt-static'
$env:CL = '/MT'
$env:CMAKE_BUILD_PARALLEL_LEVEL = '1'
$env:RAYON_NUM_THREADS = '1'
$memory = Get-CimInstance Win32_OperatingSystem
$physical = [math]::Floor($memory.FreePhysicalMemory / 1KB)
$commit = [math]::Floor($memory.FreeVirtualMemory / 1KB)
Write-Host "Available RAM $physical MiB, commit headroom $commit MiB"
if ([math]::Min($physical, $commit) -lt 4096) { throw 'Less than 4 GiB available for GPUI' }
foreach ($tool in 'rc.exe','mt.exe','dumpbin.exe') { [void](Get-Command $tool) }

Push-Location -LiteralPath $root
try {
    $cargoArgs = @('build','--locked','--offline','-j1','--release','--target',$target,
        '--manifest-path',"$workspace\Cargo.toml",'--bin','CoopTools_GpuiShell')
    if ($ReleaseId) {
        $rcArgs = @('/nologo','/fo',"$out\release-identity.res","$root\.build\integrated\release-identity.rc")
        & "rc.exe" @rcArgs
        if ($LASTEXITCODE) { throw "Release resource failed ($LASTEXITCODE)" }
        # Force just the final binary to relink. Keep the locked dependency cache.
        $cargoArgs[0] = 'rustc'
        $cargoArgs += @('-p','coop_gpui_shell','--','-C',"metadata=$ReleaseId",
            '-C',"link-arg=$out\release-identity.res")
    }
    & "$toolchain\cargo.exe" @cargoArgs
    if ($LASTEXITCODE) { throw "cargo build failed ($LASTEXITCODE)" }

    $built = "$env:CARGO_TARGET_DIR\$target\release\CoopTools_GpuiShell.exe"
    $exe = "$out\CoopTools_GpuiShell.pending.exe"
    $release = "$out\CoopTools_GpuiShell.exe"
    # gpui-pre provides RT_MANIFEST 1, including Common Controls v6 and SegmentHeap.
    # Merge into the staged release so Cargo's cached executable stays untouched.
    $version = (Get-Item -LiteralPath $built).VersionInfo.FileVersion
    if (!$version) { throw 'Missing file version' }
    $template = Get-Content -Raw -LiteralPath "$workspace\crates\coop_shell\resources\shell.manifest"
    [IO.File]::WriteAllText("$out\shell.manifest", $template.Replace('@VERSION@', $version))
    Copy-Item -LiteralPath $built -Destination $exe -Force
    $mergeArgs = @('-nologo',"-inputresource:$built;#1",'-manifest',"$out\shell.manifest","-outputresource:$exe;#1")
    & "mt.exe" @mergeArgs
    if ($LASTEXITCODE) { throw "Manifest merge failed ($LASTEXITCODE)" }
    $importArgs = @('/nologo','/dependents',$exe)
    $imports = & "dumpbin.exe" @importArgs
    if ($LASTEXITCODE) { throw "dumpbin failed ($LASTEXITCODE)" }
    $imports | Set-Content -LiteralPath "$out\dependents.txt" -Encoding utf8
    $dlls = @($imports | ForEach-Object { $_.Trim() } | Where-Object { $_ -match '\.dll$' })
    if (!$dlls.Count -or ($dlls -match '^(vcruntime|msvcp\d|msvcr\d|ucrtbase|api-ms-win-crt-|concrt|vcomp|libgcc|libwinpthread|libstd|std-)')) {
        throw "Invalid static runtime imports in $out\dependents.txt"
    }
    foreach ($dll in $dlls) {
        if ($dll -notlike 'api-ms-win-*' -and !(Test-Path -LiteralPath "$env:SystemRoot\System32\$dll")) {
            throw "Missing system dependency $dll"
        }
    }
    $manifest = "$out\embedded.manifest"
    $extractArgs = @('-nologo',"-inputresource:$exe;#1","-out:$manifest")
    & "mt.exe" @extractArgs
    if ($LASTEXITCODE) { throw "Manifest extraction failed ($LASTEXITCODE)" }
    [xml]$xml = Get-Content -Raw -LiteralPath $manifest
    $level = $xml.assembly.trustInfo.security.requestedPrivileges.requestedExecutionLevel
    $settings = $xml.assembly.application.windowsSettings
    if ($level.level -ne 'asInvoker' -or $level.uiAccess -ne 'false' -or
        $settings.dpiAwareness.InnerText -ne 'PerMonitorV2' -or $settings.activeCodePage.InnerText -ne 'UTF-8') {
        throw 'Unexpected embedded process manifest'
    }
    $info = (Get-Item -LiteralPath $exe).VersionInfo
    if ($info.OriginalFilename -ne 'CoopTools_GpuiShell.exe' -or !$info.FileVersion -or
        $info.FileVersion -ne $xml.assembly.assemblyIdentity.version) { throw 'Invalid VERSIONINFO' }
    Move-Item -LiteralPath $exe -Destination $release -Force
    Write-Host "Verified $release $($info.FileVersion)"
    Write-Output $release
} finally {
    Pop-Location
}
