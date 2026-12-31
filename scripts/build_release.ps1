# Purpose: build the six portable x64 products from one source snapshot.
# Entry: powershell -NoProfile -File scripts/build_release.ps1 -PythonExe python.exe
# Scope: .build/integrated and .cargo_target feed bin/release only.
# Thread: a single controller owns the shared Ninja tree through publication.
# Ownership: preserve portable data, retire generated preview and host test copies.
# Failure: a failed build, manifest merge or fingerprint check blocks publication.
[CmdletBinding()]
param([string]$PythonExe = "python.exe", [ValidateRange(1,64)][int]$Jobs = 2)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$env:TEMP = $env:TMP = "$root\.build\tmp"
$env:CARGO_TARGET_DIR = "$root\.cargo_target"
$env:CARGO_HOME = "$root\.build\cargo"
$env:PYTHONDONTWRITEBYTECODE = "1"
$env:PYTHONNOUSERSITE = "1"
$env:COOP_PYTHON = & {
    # Get-Command can return multiple python.exe applications, including Store aliases.
    try { $candidates = @(Get-Command $PythonExe -CommandType Application -All) }
    catch { throw "Cannot find Python 3 interpreter '$PythonExe'; specify -PythonExe with its full path." }
    $storeAlias = '[/\\]Microsoft[/\\]WindowsApps[/\\]'
    foreach ($candidate in $candidates) {
        $path = $candidate.Source
        if (!$path -or $path -match $storeAlias) { continue }
        # ASCII hex preserves sys.executable even under the Windows PowerShell OEM code page.
        try {
            $hex = & $path -I -B -c 'import sys; assert sys.version_info[0] == 3; print(sys.executable.encode().hex())' 2>$null
        } catch { continue }
        if ($LASTEXITCODE -or $hex -isnot [string] -or $hex -notmatch '^(?:[0-9a-f]{2})+$') { continue }
        $bytes = for ($i = 0; $i -lt $hex.Length; $i += 2) {
            [Convert]::ToByte($hex.Substring($i, 2), 16)
        }
        $resolved = [Text.Encoding]::UTF8.GetString([byte[]]$bytes)
        if ($resolved -notmatch $storeAlias -and [IO.Path]::IsPathRooted($resolved) -and
            (Test-Path -LiteralPath $resolved -PathType Leaf)) {
            return $resolved
        }
    }
    throw "No usable Python 3 interpreter found for '$PythonExe'; specify -PythonExe with its full path."
}
$PythonExe = $env:COOP_PYTHON
[void][IO.Directory]::CreateDirectory($env:TEMP)
[void][IO.Directory]::CreateDirectory($env:CARGO_HOME)
. "$PSScriptRoot\env_msvc.ps1"
$env:CARGO_NET_OFFLINE = "true"
$env:CARGO_ENCODED_RUSTFLAGS = $null
$native = "$root\.build\integrated"
$driver = "$PSScriptRoot\release_build.py"
$mutex = [System.Threading.Mutex]::new($false, "Local\CoopV2Build")
$locked = $false
try {
    try { $locked = $mutex.WaitOne() }
    catch [System.Threading.AbandonedMutexException] { $locked = $true }
    $idArgs = @("-B", $driver, "--identity")
    $id = & "$PythonExe" @idArgs
    if ($LASTEXITCODE -or $id -cnotmatch '^[0-9a-f]{64}-[0-9a-f]{32}$') { throw "Cannot fingerprint source" }
    $started = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $configure = @("-S", $root, "-B", $native, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCOOP_RELEASE_ID=$id", "-DCOOP_BASE_ONLY=OFF", "-DBUILD_TESTING=ON",
        "-DCMAKE_PREFIX_PATH=$root\.build\static\x64-windows-static")
    & "cmake.exe" @configure
    if ($LASTEXITCODE) { throw "Release configure failed ($LASTEXITCODE)" }
    $compile = @("--build", $native, "--parallel", "$Jobs")
    & "cmake.exe" @compile
    if ($LASTEXITCODE) { throw "Release build failed ($LASTEXITCODE)" }
    $gpui = @("-NoProfile", "-File", "$PSScriptRoot\build_gpui.ps1", "-ReleaseId", $id)
    & "powershell.exe" @gpui
    if ($LASTEXITCODE) { throw "GPUI build failed ($LASTEXITCODE)" }
    & "$PythonExe" -B $driver --clean-candidates
    if ($LASTEXITCODE) { throw "Cannot retire stale test and preview candidates ($LASTEXITCODE)" }
    $assemble = @("-B", $driver, "--assemble", $id, "--started", "$started")
    & "$PythonExe" @assemble
    if ($LASTEXITCODE) { throw "Release assembly failed ($LASTEXITCODE)" }
    & "$PythonExe" -B $driver --verify
    if ($LASTEXITCODE) { throw "bin/release fingerprint or timestamp verification failed ($LASTEXITCODE)" }
} finally {
    if ($locked) { $mutex.ReleaseMutex() }
    $mutex.Dispose()
}
