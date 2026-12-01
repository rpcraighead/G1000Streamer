# One-click build script for G1000Streamer (Windows 64-bit)
# Prerequisites:
#   1. Visual Studio 2022 (or Build Tools for Visual Studio 2022 with C++ workload)
#   2. CMake (included with VS or installed separately)
#   3. X-Plane 12 SDK extracted into .\SDK\ (so .\SDK\CHeaders\XPLM\XPLMDisplay.h exists)

$ErrorActionPreference = "Stop"
Set-Location $PSScriptRoot

if (-not (Test-Path ".\SDK\CHeaders\XPLM\XPLMDisplay.h")) {
    Write-Host "ERROR: X-Plane 12 SDK not found in .\SDK\" -ForegroundColor Red
    Write-Host "Download XPSDK411 from https://developer.x-plane.com/sdk/plugin-sdk-downloads/"
    Write-Host "and extract the 'SDK' folder into this 'plugin' directory."
    exit 1
}

cmake -B build -A x64 -DXPLANE_SDK_DIR="$PWD\SDK"
cmake --build build --config Release

$outDir = ".\dist\G1000Streamer\64"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
Copy-Item ".\build\Release\win.xpl" "$outDir\win.xpl" -Force
Copy-Item ".\config.ini" ".\dist\G1000Streamer\config.ini" -Force

Write-Host ""
Write-Host "BUILD SUCCEEDED!" -ForegroundColor Green
Write-Host "Copy '.\dist\G1000Streamer' into <X-Plane 12>\Resources\plugins\"
