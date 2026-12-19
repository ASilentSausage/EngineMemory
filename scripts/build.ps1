#requires -Version 5.1
<#
.SYNOPSIS
    Configure, build, test and optionally install engine_memory.

.EXAMPLE
    .\scripts\build.ps1
    .\scripts\build.ps1 -Config Debug
    .\scripts\build.ps1 -Config Release -Asan -NoBench
    .\scripts\build.ps1 -Config Release -Install -BuildDir build-release

.NOTES
    On Windows the default generator is whatever CMake selects (usually the
    newest Visual Studio installation). Pass -Generator / -Architecture to
    override it.
#>
[CmdletBinding()]
param(
    [ValidateSet("Debug", "Release", "RelWithDebInfo", "MinSizeRel")]
    [string]$Config = "Release",

    [string]$BuildDir = "build",
    [string]$Generator = "",
    [string]$Architecture = "x64",
    [string]$InstallPrefix = "",
    [string]$CMake = "cmake",

    [switch]$Asan,
    [switch]$NoTests,
    [switch]$NoBench,
    [switch]$Clean,
    [switch]$Install,
    [switch]$RunBench
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildPath = if (Test-Path $BuildDir -PathType Container) {
    (Resolve-Path $BuildDir).Path
} elseif ([System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir
} else {
    Join-Path $Root $BuildDir
}

if ($Clean -and (Test-Path $BuildPath)) {
    Write-Host "Removing $BuildPath"
    Remove-Item -Recurse -Force $BuildPath
}

$configureArgs = @(
    "-S", $Root,
    "-B", $BuildPath,
    "-DENGINE_MEMORY_BUILD_TESTS=$(if ($NoTests) { 'OFF' } else { 'ON' })",
    "-DENGINE_MEMORY_BUILD_BENCH=$(if ($NoBench) { 'OFF' } else { 'ON' })",
    "-DENGINE_MEMORY_ASAN=$(if ($Asan) { 'ON' } else { 'OFF' })"
)

if ($Generator -ne "") {
    $configureArgs += @("-G", $Generator)
    if ($Generator -like "Visual Studio*") {
        $configureArgs += @("-A", $Architecture)
    }
}
if ($InstallPrefix -ne "") {
    $configureArgs += "-DCMAKE_INSTALL_PREFIX=$InstallPrefix"
}

Write-Host "==> Configuring ($Config)"
& $CMake @configureArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "==> Building ($Config)"
& $CMake --build $BuildPath --config $Config --parallel
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $NoTests) {
    Write-Host "==> Running tests ($Config)"
    & ctest --test-dir $BuildPath -C $Config --output-on-failure
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if ($RunBench -and -not $NoBench) {
    $bench = Get-ChildItem -Path $BuildPath -Filter "engine_memory_bench.exe" -Recurse |
        Where-Object { $_.FullName -match "\\$Config\\" } |
        Select-Object -First 1
    if ($bench) {
        Write-Host "==> Running benchmark"
        & $bench.FullName
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    } else {
        Write-Warning "engine_memory_bench executable not found."
    }
}

if ($Install) {
    Write-Host "==> Installing"
    & $CMake --install $BuildPath --config $Config
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

Write-Host "==> Done ($Config)"
