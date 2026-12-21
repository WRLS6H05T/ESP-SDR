# Build the ESP-SDR firmware for the Attaky Cyber Deck Plus (Core: ESP32 1.0).
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
param(
    [string]$IdfPath = 'C:\esp\esp-idf-v6.1',
    # ESP-IDF's mbedtls object paths exceed the Windows 260-character limit when
    # the build folder sits deep inside the project. Keep it short.
    [string]$BuildDir = (Join-Path $env:TEMP 'cyber-deck-sdr-build')
)
$ErrorActionPreference = 'Stop'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path

# ESP-IDF refuses to activate when the MSYS/MinGW environment markers leak in
# (for example when this script is started from Git Bash).
$env:MSYSTEM = $null
$env:MSYSCON = $null

. "$IdfPath\export.ps1"

# ESP-SDR pins esp-dsp as a submodule and builds without the component manager.
$env:IDF_COMPONENT_MANAGER = '0'

Set-Location $Here
$config = Join-Path $BuildDir 'sdkconfig'
& idf.py -B $BuildDir -DIDF_TARGET=esp32s3 `
    "-DSDKCONFIG=$config" `
    "-DSDKCONFIG_DEFAULTS=$(Join-Path $Here 'sdkconfig.defaults.attaky-esp32s3')" `
    -DRING_PROBE=OFF -DSAMPLE_RATE_PROBE=OFF -DFILTER_REGISTER_PROBE=OFF `
    -DS3_RF_PROBE=OFF -DC5_TUNE_PROBE=OFF -DS2_RF_PROBE=OFF `
    build
if ($LASTEXITCODE -ne 0) { throw "ESP-IDF build failed (exit $LASTEXITCODE)" }

Write-Output "Build directory: $BuildDir"
Write-Output "Application image: $(Join-Path $BuildDir 'esp_sdr.bin')"
