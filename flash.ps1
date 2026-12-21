# Flash the ESP-SDR firmware for the Attaky Cyber Deck Plus over USB-C (CH340X).
# Close the web UI and any serial monitor before flashing.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File flash.ps1 -Port COM5
param(
    [Parameter(Mandatory = $true)][string]$Port,
    [string]$IdfPath = 'C:\esp\esp-idf-v6.1',
    [int]$Baud = 460800
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$FwDir = Join-Path $Root 'web\firmware'

# ESP-IDF refuses to activate when the MSYS/MinGW environment markers leak in.
$env:MSYSTEM = $null
$env:MSYSCON = $null
. "$IdfPath\export.ps1"

Set-Location $FwDir
# flash_args is relative to this folder: 0x0 esp32s3/0-bootloader.bin, ...
& python -m esptool --chip esp32s3 --port $Port --baud $Baud `
    --before default-reset --after hard-reset `
    write-flash "@esp32s3\flash_args"
if ($LASTEXITCODE -ne 0) { throw "Flashing failed (exit $LASTEXITCODE)" }
Write-Output 'Flash complete. The deck restarts into ESP-SDR.'
