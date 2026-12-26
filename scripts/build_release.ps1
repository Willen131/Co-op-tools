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
$env:COOP_PYTHON = (Get-Command $PythonExe -CommandType Application).Source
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
