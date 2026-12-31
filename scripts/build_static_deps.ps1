# Purpose: build the pinned release-only static dependencies for x64 MSVC.
# Entry: .\scripts\build_static_deps.ps1 [-PlanOnly] from a developer shell.
# Scope: all clones, downloads, caches and build outputs stay under .build.
# Ownership: leave the source repository and existing drive mappings alone.
# Thread: one installer per workspace. Do not run alongside manual installs.
# Failure: propagate git/vcpkg errors and release only our own subst drive.
[CmdletBinding()]
param([switch]$PlanOnly)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = "$root\.build"
$tools = Join-Path ([IO.Path]::GetPathRoot($root)) '.toolchains\vcpkg'
$clone = "$build\vcpkg"
$source = if (Test-Path -LiteralPath "$clone\.git" -PathType Container) { $clone } else { $tools }
$revision = '9818f30a97c7d9a6e00fc86708cd065773d16ec8'
$baseline = '8cdd1410ea4e2b65c7e5176e63237240460886a6'
$exeHash = '7C4019759E715731E068FE689B91E3C95C0DD2D3E64DA80300C0E90CC3CA565B'
$triplet = 'x64-windows-static'
$features = 'support', 'media', 'vision'
$git = (Get-Command git.exe -CommandType Application).Source
$subst = "$env:SystemRoot\System32\subst.exe"

function Invoke-CheckedGit {
    & $git --no-optional-locks --no-lazy-fetch @args
    if ($LASTEXITCODE) { throw "git failed ($LASTEXITCODE): $args" }
}

function Get-InstallArguments([string]$drive) {
    'install'
    "--x-manifest-root=$drive\."
    foreach ($feature in $features) { "--x-feature=$feature" }
    "--overlay-triplets=$drive\scripts\triplets"
    "--x-install-root=$drive\.build\static"
    "--x-buildtrees-root=$drive\.build\native-trees"
    '--triplet', $triplet, '--host-triplet', $triplet
    '--clean-after-build'
}

function Get-BuildEnvironment([string]$drive) {
    $outDir = "$drive\.build"
    @{
        TEMP = "$build\tmp"
        TMP = "$build\tmp"
        CARGO_TARGET_DIR = "$root\.cargo_target"
        VCPKG_ROOT = "$outDir\vcpkg"
        VCPKG_DOWNLOADS = "$outDir\downloads"
        VCPKG_DEFAULT_BINARY_CACHE = "$outDir\archives"
        VCPKG_BINARY_SOURCES = "clear;files,$outDir\archives,readwrite"
        X_VCPKG_REGISTRIES_CACHE = "$outDir\vcpkg_registries"
        VCPKG_DISABLE_METRICS = '1'
        VSCMD_SKIP_SENDTELEMETRY = '1'
        DOTNET_CLI_HOME = "$outDir\dotnet"
        DOTNET_CLI_TELEMETRY_OPTOUT = '1'
    }
}

function Set-BuildEnvironment([hashtable]$settings) {
    foreach ($name in $settings.Keys) {
        if (!$previous.ContainsKey($name)) {
            $previous[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        }
        [Environment]::SetEnvironmentVariable($name, $settings[$name], 'Process')
    }
}

function Initialize-LocalVcpkg {
    if (!(Test-Path -LiteralPath "$clone")) {
        Invoke-CheckedGit clone --no-hardlinks --no-checkout -- "$source" "$clone"
        Invoke-CheckedGit -C "$clone" checkout --detach "$revision"
    }
    if (!(Test-Path -LiteralPath "$clone\.git" -PathType Container) -or
        (Invoke-CheckedGit -C "$clone" rev-parse HEAD) -ne $revision) {
        throw "Expected an independent vcpkg checkout at $revision in $clone"
    }
    Invoke-CheckedGit -C "$clone" diff --quiet HEAD --
    Invoke-CheckedGit -C "$clone" cat-file -e "$baseline^{commit}"
    if (!(Test-Path -LiteralPath "$clone\vcpkg.exe")) {
        [IO.File]::Copy("$source\vcpkg.exe", "$clone\vcpkg.exe")
    }
    if ((Get-FileHash -LiteralPath "$clone\vcpkg.exe").Hash -ne $exeHash) {
        throw "Unexpected vcpkg.exe in $clone"
    }
}

function Test-WorkspaceMapping([string]$drive) {
    $mappings = & "$subst"
    if ($LASTEXITCODE) { throw 'Failed to inspect subst mappings' }
    return (@($mappings) -contains "$drive\: => $root")
}

# The plan checks only versioned project inputs and the read-only source.
$manifest = Get-Content -LiteralPath "$root\vcpkg.json" -Raw | ConvertFrom-Json
if ($manifest.'builtin-baseline' -ne $baseline -or $manifest.dependencies -or $manifest.'default-features') {
    throw 'Expected the pinned baseline and no default dependencies'
}
foreach ($feature in $features) {
    if (!$manifest.features.$feature.dependencies) { throw "Missing manifest feature: $feature" }
}
if (!(Test-Path -LiteralPath "$PSScriptRoot\triplets\$triplet.cmake" -PathType Leaf)) {
    throw "Missing overlay triplet: $triplet"
}
if (!(Test-Path -LiteralPath "$source\.git" -PathType Container)) {
    throw "Missing vcpkg checkout in $clone (bootstrap .build\vcpkg per README.md first)"
}
foreach ($commit in $revision, $baseline) {
    Invoke-CheckedGit -C "$source" cat-file -e "$commit^{commit}"
}
if (!(Test-Path -LiteralPath "$source\vcpkg.exe") -or (Get-FileHash -LiteralPath "$source\vcpkg.exe").Hash -ne $exeHash) {
    throw "Unexpected source vcpkg.exe in $source"
}
if ($PlanOnly) {
    if ($source -eq $clone) {
        "Reuse verified ""$clone"" ($revision, vcpkg.exe SHA256 $exeHash)"
    } else {
        "git clone --no-hardlinks --no-checkout -- ""$source"" ""$clone"""
        "git -C ""$clone"" checkout --detach $revision"
        "Copy ""$source\vcpkg.exe"" to ""$clone\vcpkg.exe"" (SHA256 $exeHash)"
    }
    "Baseline $baseline"
    "subst <free>: ""$root"" (verify and remove in finally)"
    (Get-BuildEnvironment '<free>:').GetEnumerator() | Sort-Object Name | ForEach-Object {
        '{0}="{1}"' -f $_.Name, $_.Value
    }
    '"<free>:\.build\vcpkg\vcpkg.exe" "' + ((Get-InstallArguments '<free>:') -join '" "') + '"'
    return
}

# x264 configure splits arguments at spaces even when vcpkg quotes them.
$ownedDrive = $null
$lock = $null
$previous = @{}
try {
    foreach ($dir in '', 'tmp', 'downloads', 'archives', 'vcpkg_registries', 'dotnet', 'static', 'native-trees', 'vcpkg') {
        $path = [IO.Path]::Combine($build, $dir)
        if ((Test-Path -LiteralPath "$path") -and
            ((Get-Item -Force -LiteralPath "$path").Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "Refusing redirected build directory: $path"
        }
        if ($dir -ne 'vcpkg') { [void][IO.Directory]::CreateDirectory($path) }
    }
    $lock = [IO.File]::Open("$build\static-deps.lock", 'OpenOrCreate', 'ReadWrite', 'None')
    Set-BuildEnvironment (Get-BuildEnvironment $root)
    Initialize-LocalVcpkg

    $used = [Environment]::GetLogicalDrives()
    foreach ($code in 90..68) {
        $candidate = "$([char]$code):"
        if ($used -contains "$candidate\") { continue }
        & "$subst" "$candidate" "$root"
        if ($LASTEXITCODE -eq 0) { $ownedDrive = $candidate; break }
    }
    if (!$ownedDrive -or !(Test-WorkspaceMapping $ownedDrive)) {
        throw 'Could not create and verify a free subst drive'
    }
    Set-BuildEnvironment (Get-BuildEnvironment $ownedDrive)
    $installArgs = Get-InstallArguments $ownedDrive
    & "$env:VCPKG_ROOT\vcpkg.exe" @installArgs
    if ($LASTEXITCODE) { throw "vcpkg install failed ($LASTEXITCODE)" }
}
finally {
    foreach ($name in $previous.Keys) {
        [Environment]::SetEnvironmentVariable($name, $previous[$name], 'Process')
    }
    if ($lock) { $lock.Dispose() }
    if ($ownedDrive) {
        if (!(Test-WorkspaceMapping $ownedDrive)) {
            throw "Mapping changed, refusing to remove $ownedDrive"
        }
        & "$subst" "$ownedDrive" /D
        if ($LASTEXITCODE) { throw "Could not remove $ownedDrive" }
    }
}
