<#
.SYNOPSIS
    Builds Sluga DAW (Release x64) natively on Windows 11 using Visual Studio 2022 + CMake.
.EXAMPLE
    .\scripts\build-windows.ps1
#>
param(
    [string]$Config = "Release",
    [string]$BuildDir = "build-win",
    [string]$JuceDir = "",
    [string]$RubberBandDir = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    Write-Host "=== Sluga DAW — Windows 11 Native Build ===" -ForegroundColor Cyan

    $cmakeArgs = @("-S", ".", "-B", $BuildDir, "-A", "x64")
    if ($JuceDir -ne "") {
        $cmakeArgs += "-DSLUGA_JUCE_DIR=$JuceDir"
    }
    if ($RubberBandDir -ne "") {
        $cmakeArgs += "-DSLUGA_RUBBERBAND_DIR=$RubberBandDir"
    }

    Write-Host "[1/3] Configuring CMake..." -ForegroundColor Yellow
    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }

    Write-Host "[2/3] Building Sluga ($Config)..." -ForegroundColor Yellow
    & cmake --build $BuildDir --config $Config --parallel
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed." }

    Write-Host "[3/3] Running Core DSP & Engine Tests..." -ForegroundColor Yellow
    & ctest --test-dir $BuildDir -C $Config --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "Unit tests failed." }

    $exePath = Join-Path $RepoRoot "$BuildDir\Sluga_artefacts\$Config\Sluga.exe"
    Write-Host "`nBuild succeeded! Launch Sluga DAW:" -ForegroundColor Green
    Write-Host "  $exePath" -ForegroundColor White
}
finally {
    Pop-Location
}
