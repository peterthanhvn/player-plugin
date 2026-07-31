<#
.SYNOPSIS
  Build libplayer + tests bằng MSVC 2022.

.EXAMPLE
  .\build.ps1
  .\build.ps1 -Clean
  .\build.ps1 -FfmpegRoot D:/ffmpeg
#>
param(
    [switch]$Clean,
    [ValidateSet("Debug", "Release")] [string]$Config = "Release",
    [string]$FfmpegRoot = "C:/ffmpeg"
)

$ErrorActionPreference = "Stop"
$root  = $PSScriptRoot
$build = Join-Path $root "build"

if ($Clean -and (Test-Path $build)) {
    Write-Host "Cleaning $build"
    Remove-Item -Recurse -Force $build
}

cmake -G "Visual Studio 17 2022" -A x64 -S $root -B $build "-DFFMPEG_ROOT=$FfmpegRoot"
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

cmake --build $build --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

Write-Host ""
Write-Host "Built: $build\$Config\player.dll"
Write-Host "Run tests: ctest --test-dir $build -C $Config --output-on-failure"
